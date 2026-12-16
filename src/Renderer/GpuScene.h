#pragma once

#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"
#include "Renderer/RayTracingGeometry.h"
#include "Renderer/SceneView.h"

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

namespace Asset
{
    struct Scene;
}

namespace RHI
{
    class CommandQueue;
    class DeferredReleaseQueue;
    class DescriptorHeap;
}

class MipGenPass;

namespace RG
{
    class RenderGraph;
    class PassObserver;
}

// 씬 텍스처의 로드 뒤 고정 상태 (M4-3). 메시 패스는 픽셀 셰이더에서 읽고, 밉 생성(compute)은 마지막 읽기를 이 상태로 바로 옮겨
// 끝 전이를 줄인다 (로드 그래프의 import final, 결정 0027의 "읽기 전용 리소스는 그래프 밖 고정 상태").
inline constexpr D3D12_RESOURCE_STATES kSceneTextureState =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

// 텍스처 밉을 어디서 만드나 (결정 0019).
enum class MipGeneration : uint8_t
{
    None, // 밉 0만 (비교용)
    Cpu,  // CPU 박스 필터 (Asset::GenerateMipChain, 여러 스레드) 후 모든 밉을 업로드
    Gpu,  // 밉 0만 업로드하고 compute(MipGenPass)로 만든다
};
const char* MipGenerationName(MipGeneration mode);
// "none", "cpu", "gpu". 모르는 이름이면 false.
bool ParseMipGeneration(std::wstring_view name, MipGeneration& out);

struct SceneUploadOptions
{
    MipGeneration mips = MipGeneration::Gpu;
    // 0이면 업로드 전체 크기의 UPLOAD 버퍼 하나. 0이 아니면 이 크기의 UPLOAD 버퍼 두 개를 번갈아 쓴다 (StagingUploader).
    // 기본 16MiB × 2 (결정 0019: Sponza에서 버퍼 하나보다 25% 빠르고 non-local 최대치가 1/4). 가장 큰 복사 단위보다
    // 작으면 그 크기로 키운다.
    uint64_t stagingBufferBytes = 16ull * 1024 * 1024;
    // CPU 밉 스레드 수. 0이면 하드웨어 스레드 수.
    uint32_t cpuMipThreads = 0;
    // 이미 씬이 있을 때 Renderer::LoadScene이 옛 씬을 어떻게 놓는가 (결정 0020).
    // true: 옛 씬을 지연 삭제 큐에 넣고 GPU를 기다려(Flush) 바로 파괴한 뒤 새 씬을 올린다. 메모리 최대치가 씬 하나이고
    //       새 씬이 옛 씬이 쓰던 블록에 들어간다. 업로드도 GPU 완료를 기다리므로 대기가 하나 더 붙는 정도다.
    // false: 옛 씬은 평소처럼 GPU가 다 쓴 뒤의 BeginFrame에서 파괴된다. 업로드하는 동안 두 씬이 함께 있다 (비교용).
    bool flushPreviousScene = true;
    // 씬 BLAS (M6-1, 결정 0042). 기본 끔.
    BlasBuildOptions rayTracing;
};

