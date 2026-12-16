#pragma once

#include "RHI/RHICommon.h"

namespace RHI
{
    struct DeviceDesc
    {
        bool enableDebugLayer = false;
        // debug layer가 켜져 있을 때만 적용된다.
        bool enableGpuBasedValidation = false;
    };

    // DXGI factory, 어댑터, D3D12 device를 소유한다.
    // 소멸할 때 debug layer가 켜져 있으면 남은 객체를 보고하므로, 이 device로 만든 다른 RHI 객체를
    // 모두 해제한 뒤에 소멸해야 한다.
    class Device
    {
    public:
        Device() = default;
        ~Device();

        Device(const Device&) = delete;
        Device& operator=(const Device&) = delete;

        bool Initialize(const DeviceDesc& desc);

        ID3D12Device* Native() const { return m_device.Get(); }
        IDXGIFactory6* Factory() const { return m_factory.Get(); }
        IDXGIAdapter4* Adapter() const { return m_adapter.Get(); }

        bool IsDebugLayerEnabled() const { return m_debugLayerEnabled; }
        // bindless(결정 0018)에 필요한 SM 6.6 ResourceDescriptorHeap과 Resource Binding Tier 3이 있는지. 없으면 오류 로그를 남긴다.
        bool CheckBindlessSupport() const;
        // DXR tier (D3D12_OPTIONS5, M6-1). 초기화 때 조회해 로그로 남긴다.
        D3D12_RAYTRACING_TIER RaytracingTier() const { return m_raytracingTier; }
        // inline RayQuery(DXR 1.1)를 쓸 수 있는지. 렌더러의 레이트레이싱은 inline 방식만 쓴다 (PLAN M6).
        bool IsRayQuerySupported() const { return m_raytracingTier >= D3D12_RAYTRACING_TIER_1_1; }
        // 창 모드에서 vsync를 끈 present(DXGI_PRESENT_ALLOW_TEARING)가 가능한지.
        bool IsTearingSupported() const { return m_tearingSupported; }

        // device 제거(DXGI_ERROR_DEVICE_REMOVED 등)를 만난 호출에서 원인을 남기고 중단한다.
        [[noreturn]] void FatalDeviceRemoved(HRESULT hr, const char* where) const;

    private:
        bool CreateFactory();
        bool SelectAdapter();
        void LogCapabilities();
        void CheckTearingSupport();

        ComPtr<IDXGIFactory6> m_factory;
        ComPtr<IDXGIAdapter4> m_adapter;
        ComPtr<ID3D12Device> m_device;
        bool m_debugLayerEnabled = false;
        bool m_tearingSupported = false;
        D3D12_RAYTRACING_TIER m_raytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    };
}
