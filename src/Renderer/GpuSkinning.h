#pragma once

#include "Asset/SceneData.h"
#include "Math/Matrix.h"
#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"
#include "RenderGraph/RenderGraphTypes.h"
#include "Renderer/GpuScene.h"
#include "Renderer/MeshPass.h"
#include "Renderer/SceneProxy.h"
#include "Renderer/SkinningPass.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace RHI
{
    class CommandQueue;
    class DeferredReleaseQueue;
    class DescriptorHeap;
    class UploadRing;
}

namespace RG
{
    class RenderGraph;
}

// 스킨드 정점을 어디서 만드나 (M10-2, 결정 0070). 둘 다 결과를 같은 스킨드 정점 풀에 두고 그리기·오브젝트 모션은 같다.
enum class SkinningMode : uint8_t
{
    Gpu, // compute 패스가 풀에 쓴다 (기본)
    Cpu, // 렌더 쪽 CPU가 Anim::SkinVertices(0069 기준 구현)로 스키닝해 업로드 링에 쓰고, 복사 패스가 풀로 옮긴다 (비교용)
};
const char* SkinningModeName(SkinningMode mode);
// "gpu", "cpu". 모르는 이름이면 false.
bool ParseSkinningMode(std::wstring_view name, SkinningMode& out);

struct SkinningOptions
{
    SkinningMode mode = SkinningMode::Gpu;
    // false면 스킨드 프록시의 오브젝트 모션이 world 변화만 본다 (앞 스킨드 위치 대신 지금 위치). rigid 모션과의 비교 캡처용
    // (--skinned-motion rigid).
    bool skinnedMotion = true;
    // 0이 아니면 이 프레임의 풀을 readback으로 읽어 CPU 기준(Anim::SkinVertices)과 비교하고 로그에 남긴다 (--skinning-verify N).
    uint64_t verifyFrame = 0;
};

using SkinnedMeshId = uint32_t;
inline constexpr SkinnedMeshId kInvalidSkinnedMesh = UINT32_MAX;

// 스킨드 메시 로드 명령의 결과. 게임 쪽이 flush 뒤에 읽는다.
struct SkinnedMeshLoadResult
{
    bool loaded = false;
    SkinnedMeshId id = kInvalidSkinnedMesh;
    uint32_t vertices = 0;
    uint32_t joints = 0;
    uint32_t draws = 0;
    double uploadMs = 0.0;
};

// 스킨드 메시와 그 프록시의 스키닝 (M10-2, 결정 0070, 0071, 0072). UE의 GPU Skin Cache에 해당한다.
//
// - 스킨드 메시: glTF(Asset::Scene, 스킨 하나)를 GpuScene으로 올린 것(바인드 정점, 인덱스, 머티리얼, draw 목록)과 관절 영향 버퍼
//   (Asset::SkinVertex 24 B, 정점과 같은 순서). CPU 씬은 shared_ptr로 들고 있다 (CPU 경로와 검사가 읽는다).
// - 스킨드 프록시(ProxyMesh::Skinned): 프록시 표의 SceneObject(world, 색) + 여기의 인스턴스(메시, 풀 자리, 팔레트).
// - 스킨드 정점 풀: Asset::Vertex 48 B 버퍼 두 장(지금·앞). 프레임 F는 풀[F % 2]에 쓰고 풀[(F - 1) % 2]를 앞 위치로 읽는다.
//   프록시는 두 풀에서 같은 자리(정점 오프셋)를 쓴다. 풀은 프레임마다 render graph에 COMMON으로 import한다
//   (버퍼는 리스트 끝에서 COMMON으로 decay하고 다음 리스트에서 암묵 승격한다, 결정 0027·0071).
// - 앞 위치가 있는 조건: 그 프록시를 바로 앞 프레임(F - 1)에 스키닝했고, 그 뒤 풀을 다시 만들지 않았고, 이 프레임이 cut이 아님.
//   없으면 지금 위치를 앞 위치로 쓴다 (스킨드 모션 0, world 모션만. 생성 프레임, 순간이동·재시작, 씬을 그리지 않은 프레임 뒤).
// - 그리기: 프록시마다, 메시 draw(primitive)마다 draw 하나. 머티리얼은 메시의 머티리얼 버퍼(씬과 같은 MaterialData)다 (결정 0072).
//
// 렌더 쪽 소유 스레드에서만 쓴다.
class GpuSkinning
{
public:
    // ObjectMotion·G-buffer 모션 PSO의 정점 입력 슬롯 1(앞 위치)을 묶나.
    enum class Streams : uint8_t
    {
        Current,
        CurrentAndPrevious,
    };

