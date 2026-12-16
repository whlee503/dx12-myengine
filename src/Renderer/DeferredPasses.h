#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "RHI/RHICommon.h"
#include "Renderer/GpuScene.h"
#include "Renderer/MeshPass.h"
#include "Renderer/RenderFeatures.h"

#include <cstdint>
#include <span>
#include <string>

namespace RHI
{
    class DeferredReleaseQueue;
}

// 디퍼드 경로의 PSO와 기록 (M5-1, 결정 0033, 0034). 패스 선언(그래프)은 Renderer::RecordFrameGraph가 한다.
//
// - G-buffer: MeshPass의 루트 시그니처와 씬 정점 셰이더를 그대로 쓰고 PS만 다르다 (shaders/GBuffer.hlsl). 렌더 타깃 3개 + 깊이.
//   PSO는 GpuScene::Pipeline 순서(불투명, 불투명 양면, 알파 테스트, 알파 테스트 양면)로 넷이고, 레이아웃(노멀 포맷)은 Initialize에서 정한다.
// - 라이팅과 톤매핑: 자기 루트 시그니처 (shaders/DeferredLighting.hlsl 머리 주석). 라이팅은 풀스크린 PS 또는 compute.
// - 캐스케이드 섀도우 깊이 (M5-3, 결정 0038): MeshPass의 루트 시그니처, shaders/ShadowDepth.hlsl. PSO 넷 (GpuScene::Pipeline 순서).
//   그림자를 켜면 라이팅 PSO가 PSLightingShadowN(필터 크기 N)이 된다. 끄면 M5-1의 PSLighting 그대로다.
// - RT 섀도우 (M6-3, 결정 0045): 그림자 방식이 RayTraced면 CSM PSO(TLAS가 없는 프레임의 대체)에 더해 RT 라이팅 PSO
//   (Mask: PSLightingShadowMask, Inline: PSLightingShadowRay)와 마스크 패스 PSO(CSRtShadowMask)를 만든다. 같은 루트 시그니처.
// - RT 반사 (M6-4, 결정 0046): 기본은 라이팅 뒤 합성 패스(RayTracingPasses)라 여기 PSO는 그대로다. --rt-reflection-composite lighting이면
//   라이팅 PSO마다 *Reflect 판(반사 앰비언트 자리를 반사 텍스처로)을 더 만든다. 루트 b3에 반사 SRV, b4에 반사 상수.
class DeferredPasses
{
public:
    static constexpr uint32_t kGBufferCount = 3;
    // --motion-vectors gbuffer의 네 번째 타깃 (TemporalPasses::kVelocityFormat과 같다).
    static constexpr DXGI_FORMAT kVelocityFormat = DXGI_FORMAT_R16G16_FLOAT;
    static constexpr uint32_t kComputeGroupSize = 8; // CSLighting numthreads
    static constexpr uint32_t kMaxCascades = 4;      // CascadeShadows::kMaxCascades와 같다
    static constexpr DXGI_FORMAT kShadowMapFormat = DXGI_FORMAT_D32_FLOAT;
    static constexpr float kShadowClearDepth = 1.0f;
    // RT 섀도우 마스크 (M6-3, 결정 0045). 1 = 빛을 받음. 하드 섀도우는 0/1뿐이고 소프트(원뿔 표본)도 픽셀당 광선 하나라 0/1이다.
    static constexpr DXGI_FORMAT kShadowMaskFormat = DXGI_FORMAT_R8_UNORM;
    static constexpr uint32_t kRtShadowGroupSize = 8; // CSRtShadowMask numthreads
    // 섀도우 깊이 PSO의 기울기 비례 bias와 라이팅의 노멀 오프셋은 ShadowSettings::slopeBias, normalOffsetTexels (M5-5, 근거는 결정 0038).

    // 셰이더 DeferredConstants와 같은 배치 (루트 CBV, 업로드 링에 프레임마다).
    struct Constants
    {
        Math::Mat4 inverseViewProjection;
        Math::Vec3 cameraPosition;
        uint32_t debugView = 0;
        Math::Vec3 lightDirection;
        uint32_t normalEncoding = 0;
        Math::Vec3 lightColor;
        float exposure = 1.0f;
        Math::Vec3 ambientColor;
        uint32_t padding0 = 0;
        Math::Vec3 backgroundColor;
        uint32_t padding1 = 0;
    };
    static_assert(sizeof(Constants) == 144, "HLSL DeferredConstants와 크기가 같아야 한다");

