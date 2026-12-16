#pragma once

#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"
#include "RenderGraph/RenderGraphTypes.h"
#include "Renderer/GpuSkinning.h"
#include "Renderer/RayTracingPlan.h"

#include <cstdint>
#include <span>
#include <vector>

namespace RHI
{
    class DeferredReleaseQueue;
}

namespace RG
{
    class RenderGraph;
}

// 스킨드 프록시의 BLAS (M10-3, 결정 0074, 0075). UE의 스킨드 메시 레이트레이싱 지오메트리 갱신에 해당한다.
//
// - 스킨드 프록시마다 BLAS 하나 (메시 primitive = geometry, 모두 OPAQUE). 빌드 입력은 그 프레임 스킨드 정점 풀의 프록시 자리
//   (GpuSkinning, 결정 0071)와 메시 GpuScene의 인덱스 버퍼다. 프록시마다 정점이 다르므로 큐브처럼 BLAS 하나를 나눠 쓸 수 없다.
// - 모든 BLAS를 결과 버퍼 하나와 scratch 버퍼 하나에 모은다 (0042의 PackBuffers). 그래서 그래프 import가 둘이고, 빌드는 배리어 없이
//   이어 기록한다 (BLAS마다 결과·scratch 구간이 겹치지 않는다).
// - 배치(어느 프록시가 어느 자리)는 프레임의 스킨드 프록시 목록(프록시 번호, 메시)과 빌드 플래그가 바뀔 때만 다시 정한다.
//   그때 모든 BLAS를 다시 빌드하고 결과는 LayoutChanged로 알린다 (BLAS 주소가 바뀌므로 TLAS는 rebuild해야 한다).
// - 포즈(팔레트)가 바뀐 BLAS만 그 프레임에 갱신한다. 방식은 설정(refit, rebuild, N번 refit 뒤 rebuild)이다.
// - 상태: 결과 버퍼는 RAYTRACING_ACCELERATION_STRUCTURE 고정, scratch는 COMMON(UAV로 암묵 승격). 그래프에는 Declare가 import하고
//   빌드 패스(SkinnedBlasBuild)는 풀을 NON_PIXEL_SHADER_RESOURCE로 읽는다 (BLAS 빌드 입력의 요구 상태). 결과 → TLAS 빌드 읽기의
//   UAV 배리어는 그래프가 넣는다 (0044의 빌드 → 읽기 규칙).
// - 수명: 씬을 내릴 때(TLAS가 주소를 들고 있다)와 종료 때 Release. 버퍼는 지연 삭제 (0015).
//
// 렌더 쪽 소유 스레드에서만 쓴다.
class SkinnedBlas
{
public:
    struct Context
    {
        ID3D12Device* device = nullptr;
        RHI::GpuAllocator* allocator = nullptr;
        RHI::DeferredReleaseQueue* releaseQueue = nullptr;
    };

    struct Stats
    {
        uint64_t frames = 0;          // Prepare한 프레임 (TLAS에 스킨드 프록시를 넣은 프레임)
        uint64_t builds = 0;          // BLAS 빌드 (BLAS 하나씩 센다)
        uint64_t updates = 0;         // BLAS refit
        uint64_t skips = 0;           // 포즈가 그대로라 건너뜀
        uint64_t layouts = 0;         // 배치를 다시 정한 횟수
        uint64_t reallocations = 0;   // 버퍼를 다시 만든 횟수
        uint32_t maxBlases = 0;
        uint64_t resultBytes = 0;     // 마지막 배치의 결과 합 (prebuild ResultDataMaxSizeInBytes, 정렬 포함)
        uint64_t scratchBytes = 0;    // 마지막 배치의 scratch 합 (빌드·갱신 중 큰 쪽)
        uint64_t resultCapacity = 0;  // 지금 결과 버퍼 크기
        uint64_t scratchCapacity = 0;
        uint64_t triangles = 0;       // 마지막 배치의 삼각형 합
        int64_t prepareTicks = 0;
    };

    // 이 프레임의 결과.
    struct FrameResult
    {
        bool any = false;           // TLAS에 넣을 스킨드 BLAS가 하나라도 있다
        bool layoutChanged = false; // BLAS 주소가 바뀌었다 (TLAS 구성 변경으로 본다)
        bool contentChanged = false; // 이 프레임에 빌드·refit한 BLAS가 있다 (TLAS 인스턴스 경계가 바뀐다)
    };

    SkinnedBlas() = default;
    ~SkinnedBlas();

    SkinnedBlas(const SkinnedBlas&) = delete;
    SkinnedBlas& operator=(const SkinnedBlas&) = delete;

    void Initialize(const Context& context);

    // GpuSkinning이 Prepare한 이 프레임의 스킨드 프록시로 BLAS 동작을 정한다. 빌드 기록은 Declare의 패스가 한다.
    FrameResult Prepare(const GpuSkinning& skinning, const RayTracing::DeformingBlasSettings& settings);
    // i번째 스킨드 프록시(프레임 순서)의 BLAS 주소. 인스턴스가 없으면 0.
    std::span<const D3D12_GPU_VIRTUAL_ADDRESS> Addresses() const { return m_addresses; }
    // 결과 버퍼를 import하고, 갱신할 BLAS가 있으면 빌드 패스를 넣는다. pool은 이 프레임 스킨드 정점 풀(GpuSkinning::Declare의 current).
    // 결과 버퍼 핸들을 돌려준다 (TLAS 빌드 패스가 AccelerationStructureRead로 읽는다). Prepare가 any가 아니면 빈 핸들.
    RG::ResourceHandle Declare(RG::RenderGraph& graph, RG::ResourceHandle pool);

    // 버퍼를 지연 삭제 큐로 넘기고 배치를 비운다. 다음 Prepare가 다시 만든다.
    void Release();

    const Stats& GetStats() const { return m_stats; }

private:
    struct Slot
    {
        ProxyId id = kInvalidProxyId;
        SkinnedMeshId mesh = kInvalidSkinnedMesh;
        uint64_t resultOffset = 0;
        uint64_t resultBytes = 0;
        uint64_t scratchOffset = 0;
        RayTracing::DeformingBlasState state;
    };

    // 이 프레임에 기록할 빌드 하나 (geometry desc는 m_geometries의 구간).
    struct Build
    {
        uint32_t slot = 0;
        uint32_t firstGeometry = 0;
        uint32_t geometryCount = 0;
        bool update = false;
    };

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS Flags(bool allowUpdate) const;
    bool Relayout(const GpuSkinning& skinning, const std::vector<uint32_t>& frameSlots);
    void FillGeometries(const GpuSkinning::RtMesh& mesh, D3D12_GPU_VIRTUAL_ADDRESS vertices);

    Context m_context;
    RayTracing::DeformingBlasSettings m_settings;
    bool m_layoutValid = false;
    std::vector<Slot> m_slots;                       // 배치 (프레임 순서에서 인스턴스가 있는 프록시만)
    std::vector<uint32_t> m_frameSlot;               // 프레임 순서 i → 슬롯 번호 (없으면 UINT32_MAX)
    std::vector<D3D12_GPU_VIRTUAL_ADDRESS> m_addresses; // 프레임 순서 i → BLAS 주소 (없으면 0)
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> m_geometries;
    std::vector<Build> m_builds;
    RHI::GpuResource m_result;
    RHI::GpuResource m_scratch;
    uint64_t m_resultCapacity = 0;
    uint64_t m_scratchCapacity = 0;
    Stats m_stats;
};