    // 이 프레임 그래프에 import한 풀. 스키닝 패스가 current에 쓰고, 그리는 패스가 읽는다. previous는 앞 위치를 읽는 프록시가
    // 하나라도 있을 때만 유효하다.
    struct FrameResources
    {
        RG::ResourceHandle current;
        RG::ResourceHandle previous;
    };

    struct Stats
    {
        uint64_t frames = 0;             // 스키닝한 프레임
        uint64_t instanceFrames = 0;     // 프록시 × 프레임
        uint64_t vertexFrames = 0;       // 스키닝한 정점 × 프레임
        uint64_t previousValidFrames = 0; // 앞 위치가 있던 프록시 × 프레임
        uint64_t uploadBytes = 0;        // 업로드 링에 쓴 바이트 (GPU: 팔레트, CPU: 스킨드 정점)
        int64_t prepareTicks = 0;        // Prepare 전체 (QPC tick)
        int64_t cpuSkinTicks = 0;        // CPU 경로의 Anim::SkinVertices
        int64_t cpuCopyTicks = 0;        // CPU 경로의 업로드 링 memcpy
        uint32_t poolGrows = 0;
        uint64_t poolBytes = 0;          // 풀 한 장의 바이트
        uint32_t verifyRuns = 0;
        uint32_t verifyFailures = 0;
    };

    // RT용 hit 조회 (M10-3, 결정 0075): 스킨드 메시의 primitive 표와 프레임마다 읽을 풀의 raw SRV.
    struct RtPrimitive
    {
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        uint32_t baseVertex = 0;
        uint32_t vertexCount = 0; // 이 primitive의 인덱스가 닿는 정점 수 (최대 인덱스 + 1)
    };
    struct RtMesh
    {
        uint32_t geometryTableSrv = 0xFFFFFFFFu; // StructuredBuffer<RayTracing::GeometryRecord> (primitive 순서, baseVertex는 메시 기준)
        uint32_t indexSrv = 0xFFFFFFFFu;         // ByteAddressBuffer (R32, 메시 GpuScene 인덱스 버퍼 전체)
        uint32_t materialSrv = 0xFFFFFFFFu;      // StructuredBuffer<MaterialData> (메시 GpuScene)
        D3D12_GPU_VIRTUAL_ADDRESS indexBuffer = 0;
        std::span<const RtPrimitive> primitives;
    };
    // 이 프레임 i번째 스킨드 프록시 (프록시 표 Skinned 목록 순서). mesh가 kInvalidSkinnedMesh면 인스턴스가 없다 (그리지 않는다).
    struct FrameInstanceView
    {
        ProxyId id = kInvalidProxyId;
        SkinnedMeshId mesh = kInvalidSkinnedMesh;
        uint32_t offset = 0;
        uint64_t poseRevision = 0;
    };