    // 셰이더 DeferredResources와 같은 배치 (루트 상수 8개). 그래프 Compile 뒤 실행 람다에서 채운다.
    struct Resources
    {
        uint32_t gbuffer[kGBufferCount] = { UINT32_MAX, UINT32_MAX, UINT32_MAX };
        uint32_t depth = UINT32_MAX;
        uint32_t hdr = UINT32_MAX;
        uint32_t hdrOutput = UINT32_MAX;
        uint32_t width = 0;
        uint32_t height = 0;
    };
    static constexpr uint32_t kResourceConstantCount = sizeof(Resources) / 4;
    static_assert(kResourceConstantCount == 8, "HLSL DeferredResources와 크기가 같아야 한다");

    // 셰이더 ShadowConstants와 같은 배치 (루트 CBV b2, 업로드 링에 프레임마다). M5-3.
    struct ShadowConstants
    {
        Math::Mat4 cascadeViewProjection[kMaxCascades];
        float splitFar[kMaxCascades] = {};
        float normalOffset[kMaxCascades] = {};
        Math::Vec3 cameraForward;
        uint32_t cascadeCount = 0;
        float texelSize = 0.0f;
        float blendFraction = 0.0f;
        uint32_t reversedZ = 0;
        uint32_t padding = 0;
        // RT 섀도우 (M6-3, 결정 0045). CSM이면 셰이더가 읽지 않는다.
        uint32_t tlas = UINT32_MAX;           // RaytracingAccelerationStructure SRV
        uint32_t geometryTable = UINT32_MAX;  // StructuredBuffer<GeometryRecord> (결정 0042)
        uint32_t vertexBuffer = UINT32_MAX;   // ByteAddressBuffer 씬 정점
        uint32_t indexBuffer = UINT32_MAX;    // ByteAddressBuffer 씬 인덱스 (R32)
        uint32_t materialBuffer = UINT32_MAX; // StructuredBuffer<MaterialData>
        uint32_t rayFlags = 0;                // TraceRayInline의 실행 시간 플래그 (컬링, 알파 테스트 끔이면 FORCE_OPAQUE)
        uint32_t frameIndex = 0;              // 원뿔 표본의 난수 씨앗
        float coneTan = 0.0f;                 // tan(태양 반각). 0이면 하드 섀도우
        float offsetPerMeter = 0.0f;          // 광선 원점 노멀 오프셋 = 카메라 거리 × 이 값 (픽셀 크기 × 배수)
        float offsetMin = 0.0f;               // 오프셋 하한 (m)
        float rayMax = 0.0f;                  // TMax (m)
        uint32_t rtPadding = 0;
    };
    static_assert(sizeof(ShadowConstants) == 368, "HLSL ShadowConstants와 크기가 같아야 한다");

    // 라이팅과 톤매핑이 함께 묶는 그림자 루트 파라미터. 그림자 끔이면 constants는 아무 유효한 CBV 주소(셰이더가 읽지 않는다),
    // shadowMap은 UINT32_MAX다. 루트 시그니처의 모든 파라미터를 그리기 전에 채운다.
    // reflection, reflectionConstants는 라이팅 안 RT 반사 합성(M6-4, *Reflect PSO)만 읽는다 (0이면 constants 주소를 대신 묶는다).
    struct ShadowBinding
    {
        D3D12_GPU_VIRTUAL_ADDRESS constants = 0;
        uint32_t shadowMap = UINT32_MAX;
        uint32_t reflection = UINT32_MAX;                  // 반사 텍스처 SRV
        D3D12_GPU_VIRTUAL_ADDRESS reflectionConstants = 0; // RayTracingPasses::ReflectionConstants (b4)
    };

    // meshRootSignature: MeshPass의 루트 시그니처 (G-buffer PSO가 같이 쓴다). backBufferRtvFormat: 톤매핑 출력 (_SRGB).
    bool Initialize(ID3D12Device* device, ID3D12RootSignature* meshRootSignature, const RenderFeatures& features,
        DXGI_FORMAT backBufferRtvFormat, DXGI_FORMAT depthFormat);

