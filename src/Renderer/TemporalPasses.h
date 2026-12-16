#pragma once

#include "Math/Matrix.h"
#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"
#include "Renderer/RenderFeatures.h"

#include <array>
#include <cstdint>

namespace RHI
{
    class DeferredReleaseQueue;
    class DescriptorHeap;
}

// 모션 벡터 패스, TAA, 모션 벡터 디버그 보기 (M5-4, 결정 0039, 0040). 패스 선언(그래프)은 Renderer::DeclareDeferredPasses가 한다.
//
// - 자기 루트 시그니처 (shaders/TemporalAA.hlsl 머리 주석): b0 TemporalConstants(업로드 링), b1 루트 상수 8개(이 프레임 리소스의
//   bindless 인덱스와 크기), s0 선형 clamp. 정점 셰이더는 DeferredLighting.VSFullscreen(루트 파라미터를 읽지 않는다)을 같이 쓴다.
// - MotionVectors: 깊이 → R16G16_FLOAT 모션 벡터 (uv 단위, 지금 − 앞). --motion-vectors depth.
// - TemporalAA: 장면 색(SceneColorHDR) + 앞 history + 모션 벡터 + 깊이 → 새 history (HDR 포맷). 톤매핑이 새 history를 읽는다.
// - MotionView: 모션 벡터 → back buffer (--debug-view motion).
//
// history (결정 0040): 렌더러가 가진 영속 텍스처 둘(TemporalHistory)을 번갈아 쓴다. 프레임마다 그래프에 둘 다 import한다
// (앞 history는 읽기, 새 history는 쓰기). 큐 하나에서 프레임 순서대로 실행되므로 fif와 상관없이 텍스처 쌍 하나면 된다.
class TemporalPasses
{
public:
    static constexpr DXGI_FORMAT kVelocityFormat = DXGI_FORMAT_R16G16_FLOAT;
    // 모션 벡터 디버그 보기의 포화 범위 (픽셀, 셰이더 kMotionViewPixels와 같다).
    static constexpr float kMotionViewPixels = 16.0f;

    // 셰이더 TemporalConstants와 같은 배치 (루트 CBV b0).
    struct Constants
    {
        Math::Mat4 inverseViewProjection;   // jitter 포함 지금 (깊이 → 월드)
        Math::Mat4 viewProjection;          // jitter 없는 지금
        Math::Mat4 previousViewProjection;  // jitter 없는 앞 프레임
        float blend = 0.1f;
        uint32_t historyValid = 0;
        uint32_t clamp = 0;                 // TaaClamp
        uint32_t historyFilter = 0;         // TaaHistoryFilter
        uint32_t dilate = 0;
        uint32_t reversedZ = 0;
        float jitterX = 0.0f;               // 이 프레임 jitter (픽셀, 로그와 셰이더 확인용)
        float jitterY = 0.0f;
        uint32_t lumaWeight = 0;            // TaaSettings::lumaWeight (M5-5)
        uint32_t reconstruction = 0;        // TaaSettings::reconstruction (M5-5)
        uint32_t padding0 = 0;
        uint32_t padding1 = 0;
    };
    static_assert(sizeof(Constants) == 240, "HLSL TemporalConstants와 크기가 같아야 한다");

    // 셰이더 TemporalResources와 같은 배치 (루트 상수 8개). 그래프 Compile 뒤 실행 람다에서 채운다.
    struct Resources
    {
        uint32_t depth = UINT32_MAX;
        uint32_t sceneColor = UINT32_MAX;
        uint32_t history = UINT32_MAX;   // 앞 history (TAA가 읽는다)
        uint32_t velocity = UINT32_MAX;
        uint32_t reserved0 = UINT32_MAX;
        uint32_t reserved1 = UINT32_MAX;
        uint32_t width = 0;
        uint32_t height = 0;
    };
    static constexpr uint32_t kResourceConstantCount = sizeof(Resources) / 4;
    static_assert(kResourceConstantCount == 8, "HLSL TemporalResources와 크기가 같아야 한다");

    // hdrFormat: 장면 색과 history 포맷. backBufferRtvFormat: 모션 벡터 디버그 보기 출력 (_SRGB).
    bool Initialize(ID3D12Device* device, DXGI_FORMAT hdrFormat, DXGI_FORMAT backBufferRtvFormat);

