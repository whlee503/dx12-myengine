#pragma once

#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"
#include "Renderer/RayTracingPlan.h"

#include <cstdint>
#include <vector>

namespace RHI
{
    class CommandQueue;
    class DeferredReleaseQueue;
    class DescriptorHeap;
}

// BLAS를 언제, 어떻게 만드나 (결정 0042). 씬 로드 옵션(SceneUploadOptions::rayTracing)이다.
struct BlasBuildOptions
{
    // 씬을 올릴 때 BLAS를 만든다 (--rt-blas on). 기본 끔: 아직 쓰는 패스가 없고(M6-3부터), 끄면 로드 시간과 메모리가 M5와 같다.
    // device가 DXR Tier 1.1 미만이면 Renderer가 끈다.
    bool enabled = false;
    RayTracing::BlasGranularity granularity = RayTracing::BlasGranularity::Mesh;
    // PREFER_FAST_TRACE + ALLOW_COMPACTION으로 빌드한 뒤 compacted 크기로 복사한다 (--rt-blas-compaction off는 비교용).
    bool compaction = true;
    // scratch 묶음 한도 (RayTracing::PlanScratch의 budget). 0이면 모든 빌드를 묶음 하나로 (--rt-scratch-budget-mib).
    uint64_t scratchBudgetBytes = 0;
    // 빌드 동안만 쓰는 큰 버퍼(scratch, compaction 전 결과)를 committed로 만든다 (--rt-blas-temporaries committed|placed).
    bool committedTemporaries = true;
};

// 씬 BLAS 빌드 한 번의 기록. 로그 한 줄과 --scene-load-csv의 열이 된다.
struct BlasBuildStats
{
    bool built = false;
    uint32_t blases = 0;
    uint32_t geometries = 0;
    uint32_t alphaTestedGeometries = 0;
    uint32_t instances = 0;
    uint64_t triangles = 0;
    // 메모리 (바이트). prebuild 크기의 정렬 합, 실제로 잡은 D3D12MA 할당 크기.
    uint64_t resultBytes = 0;          // compaction 전 결과 (prebuild ResultDataMaxSizeInBytes 합)
    uint64_t resultAllocatedBytes = 0;
    uint64_t compactedBytes = 0;       // compaction 뒤 (postbuild COMPACTED_SIZE 합). compaction 끔이면 0
    uint64_t compactedAllocatedBytes = 0;
    uint64_t scratchBufferBytes = 0;   // 만든 scratch 버퍼 (가장 큰 묶음)
    uint64_t scratchTotalBytes = 0;    // 빌드마다의 scratch 합
    uint64_t scratchLargestBytes = 0;
    uint32_t scratchBatches = 0;
    uint64_t tableBytes = 0;           // hit 조회 표 (GeometryRecord 배열)
    // 시간 (ms). CPU: prebuild 조회 + 리소스 생성 + 기록 + 제출, 대기. GPU: timestamp.
    double cpuMs = 0.0;
    double prebuildMs = 0.0;           // GetRaytracingAccelerationStructurePrebuildInfo
    double createMs = 0.0;             // 버퍼·query heap·command list 생성 (compacted 버퍼 포함)
    double recordMs = 0.0;             // 기록 + 제출 (두 번)
    double waitMs = 0.0;
    double totalMs = 0.0;
    double gpuBuildMs = 0.0;
    double gpuCompactMs = 0.0;
};

// 씬 하나의 BLAS 집합과 hit 조회 표 (UE FRayTracingGeometry의 씬 단위 모음에 해당한다).
//
// 수명: GpuScene이 갖고 같이 놓는다 (ReleaseTo → 지연 삭제, 결정 0015). 씬 재로드(0020)도 같은 경로다.
// 상태: BLAS 버퍼는 D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE로 만들어 그 상태에서 바뀌지 않는다.
//
// 빌드는 로드 때 그래프 밖에서 기록하고 기다린다 (0031의 복사와 같은 자리). 기록 함수(RecordBuilds, RecordCompaction)는
// 리스트와 주소만 받으므로 M6-2가 render graph 패스 안에서 그대로 부를 수 있다.
class RayTracingGeometry
{
public:
    struct Context
    {
        ID3D12Device* device = nullptr;
        RHI::GpuAllocator* allocator = nullptr;
        RHI::CommandQueue* queue = nullptr;
        RHI::DeferredReleaseQueue* releaseQueue = nullptr;
        RHI::DescriptorHeap* bindlessHeap = nullptr;
    };

