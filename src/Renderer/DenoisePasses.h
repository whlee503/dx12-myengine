#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"

#include <array>
#include <cstdint>

namespace RHI
{
    class DeferredReleaseQueue;
    class DescriptorHeap;
}

// RT 반사 디노이즈 (M6-5, 결정 0047). 패스 선언(그래프)은 Renderer::DeclareDeferredPasses가 한다.
//
// - 자기 루트 시그니처 (shaders/ReflectionDenoise.hlsl 머리 주석): b0 DenoiseConstants(업로드 링), b1 루트 상수 12개.
// - ReflectionTemporal (compute): 반사 텍스처 + 앞 history → 새 history (색 RGBA16F + aux R32_UINT).
// - ReflectionSpatial (compute): à-trous 3x3 한 번 (간격 step). Full이면 간격 1, 2, 4...로 spatialPasses번.
// - 모두 반사 텍스처 해상도(화면 >> resolutionShift)에서 돈다.
class DenoisePasses
{
public:
    static constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT; // rgb 누적한 빛, a history 길이
    static constexpr DXGI_FORMAT kAuxFormat = DXGI_FORMAT_R32_UINT;             // 기하 노멀 oct 8+8 + 카메라 거리 f16
    static constexpr uint32_t kGroupSize = 8;
    static constexpr uint32_t kFlagHitReprojection = 1u << 0;
    static constexpr uint32_t kFlagClamp = 1u << 1;

    // 셰이더 DenoiseConstants와 같은 배치 (루트 CBV b0).
    struct Constants
    {
        Math::Mat4 inverseViewProjection;
        Math::Mat4 previousViewProjection;
        Math::Mat4 previousInverseViewProjection;
        Math::Vec3 cameraPosition;
        uint32_t historyValid = 0;
        Math::Vec3 previousCameraPosition;
        uint32_t flags = 0;
        uint32_t normalEncoding = 0;
        uint32_t reversedZ = 0;
        uint32_t resolutionShift = 0;
        uint32_t maxHistoryFrames = 8;
        float maxRoughness = 0.5f;
        uint32_t overrideMode = 0;
        float overrideRoughness = 0.0f;
        float pixelAngle = 0.0f;
        float planeThreshold = 0.0f;
        float normalThreshold = 0.0f;
        float clampGamma = 0.0f;
        float spatialPlaneSigma = 0.0f;
        float spatialNormalPower = 0.0f;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t padding0 = 0;
    };
    static_assert(sizeof(Constants) == 288, "HLSL DenoiseConstants와 크기가 같아야 한다");

    // 셰이더 DenoiseResources와 같은 배치 (루트 상수 12개). 그래프 Compile 뒤 실행 람다에서 채운다.
    struct Resources
    {
        uint32_t depth = UINT32_MAX;
        uint32_t gbuffer1 = UINT32_MAX;
        uint32_t gbuffer2 = UINT32_MAX;
        uint32_t input = UINT32_MAX;
        uint32_t historyColor = UINT32_MAX;
        uint32_t historyAux = UINT32_MAX;
        uint32_t outputColor = UINT32_MAX;
        uint32_t outputAux = UINT32_MAX;
        uint32_t step = 1;
        uint32_t padding0 = 0;
        uint32_t padding1 = 0;
        uint32_t padding2 = 0;
    };
    static constexpr uint32_t kResourceConstantCount = sizeof(Resources) / 4;
    static_assert(kResourceConstantCount == 12, "HLSL DenoiseResources와 크기가 같아야 한다");

    bool Initialize(ID3D12Device* device);

    // textureWidth/Height = 반사 텍스처 크기 (화면 >> shift).
    void RecordTemporal(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        uint32_t textureWidth, uint32_t textureHeight) const;
    void RecordSpatial(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
        uint32_t textureWidth, uint32_t textureHeight) const;

    void ReleaseTo(RHI::DeferredReleaseQueue& releaseQueue);

private:
    bool CreateRootSignature(ID3D12Device* device);
    void Dispatch(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline, D3D12_GPU_VIRTUAL_ADDRESS constants,
        const Resources& resources, uint32_t width, uint32_t height) const;

    RHI::ComPtr<ID3D12RootSignature> m_rootSignature;
    RHI::ComPtr<ID3D12PipelineState> m_temporalPipeline;
    RHI::ComPtr<ID3D12PipelineState> m_spatialPipeline;
};

// 반사 디노이즈 history (결정 0047). 렌더 쪽 소유 스레드에서만 쓴다. TAA의 TemporalHistory(0040)와 같은 규칙에 aux와 수명 방식을 더했다.
//
// - 슬롯 하나 = 색(RGBA16F) + aux(R32_UINT), committed, UAV 허용. 그래프에는 Keep(모든 셰이더 읽기)로 import한다.
// - Pair: 슬롯 둘을 번갈아 쓴다 (temporal이 앞 슬롯을 읽고 지금 슬롯에 쓴다).
//   Copy: 슬롯 하나. temporal은 transient에 쓰고 복사 패스가 그 결과를 슬롯으로 옮긴다.
// - 크기나 방식이 바뀌면 다시 만든다 (그 프레임은 history 없음). Release는 리소스와 디스크립터를 지연 삭제 큐로 넘긴다.
// - 마지막으로 쓴 프레임 번호를 기억한다. 이번 프레임이 그 바로 다음이고 카메라가 이어지고 설정이 그대로일 때만 history가 유효하다.
class DenoiseHistory
{
public:
    struct Slot
    {
        RHI::GpuResource color;
        RHI::GpuResource aux;
        uint32_t colorSrv = UINT32_MAX;
        uint32_t colorUav = UINT32_MAX;
        uint32_t auxSrv = UINT32_MAX;
        uint32_t auxUav = UINT32_MAX;
    };

    void Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::DeferredReleaseQueue& releaseQueue,
        RHI::DescriptorHeap& bindlessHeap);

    // 이번 프레임에 쓸 슬롯을 준비한다. 새로 만들었으면 false (앞 history가 없다). slotCount: Pair 2, Copy 1.
    bool Prepare(uint32_t width, uint32_t height, uint32_t slotCount);
    bool WrittenInFrame(uint64_t frameIndex) const { return m_written && m_lastWrite == frameIndex; }
    // 이번 프레임에 Current()를 썼다. Pair면 다음 프레임은 지금 Current()를 Previous()로 읽는다.
    void MarkWritten(uint64_t frameIndex);
    void Release();

    const Slot& Current() const { return m_slots[m_current]; }
    const Slot& Previous() const { return m_slots[m_slotCount > 1 ? m_current ^ 1u : m_current]; }
    bool Exists() const { return static_cast<bool>(m_slots[0].color); }
    uint32_t SlotCount() const { return m_slotCount; }
    // 모든 슬롯의 할당 바이트 (D3D12 allocation info, 정렬 포함).
    uint64_t Bytes() const { return m_bytes; }
    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }

private:
    ID3D12Device* m_device = nullptr;
    RHI::GpuAllocator* m_allocator = nullptr;
    RHI::DeferredReleaseQueue* m_releaseQueue = nullptr;
    RHI::DescriptorHeap* m_bindlessHeap = nullptr;
    std::array<Slot, 2> m_slots;
    uint32_t m_slotCount = 0;
    uint32_t m_current = 0;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    uint64_t m_bytes = 0;
    bool m_written = false;
    uint64_t m_lastWrite = 0;
};
