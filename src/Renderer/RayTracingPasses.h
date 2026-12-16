#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "RHI/RHICommon.h"

#include <cstdint>

namespace RHI
{
    class DeferredReleaseQueue;
}

// RT 패스 (M6-2, M6-4). 패스 선언(그래프)은 Renderer가 한다.
//
// - 자기 루트 시그니처 하나를 셋이 같이 쓴다: b0 루트 CBV(업로드 링), b1 루트 상수 8개(transient 인덱스), 머티리얼 샘플러 s0~s3.
//   디퍼드 라이팅의 루트 시그니처(DeferredPasses)와 따로 둔 이유는 결정 0046.
// - RT 디버그 보기 (M6-2, --debug-view rt-geometry): shaders/RayTracingDebug.hlsl, b0 RtViewConstants. 출력은 back buffer (_SRGB RTV).
// - RT 반사 (M6-4, 결정 0046): shaders/RayTracingReflections.hlsl, b0 RtReflectionConstants.
//   CSRtReflections(compute) → 반사 텍스처, PSReflectionComposite(가산 블렌드) / PSReflectionView(덮어쓰기) → SceneColorHDR.
//   합성 PSO는 HDR 포맷(RGBA16F, R11G11B10F)마다 미리 만든다 (실행 중 HDR 포맷이 바뀌어도 이 객체는 그대로다).
// - DXR Tier 1.1(inline RayQuery)을 지원하는 기기에서만 만든다.
class RayTracingPasses
{
public:
    // 반사 텍스처: rgb = 들어오는 빛, a = hit 거리 (m, 0 = 광선 없음). M6-5 디노이즈의 입력.
    static constexpr DXGI_FORMAT kReflectionFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    static constexpr uint32_t kReflectionGroupSize = 8; // CSRtReflections numthreads

    // 셰이더 RtViewConstants와 같은 배치 (루트 CBV b0).
    struct ViewConstants
    {
        Math::Mat4 inverseViewProjection;
        float cameraPosition[3] = { 0.0f, 0.0f, 0.0f };
        uint32_t tlas = UINT32_MAX;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t padding0 = 0;
        uint32_t padding1 = 0;
    };
    static_assert(sizeof(ViewConstants) == 96, "HLSL RtViewConstants와 크기가 같아야 한다");

    // 셰이더 RtReflectionConstants(shaders/RtReflectionCommon.hlsli)와 같은 배치 (루트 CBV b0, 라이팅 안 합성은 DeferredPasses b4).
    struct ReflectionConstants
    {
        Math::Mat4 inverseViewProjection;
        Math::Vec3 cameraPosition;
        uint32_t frameIndex = 0;
        Math::Vec3 lightDirection;
        uint32_t normalEncoding = 0;
        Math::Vec3 lightColor;
        uint32_t flags = 0;
        Math::Vec3 ambientColor;
        float maxRoughness = 0.0f;
        Math::Vec3 backgroundColor;
        float roughnessFade = 0.0f;
        uint32_t tlas = UINT32_MAX;
        uint32_t geometryTable = UINT32_MAX;
        uint32_t vertexBuffer = UINT32_MAX;
        uint32_t indexBuffer = UINT32_MAX;
        uint32_t materialBuffer = UINT32_MAX;
        uint32_t rayFlags = 0;
        float offsetPerMeter = 0.0f;
        float offsetMin = 0.0f;
        float rayMax = 0.0f;
        float pixelSpreadAngle = 0.0f;
        uint32_t overrideMode = 0;
        float overrideRoughness = 0.0f;
        float overrideMetallic = 0.0f;
        uint32_t debugView = 0;
        uint32_t resolutionShift = 0;
        uint32_t reversedZ = 0;
        // 동적 인스턴스 hit (M9-5 결정 0064, M10-3 결정 0075): 그 프레임 동적 인스턴스 표(RayTracing::DynamicInstanceRecord,
        // 동적 번호 순서)가 든 업로드 링 SRV와 표의 바이트 오프셋. 동적 인스턴스가 없으면 UINT32_MAX (셰이더가 읽지 않는다).
        uint32_t dynamicInstanceBuffer = UINT32_MAX;
        uint32_t dynamicInstanceOffset = 0;
        uint32_t dynamicPadding0 = 0;
        uint32_t dynamicPadding1 = 0;
        uint32_t dynamicPadding2 = 0;
        uint32_t padding0 = 0;
        uint32_t padding1 = 0;
        uint32_t padding2 = 0;
    };
    static_assert(sizeof(ReflectionConstants) == 240, "HLSL RtReflectionConstants와 크기가 같아야 한다");
    static constexpr uint32_t kFlagGgx = 1u << 0;
    static constexpr uint32_t kFlagRayCone = 1u << 1;
    static constexpr uint32_t kFlagHitShadows = 1u << 2;

    // 셰이더 RtReflectionResources와 같은 배치 (루트 상수 8개). 그래프 Compile 뒤 실행 람다에서 채운다.
    struct ReflectionResources
    {
        uint32_t gbuffer[3] = { UINT32_MAX, UINT32_MAX, UINT32_MAX };
        uint32_t depth = UINT32_MAX;
        uint32_t reflection = UINT32_MAX;       // SRV (합성)
        uint32_t reflectionOutput = UINT32_MAX; // UAV (반사 패스)
        uint32_t width = 0;                     // 화면 크기
        uint32_t height = 0;
    };
    static constexpr uint32_t kResourceConstantCount = sizeof(ReflectionResources) / 4;
    static_assert(kResourceConstantCount == 8, "HLSL RtReflectionResources와 크기가 같아야 한다");

    bool Initialize(ID3D12Device* device, DXGI_FORMAT backBufferRtvFormat);

    void RecordGeometryView(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, uint32_t width, uint32_t height,
        D3D12_CPU_DESCRIPTOR_HANDLE backBufferRtv) const;
    // 반사 패스: resources.reflectionOutput(UAV, 크기 = 화면 >> resolutionShift)에 dispatch.
    void RecordReflections(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const ReflectionResources& resources,
        uint32_t resolutionShift) const;
    // 합성: hdrRtv에 풀스크린 삼각형. view면 반사 보기(덮어쓰기), 아니면 가산 블렌드. hdrFormat은 SceneColorHDR 포맷.
    void RecordReflectionComposite(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const ReflectionResources& resources,
        D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv, DXGI_FORMAT hdrFormat, bool view) const;

    void ReleaseTo(RHI::DeferredReleaseQueue& releaseQueue);

private:
    static constexpr uint32_t kHdrFormatCount = 2; // RGBA16F, R11G11B10F

    bool CreateRootSignature(ID3D12Device* device);
    bool CreateReflectionPipelines(ID3D12Device* device);
    void BindRoot(ID3D12GraphicsCommandList* list, bool compute, D3D12_GPU_VIRTUAL_ADDRESS constants, const ReflectionResources& resources) const;

    RHI::ComPtr<ID3D12RootSignature> m_rootSignature;
    RHI::ComPtr<ID3D12PipelineState> m_geometryViewPipeline;
    RHI::ComPtr<ID3D12PipelineState> m_reflectionPipeline;                    // M6-4
    RHI::ComPtr<ID3D12PipelineState> m_compositePipelines[kHdrFormatCount];   // 가산 블렌드
    RHI::ComPtr<ID3D12PipelineState> m_viewPipelines[kHdrFormatCount];        // 반사 보기 (덮어쓰기)
};