    void RecordMotionVectors(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        D3D12_CPU_DESCRIPTOR_HANDLE velocityRtv) const;
    void RecordTemporalAA(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        D3D12_CPU_DESCRIPTOR_HANDLE historyRtv) const;
    void RecordMotionView(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        D3D12_CPU_DESCRIPTOR_HANDLE backBufferRtv) const;

    // 루트 시그니처와 PSO를 지연 삭제 큐로 넘긴다 (HDR 포맷 변경, M5-5, 결정 0041). 그 뒤 이 객체는 쓰지 않는다.
    void ReleaseTo(RHI::DeferredReleaseQueue& releaseQueue);

private:
    bool CreateRootSignature(ID3D12Device* device);
    void Draw(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline, D3D12_GPU_VIRTUAL_ADDRESS constants,
        const Resources& resources, D3D12_CPU_DESCRIPTOR_HANDLE rtv) const;

    RHI::ComPtr<ID3D12RootSignature> m_rootSignature;
    RHI::ComPtr<ID3D12PipelineState> m_motionVectorsPipeline;
    RHI::ComPtr<ID3D12PipelineState> m_temporalPipeline;
    RHI::ComPtr<ID3D12PipelineState> m_motionViewPipeline;
};

// TAA history 텍스처 쌍 (결정 0040). 렌더 쪽 소유 스레드에서만 쓴다.
//
// - committed 텍스처 둘 (렌더 타깃 + SRV), PIXEL_SHADER_RESOURCE로 만든다. 그래프에는 Keep(PIXEL_SHADER_RESOURCE)로 import한다.
//   committed라 placed 렌더 타깃의 첫 사용 초기화(Discard/Clear)가 필요 없다. 내용은 historyValid가 0이면 읽지 않는다.
// - 크기나 포맷이 바뀌면 다시 만든다 (그 프레임은 history 없음). Release는 리소스와 디스크립터를 지연 삭제 큐로 넘긴다.
// - 마지막으로 쓴 프레임 번호를 기억한다. 이번 프레임이 그 바로 다음이고 카메라가 이어질 때만 history가 유효하다
//   (씬을 그리지 않은 프레임, 크기 변경, 씬 재로드, 시점 바꾸기 뒤에는 버린다).
class TemporalHistory
{
public:
    void Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::DeferredReleaseQueue& releaseQueue,
        RHI::DescriptorHeap& bindlessHeap, RHI::DescriptorHeap& rtvHeap);

    // 이번 프레임에 쓸 쌍을 준비한다. 새로 만들었으면 false (앞 history가 없다).
    bool Prepare(uint32_t width, uint32_t height, DXGI_FORMAT format);
    // 앞 프레임 frameIndex − 1에 history를 썼나.
    bool WrittenInFrame(uint64_t frameIndex) const { return m_written && m_lastWrite == frameIndex; }
    // 이번 프레임에 Current()를 썼다. 다음 프레임은 지금 Current()를 Previous()로 읽는다.
    void MarkWritten(uint64_t frameIndex);
    void Release();

    struct Texture
    {
        RHI::GpuResource resource;
        uint32_t srv = UINT32_MAX;
        uint32_t rtvIndex = UINT32_MAX;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    };
    const Texture& Current() const { return m_textures[m_current]; }
    const Texture& Previous() const { return m_textures[m_current ^ 1u]; }
    bool Exists() const { return static_cast<bool>(m_textures[0].resource); }
    // 두 텍스처의 할당 바이트 (D3D12 allocation info, 정렬 포함).
    uint64_t Bytes() const { return m_bytes; }
    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }

private:
    ID3D12Device* m_device = nullptr;
    RHI::GpuAllocator* m_allocator = nullptr;
    RHI::DeferredReleaseQueue* m_releaseQueue = nullptr;
    RHI::DescriptorHeap* m_bindlessHeap = nullptr;
    RHI::DescriptorHeap* m_rtvHeap = nullptr;
    std::array<Texture, 2> m_textures;
    uint32_t m_current = 0;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    DXGI_FORMAT m_format = DXGI_FORMAT_UNKNOWN;
    uint64_t m_bytes = 0;
    bool m_written = false;
    uint64_t m_lastWrite = 0;
};