    bool Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::DescriptorHeap& heap, const SkinningOptions& options);
    const SkinningOptions& Options() const { return m_options; }

    // 스킨드 메시를 올린다 (GpuScene 업로드 + 관절 영향 버퍼, GPU 완료까지 기다린다). 실패하면 kInvalidSkinnedMesh.
    SkinnedMeshId LoadMesh(const GpuScene::Context& context, std::shared_ptr<const Asset::Scene> scene, SkinnedMeshLoadResult& result);
    // 메시를 지연 삭제 큐로 넘긴다. 그 메시의 프록시가 남아 있으면 경고하고 그 프록시도 놓는다 (그리지 않는다).
    void UnloadMesh(SkinnedMeshId mesh, RHI::DeferredReleaseQueue& releaseQueue, RHI::DescriptorHeap& heap);

    // 프록시 인스턴스. 풀에 자리를 잡는다 (모자라면 풀을 키운다: 옛 풀은 지연 삭제, 모든 프록시의 앞 위치가 한 프레임 없다).
    bool CreateInstance(ProxyId id, SkinnedMeshId mesh, RHI::DeferredReleaseQueue& releaseQueue);
    void DestroyInstance(ProxyId id);
    // 관절 팔레트 (메시 관절 수만큼). 보내지 않은 프록시는 단위 행렬(바인드 포즈)이다. 값이 바뀌면 포즈 번호를 올린다 (스킨드 BLAS가 본다).
    void SetPose(ProxyId id, std::span<const Math::Mat4> palette);
    // 이 프레임은 앞 위치를 쓰지 않는다 (순간이동·재시작, 결정 0061의 cut). frame은 명령 뒤에 그릴 프레임 번호.
    void MarkCut(ProxyId id, uint64_t frame);
    uint32_t JointCount(SkinnedMeshId mesh) const;
    bool HasInstance(ProxyId id) const { return id < m_instances.size() && m_instances[id].mesh != kInvalidSkinnedMesh; }

    // 이 프레임의 스키닝 입력을 업로드 링에 쓴다. ids는 프록시 표의 Skinned 목록 순서(오브젝트 배열과 같은 순서)다.
    // GPU 경로는 팔레트, CPU 경로는 스킨드 정점 전체. 그 뒤 Declare가 그래프에 패스를 넣는다.
    void Prepare(uint64_t frame, std::span<const ProxyId> ids, RHI::UploadRing& uploadRing);
    // 풀을 import하고 스키닝 패스(GPU: Skinning compute, CPU: SkinningCopy)와, 검사 프레임이면 readback 복사를 넣는다.
    // 이 프레임에 그리는 프록시의 "마지막으로 스키닝한 프레임"을 여기서 남긴다 (패스를 넣은 프레임만 앞 위치가 된다).
    FrameResources Declare(RG::RenderGraph& graph);
    // 그리는 패스의 기록. pipelines는 GpuScene::Pipeline 순서 넷 (MeshPass 루트 시그니처, Asset::Vertex 입력, Streams에 맞는 입력 배치).
    // objects는 Skinned 목록을 올린 오브젝트 배열 (previousByteOffset은 모션 PSO만 읽는다). 기록한 draw 수를 돌려준다.
    uint32_t RecordDraws(ID3D12GraphicsCommandList* list, const MeshPass& meshPass, D3D12_GPU_VIRTUAL_ADDRESS frameConstants,
        const MeshPass::ObjectBuffer& objects, std::span<ID3D12PipelineState* const> pipelines, Streams streams) const;
    // 제출 뒤: 검사 프레임이었으면 GPU를 기다려 readback을 CPU 기준과 비교한다. fenceValue는 그 프레임의 펜스 값.
    void FinishFrame(RHI::CommandQueue& queue, uint64_t fenceValue, RHI::DeferredReleaseQueue& releaseQueue);

    // 이 프레임에 앞 위치를 읽는 프록시가 있나 (Prepare 뒤).
    bool AnyPrevious() const { return m_frame.anyPrevious; }
    uint32_t FrameInstances() const { return static_cast<uint32_t>(m_frame.draws.size()); }
    // Prepare한 프레임 번호 (아직 없으면 UINT64_MAX)와 그 프레임의 i번째 프록시.
    uint64_t FrameIndex() const { return m_frame.index; }
    FrameInstanceView FrameInstance(uint32_t i) const;
    // 이 프레임이 쓰는 풀 (프레임 % 2)과 풀의 GPU 주소·raw SRV (스킨드 BLAS 빌드 입력과 반사 hit 정점 읽기, M10-3).
    uint32_t CurrentPool() const { return m_frame.currentPool; }
    D3D12_GPU_VIRTUAL_ADDRESS PoolAddress(uint32_t pool) const { return m_pools[pool].GpuAddress(); }
    uint32_t PoolSrv(uint32_t pool) const { return m_poolSrv[pool]; }
    bool GetRtMesh(SkinnedMeshId mesh, RtMesh& out) const;
    const Stats& GetStats() const { return m_stats; }

    // 모든 메시와 풀을 지연 삭제 큐로 넘긴다 (종료).
    void ReleaseAll(RHI::DeferredReleaseQueue& releaseQueue, RHI::DescriptorHeap& heap);
    // 살아 있는 인스턴스가 없으면 두 풀과 풀 SRV를 지연 삭제 큐로 넘긴다 (씬 내리기, M10-3). 다음 CreateInstance가 처음 크기로 다시 만든다.
    // 씬 재로드 검사의 "내린 채" 상태가 처음(풀을 만들기 전)과 같아야 한다.
    void ReleasePoolsIfUnused(RHI::DeferredReleaseQueue& releaseQueue);