    const RenderFeatures& Features() const { return m_features; }
    DXGI_FORMAT GBufferFormat(uint32_t index) const { return m_gbufferFormats[index]; }
    DXGI_FORMAT HdrFormat() const { return m_hdrFormat; }
    // 1920x1080 같은 크기에서의 G-buffer 바이트 (깊이 제외, 정렬 전). 로그용.
    uint64_t GBufferBytesPerPixel() const;
    // 셰이더 kNormalEncoding* 값.
    uint32_t NormalEncoding() const { return static_cast<uint32_t>(m_features.gbufferLayout); }

    // G-buffer PSO 넷 (GpuScene::Pipeline 순서). MeshPass::RecordScene에 넘긴다.
    // --motion-vectors gbuffer(M5-4, 결정 0039)면 네 번째 타깃에 모션 벡터(kVelocityFormat)를 함께 쓰는 PSO다.
    std::span<ID3D12PipelineState* const> GBufferPipelines() const { return m_gbufferPipelineList; }
    bool GBufferWritesMotion() const { return m_features.motionVectors == MotionVectorMode::GBuffer; }
    // 섀도우 깊이 PSO 넷 (GpuScene::Pipeline 순서). 그림자 끔이면 비어 있다.
    std::span<ID3D12PipelineState* const> ShadowPipelines() const { return m_shadowPipelineList; }
    bool ShadowsEnabled() const { return m_features.shadows.enabled; }
    // 동적 메시 프록시(큐브, MeshVertex 입력) PSO (M9-1, 결정 0050, 0051). 씬과 같은 패스 안에서 씬 draw 뒤에 instanced로 그린다.
    // G-buffer는 GBufferPipelines와 같은 타깃 수(모션 포함)다. 섀도우는 그림자 끔이면 없다. 오브젝트 모션은 --motion-vectors depth의
    // MotionVectors 패스 뒤에 깊이 EQUAL(쓰기 없음)로 동적 프록시 픽셀의 Velocity만 덮어쓴다.
    ID3D12PipelineState* MeshGBufferPipeline() const { return m_meshGBufferPipeline.Get(); }
    ID3D12PipelineState* MeshShadowPipeline() const { return m_meshShadowPipeline.Get(); }
    ID3D12PipelineState* ObjectMotionPipeline() const { return m_objectMotionPipeline.Get(); }
    // 스킨드 프록시 PSO (M10-2, 결정 0072, 0073). 넷 다 GpuScene::Pipeline 순서다 (GpuSkinning::RecordDraws에 넘긴다). G-buffer는
    // GBufferPipelines와 같은 타깃이고, 모션 판(--motion-vectors gbuffer)이면 정점 입력 슬롯 1(앞 위치)을 읽는다. 오브젝트 모션은
    // 늘 슬롯 1을 읽는다 (양면 여부로 컬링만 다른 둘을 넷 자리에 놓았다). 섀도우는 ShadowPipelines를 그대로 쓴다.
    std::span<ID3D12PipelineState* const> SkinnedGBufferPipelines() const { return m_skinnedGBufferPipelineList; }
    std::span<ID3D12PipelineState* const> SkinnedObjectMotionPipelines() const { return m_skinnedObjectMotionPipelineList; }
    // RT 섀도우 PSO가 있나 (설정이 RayTraced). 프레임마다 TLAS가 있을 때만 쓴다.
    bool RayTracedShadows() const { return m_rtLightingPipeline != nullptr; }
    bool RtShadowMaskPass() const { return m_rtShadowMaskPipeline != nullptr; }
    // 라이팅 안 RT 반사 합성 PSO가 있나 (M6-4, --rt-reflection-composite lighting).
    bool LightingComposesReflections() const { return m_lightingReflectPipeline != nullptr; }
    bool ReversedZ() const { return m_features.depthMode == DepthMode::Reversed; }

    // 라이팅. Pixel이면 hdrRtv에 풀스크린 삼각형을 그린다 (렌더 타깃, 뷰포트는 여기서). Compute면 resources.hdrOutput에 dispatch.
    // rayTraced면 RT 라이팅 PSO (Mask면 shadow.shadowMap이 마스크 SRV, Inline이면 셰이더가 광선을 쏜다).
    // reflect면 반사 앰비언트 자리를 shadow.reflection 텍스처로 바꾼 PSO (M6-4, LightingComposesReflections일 때만).
    void RecordLighting(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        const ShadowBinding& shadow, D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv, bool rayTraced = false, bool reflect = false) const;
    // RT 섀도우 마스크 (M6-3): resources.depth·gbuffer[1] → resources.hdrOutput 자리의 마스크 UAV. compute.
    void RecordRtShadowMask(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        const ShadowBinding& shadow) const;
    // 톤매핑: resources.hdr → backBufferRtv.
    void RecordTonemap(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        const ShadowBinding& shadow, D3D12_CPU_DESCRIPTOR_HANDLE backBufferRtv) const;