// 씬 업로드 한 번의 기록. 로그 한 줄과 --scene-load-csv의 한 행이 된다.
struct SceneUploadStats
{
    uint32_t textures = 0;
    uint32_t mipLevels = 0;          // 모든 텍스처의 밉 수 합
    uint64_t texturePixelBytes = 0;  // RGBA8 밉 포함 (정렬 전)
    uint64_t textureAllocatedBytes = 0; // D3D12MA가 잡은 바이트 (정렬 포함)
    uint64_t bufferAllocatedBytes = 0;  // 정점, 인덱스, 머티리얼
    uint32_t committedTextures = 0;
    uint32_t materials = 0;
    uint32_t draws = 0;
    uint32_t descriptors = 0;        // 씬이 계속 쥐는 bindless 인덱스 (텍스처 SRV + 머티리얼 SRV)
    uint32_t mipGenDescriptors = 0;  // 밉 생성 중에만 쓴 인덱스
    uint32_t mipGenDispatches = 0;
    uint32_t mipGenBarriers = 0;     // M4-3부터 로드 그래프의 배리어 전체 (밉 생성 전이 + 밉이 없는 텍스처의 끝 전이)
    // 로드 그래프 (M4-3): 업로드 제출마다 하나. 남은 패스 수와 ResourceBarrier 호출 수 합, 선언 + 컴파일 CPU 시간 합.
    uint32_t loadGraphPasses = 0;
    uint32_t loadGraphBarrierCalls = 0;
    double loadGraphMs = 0.0;
    uint32_t cpuMipThreads = 0;
    // CPU 시간 (ms)
    double cpuMipMs = 0.0;      // CPU 밉 생성 (Cpu 모드)
    double createMs = 0.0;      // 리소스와 뷰 생성
    double recordMs = 0.0;      // 원본 쓰기(memcpy) + 복사·밉 명령 기록 + 제출 (버퍼 둘이면 대기 포함)
    double waitMs = 0.0;        // 마지막 제출이 끝날 때까지 대기
    double totalMs = 0.0;       // 전체 (CPU 씬 데이터를 받은 뒤부터 GPU 완료까지)
    double replaceWaitMs = 0.0; // 옛 씬을 놓고 GPU를 기다려 파괴한 시간 (flushPreviousScene, 옛 씬이 있을 때만. totalMs 밖)
    // GPU 시간 (ms, timestamp)
    double gpuCopyMs = 0.0;
    double gpuMipMs = 0.0;      // 밉 생성과 상태 전환
    double gpuSpanMs = 0.0;
    // 원본 버퍼
    uint32_t submits = 0;
    uint64_t stagingCapacity = 0;
    uint64_t stagingBytes = 0;
    uint32_t stagingStalls = 0;
    double stagingStallMs = 0.0;
    // DXGI local 사용량 (업로드 전, 업로드 직후). 원본 버퍼는 non-local이다.
    uint64_t localBefore = 0;
    uint64_t localAfter = 0;
    uint64_t nonLocalBefore = 0;
    uint64_t nonLocalPeak = 0;  // 원본 버퍼를 아직 놓지 않은 시점
    // BLAS 빌드 (M6-1). totalMs 안에 들어간다. 만들지 않았으면 blas.built == false.
    BlasBuildStats blas;
};

// glTF 씬(Asset::Scene)을 GPU로 올린 것. 정점·인덱스 버퍼 하나씩, 텍스처와 그 SRV, 머티리얼 버퍼(StructuredBuffer)와
// 그 SRV, 그리기 목록. 셰이더 쪽 머티리얼 배치는 shaders/Scene.hlsl의 MaterialData다.
//
// 수명: 리소스와 bindless 인덱스는 ReleaseTo로 지연 삭제 큐에 넘긴다 (결정 0015). 씬 재로드(M2-5)도 이 경로다.
class GpuScene
{
public:
    // 셰이더 MaterialData와 같은 배치 (64바이트).
    struct MaterialData
    {
        float baseColorFactor[4];
        uint32_t baseColorTexture;         // bindless SRV 인덱스, 없으면 0xFFFFFFFF
        uint32_t normalTexture;
        uint32_t metallicRoughnessTexture;
        uint32_t occlusionTexture;
        float alphaCutoff;
        float normalScale;
        float metallicFactor;
        float roughnessFactor;
        uint32_t samplers;                 // 슬롯마다 2비트: baseColor, normal, metallicRoughness, occlusion (MeshCommon.hlsli s0~s3)
        uint32_t flags;                    // kMaterialFlag*
        float occlusionStrength;           // glTF occlusionTexture.strength (M5-1, G-buffer가 쓴다)
        uint32_t padding;
    };
    static_assert(sizeof(MaterialData) == 64, "HLSL MaterialData와 크기가 같아야 한다");
    static constexpr uint32_t kMaterialFlagAlphaMask = 1u << 0;
    static constexpr uint32_t kMaterialFlagDoubleSided = 1u << 1;
    static constexpr uint32_t kMaterialFlagAlphaBlend = 1u << 2; // BLEND는 아직 MASK처럼 그린다 (M2 범위 밖)

    // 그리기 상태. MeshPass의 씬 PSO 번호다.
    enum Pipeline : uint8_t
    {
        kOpaque = 0,
        kOpaqueDoubleSided,
        kMasked,
        kMaskedDoubleSided,
        kPipelineCount,
    };