private:
    struct SkinRange
    {
        uint32_t baseVertex = 0;
        uint32_t vertexCount = 0;
        uint32_t firstSkinVertex = 0;
    };

    struct Mesh
    {
        std::shared_ptr<const Asset::Scene> scene;
        std::unique_ptr<GpuScene> geometry;
        RHI::GpuResource influences; // Asset::SkinVertex × vertexCount (스킨 없는 정점은 가중치 0)
        std::vector<SkinRange> skinRanges;
        uint32_t vertexCount = 0;
        uint32_t jointCount = 0;
        bool hasUnskinned = false; // 스킨이 없는 primitive의 정점이 있다 (CPU 경로가 바인드 정점을 먼저 복사한다)
        // RT hit 조회 (M10-3): GpuScene draw 순서의 GeometryRecord 표(UPLOAD 힙)와 인덱스 raw SRV.
        std::vector<RtPrimitive> rtPrimitives;
        RHI::GpuResource rtTable;
        uint32_t rtTableSrv = 0xFFFFFFFFu;
        uint32_t rtIndexSrv = 0xFFFFFFFFu;
    };

    struct Instance
    {
        SkinnedMeshId mesh = kInvalidSkinnedMesh;
        uint32_t offset = 0; // 풀 안의 첫 정점
        std::vector<Math::Mat4> palette;
        uint64_t skinnedFrame = UINT64_MAX; // 마지막으로 풀에 쓴 프레임 (풀을 다시 만들면 지운다)
        uint64_t cutFrame = UINT64_MAX;
        uint64_t poseRevision = 1;          // 팔레트 값이 바뀔 때마다 올린다 (생성 때 1)
    };

    struct FreeRange
    {
        uint32_t offset = 0;
        uint32_t count = 0;
    };

    // 이 프레임 (Prepare가 채우고 Declare·RecordDraws·FinishFrame이 읽는다).
    struct FrameDraw
    {
        ProxyId id = kInvalidProxyId;
        SkinnedMeshId mesh = kInvalidSkinnedMesh;
        uint32_t offset = 0;
        bool previousValid = false;
        uint64_t poseRevision = 0;
        D3D12_GPU_VIRTUAL_ADDRESS palette = 0; // GPU 경로
        uint64_t uploadOffset = 0;             // CPU 경로: 업로드 링 안의 스킨드 정점
    };
    struct Frame
    {
        uint64_t index = UINT64_MAX;
        uint32_t currentPool = 0;
        bool anyPrevious = false;
        ID3D12Resource* uploadResource = nullptr;
        std::vector<FrameDraw> draws;
        // 검사 프레임: readback과 그 프레임 팔레트의 사본
        RHI::GpuResource readback;
        uint64_t readbackBytes = 0;
        std::vector<std::vector<Math::Mat4>> verifyPalettes;
    };

    bool AllocateRange(uint32_t count, uint32_t& offset);
    bool CreateRtMesh(Mesh& mesh, const GpuScene::Context& context);
    void ReleasePoolSrvs();
    void ReleaseRange(uint32_t offset, uint32_t count);
    // 풀 두 장을 capacity 정점으로 다시 만들고 살아 있는 인스턴스를 앞에서부터 다시 놓는다.
    bool GrowPools(uint32_t capacity, RHI::DeferredReleaseQueue& releaseQueue);
    D3D12_VERTEX_BUFFER_VIEW PoolView(uint32_t pool, uint32_t offset, uint32_t vertexCount) const;
    void SkinOnCpu(const Mesh& mesh, std::span<const Math::Mat4> palette, std::span<Asset::Vertex> out) const;

    SkinningOptions m_options;
    SkinningPass m_pass;
    RHI::GpuAllocator* m_allocator = nullptr;
    RHI::DescriptorHeap* m_heap = nullptr;
    std::vector<std::unique_ptr<Mesh>> m_meshes; // SkinnedMeshId로 찾는다 (놓은 자리는 nullptr)
    std::vector<Instance> m_instances;           // ProxyId로 찾는다
    RHI::GpuResource m_pools[2];
    uint32_t m_poolSrv[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu }; // 풀 전체의 raw SRV (풀을 다시 만들 때 같이)
    uint32_t m_poolCapacity = 0; // 정점
    uint32_t m_poolUsed = 0;     // 자리를 잡은 정점 합
    std::vector<FreeRange> m_free;
    Frame m_frame;
    std::vector<Asset::Vertex> m_cpuScratch;
    Stats m_stats;
};