    // 루트 시그니처와 PSO를 모두 지연 삭제 큐로 넘긴다 (실행 중 기능 변경, M5-5, 결정 0041). 앞 프레임의 리스트가 아직 GPU에서
    // 쓰고 있을 수 있으므로 바로 놓지 않는다. 그 뒤 이 객체는 쓰지 않는다.
    void ReleaseTo(RHI::DeferredReleaseQueue& releaseQueue);

private:
    bool CreateRootSignature(ID3D12Device* device);
    bool CreateGBufferPipelines(ID3D12Device* device, ID3D12RootSignature* meshRootSignature, DXGI_FORMAT depthFormat);
    bool CreateLightingPipelines(ID3D12Device* device, DXGI_FORMAT backBufferRtvFormat);
    bool CreateShadowPipelines(ID3D12Device* device, ID3D12RootSignature* meshRootSignature);
    bool CreateMeshPipelines(ID3D12Device* device, ID3D12RootSignature* meshRootSignature, DXGI_FORMAT depthFormat);
    bool CreateSkinnedPipelines(ID3D12Device* device, ID3D12RootSignature* meshRootSignature, DXGI_FORMAT depthFormat);
    bool CreateRtShadowPipelines(ID3D12Device* device);
    bool CreateReflectionLightingPipelines(ID3D12Device* device);
    bool CreateLightingPipeline(ID3D12Device* device, const std::wstring& suffix, RHI::ComPtr<ID3D12PipelineState>& out, const wchar_t* name);
    void SetViewport(ID3D12GraphicsCommandList* list, const Resources& resources) const;
    void BindRoot(ID3D12GraphicsCommandList* list, bool compute, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        const ShadowBinding& shadow) const;

    RenderFeatures m_features;
    DXGI_FORMAT m_gbufferFormats[kGBufferCount] = {};
    DXGI_FORMAT m_hdrFormat = DXGI_FORMAT_UNKNOWN;
    RHI::ComPtr<ID3D12PipelineState> m_gbufferPipelines[GpuScene::kPipelineCount];
    ID3D12PipelineState* m_gbufferPipelineList[GpuScene::kPipelineCount] = {};
    RHI::ComPtr<ID3D12PipelineState> m_shadowPipelines[GpuScene::kPipelineCount];
    ID3D12PipelineState* m_shadowPipelineList[GpuScene::kPipelineCount] = {};
    RHI::ComPtr<ID3D12PipelineState> m_meshGBufferPipeline;  // M9-1
    RHI::ComPtr<ID3D12PipelineState> m_meshShadowPipeline;   // M9-1 (그림자 켬)
    RHI::ComPtr<ID3D12PipelineState> m_objectMotionPipeline; // M9-1
    RHI::ComPtr<ID3D12PipelineState> m_skinnedGBufferPipelines[GpuScene::kPipelineCount]; // M10-2
    ID3D12PipelineState* m_skinnedGBufferPipelineList[GpuScene::kPipelineCount] = {};
    RHI::ComPtr<ID3D12PipelineState> m_skinnedObjectMotionPipelines[2]; // M10-2: 컬링 뒷면, 없음
    ID3D12PipelineState* m_skinnedObjectMotionPipelineList[GpuScene::kPipelineCount] = {};
    RHI::ComPtr<ID3D12RootSignature> m_rootSignature;
    RHI::ComPtr<ID3D12PipelineState> m_lightingPipeline;
    RHI::ComPtr<ID3D12PipelineState> m_rtLightingPipeline;   // M6-3
    RHI::ComPtr<ID3D12PipelineState> m_rtShadowMaskPipeline; // M6-3 (Mask만)
    RHI::ComPtr<ID3D12PipelineState> m_lightingReflectPipeline;   // M6-4: m_lightingPipeline의 *Reflect 판
    RHI::ComPtr<ID3D12PipelineState> m_rtLightingReflectPipeline; // M6-4: m_rtLightingPipeline의 *Reflect 판 (RT 섀도우일 때)
    RHI::ComPtr<ID3D12PipelineState> m_tonemapPipeline;
};