    // 씬 정점·인덱스 버퍼 (GpuScene이 갖는다). 빌드 입력이고 hit에서 읽을 raw SRV를 여기서 만든다.
    struct SceneBuffers
    {
        ID3D12Resource* vertexBuffer = nullptr;
        uint64_t vertexBytes = 0;
        uint32_t vertexStride = 0;
        ID3D12Resource* indexBuffer = nullptr;
        uint64_t indexBytes = 0;
    };

    // BLAS 하나의 빌드 기록. M6-2가 TLAS 빌드도 같은 모양으로 넘길 수 있게 D3D12 구조체를 그대로 담는다.
    struct BuildItem
    {
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc{};
        // 0이 아니면 이 빌드의 compacted 크기(8바이트)를 쓸 주소 (UAV 상태 버퍼).
        D3D12_GPU_VIRTUAL_ADDRESS compactedSizeAddress = 0;
    };

    RayTracingGeometry() = default;
    ~RayTracingGeometry();

    RayTracingGeometry(const RayTracingGeometry&) = delete;
    RayTracingGeometry& operator=(const RayTracingGeometry&) = delete;

    // 계획대로 BLAS를 만들고 GPU 완료까지 기다린다. compaction이면 크기를 읽어 compacted 버퍼로 복사하고 다시 기다린다.
    // 원본·scratch·업로드·readback 버퍼는 지연 삭제 큐로 넘긴다. 실패하면 false (그때까지 만든 것은 ReleaseTo로 놓는다).
    bool Build(const Context& context, const SceneBuffers& buffers, const RayTracing::ScenePlan& plan,
        const std::vector<RayTracing::PrimitiveInput>& primitives, const BlasBuildOptions& options, BlasBuildStats& stats);

    void ReleaseTo(RHI::DeferredReleaseQueue& queue, RHI::DescriptorHeap& heap);

    bool Empty() const { return m_blasOffsets.empty(); }
    uint32_t BlasCount() const { return static_cast<uint32_t>(m_blasOffsets.size()); }
    // 모든 BLAS를 담은 버퍼 (M6-2: 프레임 그래프가 TLAS 빌드의 입력으로 import한다, 결정 0044).
    ID3D12Resource* BlasBuffer() const { return m_blasBuffer.Get(); }
    uint64_t BlasBufferBytes() const { return m_blasBuffer.AllocatedBytes(); }
    // BLAS의 GPU 주소 (D3D12_RAYTRACING_INSTANCE_DESC::AccelerationStructure).
    D3D12_GPU_VIRTUAL_ADDRESS BlasAddress(uint32_t blas) const { return m_blasBuffer.GpuAddress() + m_blasOffsets[blas]; }
    // TLAS 인스턴스의 틀 (오브젝트 번호, BLAS, InstanceID).
    const std::vector<RayTracing::InstancePlan>& Instances() const { return m_instances; }
    // hit 조회 (M6-3, M6-4): StructuredBuffer<RtGeometry>, ByteAddressBuffer 정점·인덱스의 bindless 인덱스.
    uint32_t GeometryTableSrv() const { return m_tableSrv; }
    uint32_t VertexBufferSrv() const { return m_vertexSrv; }
    uint32_t IndexBufferSrv() const { return m_indexSrv; }

    // 빌드 기록. scratch 묶음 사이에 scratch UAV 배리어를 넣는다. 묶음 안의 빌드는 배리어 없이 이어 기록한다.
    // compacted 크기를 쓰는 빌드가 있으면 끝에 그 버퍼를 UAV → COPY_SOURCE로 옮기지 않는다 (호출하는 쪽이 한다).
    static void RecordBuilds(ID3D12GraphicsCommandList4* list, std::vector<BuildItem>& items, const RayTracing::ScratchPlan& scratch,
        ID3D12Resource* scratchBuffer);
    // compaction 복사. sources[i] → destinations[i]. 앞의 빌드가 끝나 있어야 한다 (같은 리스트면 호출하는 쪽이 UAV 배리어).
    static void RecordCompaction(ID3D12GraphicsCommandList4* list, const std::vector<D3D12_GPU_VIRTUAL_ADDRESS>& sources,
        const std::vector<D3D12_GPU_VIRTUAL_ADDRESS>& destinations);

private:
    RHI::GpuResource m_blasBuffer;        // 모든 BLAS를 담은 버퍼 하나 (RayTracing::PackBuffers)
    std::vector<uint64_t> m_blasOffsets;
    RHI::GpuResource m_tableBuffer;       // GeometryRecord 배열
    uint32_t m_tableSrv = 0xFFFFFFFFu;
    uint32_t m_vertexSrv = 0xFFFFFFFFu;
    uint32_t m_indexSrv = 0xFFFFFFFFu;
    std::vector<RayTracing::InstancePlan> m_instances;
};