    struct Draw
    {
        uint32_t indexCount = 0;
        uint32_t firstIndex = 0;
        int32_t baseVertex = 0;
        uint32_t objectIndex = 0;   // 씬 오브젝트 번호 (메시 노드, Asset::Scene::meshNodes 순서)
        uint32_t materialIndex = 0; // 머티리얼 버퍼 안의 번호. 기본 머티리얼은 마지막
        Pipeline pipeline = kOpaque;
    };

    struct Context
    {
        ID3D12Device* device = nullptr;
        RHI::GpuAllocator* allocator = nullptr;
        RHI::CommandQueue* queue = nullptr;
        RHI::DeferredReleaseQueue* releaseQueue = nullptr;
        RHI::DescriptorHeap* bindlessHeap = nullptr;
        MipGenPass* mipGenPass = nullptr;
        // 로드 그래프 (M4-3). 업로드 제출마다 복사를 끝낸 텍스처를 import하고 밉 생성을 선언해 같은 리스트에 실행한 뒤 Reset한다.
        RG::RenderGraph* loadGraph = nullptr;
        RG::PassObserver* loadObserver = nullptr;
        // 비어 있지 않으면 그래프에 패스가 있는 첫 업로드 제출의 로드 그래프를 이 경로에 dot으로 쓴다 (--graph-dot, M4-4).
        std::filesystem::path loadGraphDot;
    };

    GpuScene() = default;
    ~GpuScene();

    GpuScene(const GpuScene&) = delete;
    GpuScene& operator=(const GpuScene&) = delete;

    // 모든 업로드를 제출하고 GPU가 끝날 때까지 기다린다. 원본 버퍼는 지연 삭제 큐로 넘긴다.
    // 실패하면 false. 그때까지 만든 리소스는 ReleaseTo로 놓아야 한다 (Renderer가 한다).
    bool Upload(const Context& context, const Asset::Scene& scene, const SceneUploadOptions& options, SceneUploadStats& stats);

    // 리소스와 bindless 인덱스를 지연 삭제 큐로 넘기고 비운다. GPU가 아직 그리고 있어도 된다.
    void ReleaseTo(RHI::DeferredReleaseQueue& queue, RHI::DescriptorHeap& heap);

    bool Empty() const { return m_draws.empty(); }
    const D3D12_VERTEX_BUFFER_VIEW& VertexBufferView() const { return m_vbv; }
    const D3D12_INDEX_BUFFER_VIEW& IndexBufferView() const { return m_ibv; }
    // 인덱스 버퍼 리소스 (스킨드 메시의 RT hit 조회가 raw SRV를 만든다, M10-3).
    ID3D12Resource* IndexBuffer() const { return m_indexBuffer.Get(); }
    uint32_t MaterialBufferIndex() const { return m_materialSrv; }
    // 파이프라인 순서로 정렬했다.
    const std::vector<Draw>& Draws() const { return m_draws; }
    // 씬 오브젝트(메시 노드) 수. Draw::objectIndex는 0 ~ ObjectCount() - 1이고 Asset::Scene::meshNodes 순서다.
    // 오브젝트의 트랜스폼은 여기 없다. 게임 쪽이 같은 번호로 씬 프록시(ProxyMesh::Scene)를 만든다 (M3-1, 결정 0022).
    uint32_t ObjectCount() const { return m_objectCount; }
    // 씬 BLAS와 hit 조회 표 (M6-1). BLAS를 만들지 않았으면 Empty().
    const RayTracingGeometry& RtGeometry() const { return m_rayTracing; }

private:
    struct GpuTexture
    {
        RHI::GpuResource resource;
        uint32_t srv = 0xFFFFFFFFu;
    };

    RHI::GpuResource m_vertexBuffer;
    RHI::GpuResource m_indexBuffer;
    RHI::GpuResource m_materialBuffer;
    D3D12_VERTEX_BUFFER_VIEW m_vbv{};
    D3D12_INDEX_BUFFER_VIEW m_ibv{};
    uint32_t m_materialSrv = 0xFFFFFFFFu;
    std::vector<GpuTexture> m_textures; // Asset::Scene::images와 같은 번호
    std::vector<Draw> m_draws;
    uint32_t m_objectCount = 0;
    RayTracingGeometry m_rayTracing;
};
