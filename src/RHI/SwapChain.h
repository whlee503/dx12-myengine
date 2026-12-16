#pragma once

#include "RHI/RHICommon.h"

#include <array>
#include <cstdint>

namespace RHI
{
    class Device;
    class CommandQueue;

    // flip model(FLIP_DISCARD) swapchain과 back buffer RTV.
    // 구성의 근거: docs/decisions/0002-m0-swapchain-and-sync.md (포맷, 크기 변경, vsync)
    //              docs/decisions/0004-frames-in-flight-and-frame-pacing.md (버퍼 수, 프레임 지연)
    //
    // DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT로 만든다. 큐에 쌓일 수 있는 present 수는
    // SetMaximumFrameLatency(maxFrameLatency)로 정하고, 앱은 프레임마다 WaitForFrameLatency()로 그 자리를 기다린다.
    // 이 플래그가 있으면 Present()는 막히지 않는다. 대신 WaitForFrameLatency()를 건너뛰면 큐가 제한 없이 쌓인다.
    class SwapChain
    {
    public:
        // 큐에 쌓을 수 있는 present 수의 상한. frames-in-flight의 상한과 같다.
        static constexpr uint32_t kMaxFrameLatency = 3;
        // 큐에 kMaxFrameLatency개가 쌓이고 1개가 화면에 있어도 버퍼가 모자라지 않게 한다.
        // 버퍼 수는 fif와 함께 바꾸지 않는다 (결정 0004).
        static constexpr uint32_t kBufferCount = kMaxFrameLatency + 1;
        // flip model은 _SRGB 포맷으로 swapchain을 만들 수 없으므로 버퍼는 UNORM, RTV는 _SRGB로 연다.
        static constexpr DXGI_FORMAT kBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        static constexpr DXGI_FORMAT kRtvFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;

        SwapChain() = default;
        ~SwapChain();

        SwapChain(const SwapChain&) = delete;
        SwapChain& operator=(const SwapChain&) = delete;

        // maxFrameLatency: 1 ~ kMaxFrameLatency.
        bool Initialize(const Device& device, const CommandQueue& queue, HWND hwnd, uint32_t width, uint32_t height, uint32_t maxFrameLatency);

        // back buffer를 새 크기로 다시 만든다. 호출 전에 GPU가 back buffer를 다 쓴 상태여야 한다.
        void Resize(uint32_t width, uint32_t height);

        // 큐에 present 자리가 날 때까지 기다린다. present 한 번마다 한 번만 부른다.
        // timeoutMs 안에 자리가 나지 않으면 false.
        bool WaitForFrameLatency(uint32_t timeoutMs);

        // vsync를 끄면 tearing이 지원될 때 DXGI_PRESENT_ALLOW_TEARING으로 즉시 표시한다.
        void Present(bool vsync);

        // GetFrameStatistics와 GetLastPresentCount 결과. 얻지 못하면(첫 표시 전, DISJOINT 등) valid가 false다.
        struct Statistics
        {
            bool valid = false;
            // 이 swapchain에서 마지막으로 부른 Present의 번호.
            uint32_t lastPresentCount = 0;
            // 마지막으로 화면에 나간 present의 번호와, 그것이 나간 vblank 번호.
            uint32_t presentCount = 0;
            uint32_t presentRefreshCount = 0;
            // 스케줄러가 QPC를 잰 vblank 번호와 그 QPC 시각.
            uint32_t syncRefreshCount = 0;
            int64_t syncQpc = 0;

            // present했지만 아직 화면에 나가지 않은 수. 큐 깊이가 의도대로인지 확인하는 용도다 (결정 0004).
            int32_t QueuedPresents() const { return static_cast<int32_t>(lastPresentCount - presentCount); }
            // presentCount가 화면에 나간 vblank가 syncQpc의 vblank와 같으면 syncQpc가 그 present의 표시 시각이다 (결정 0010).
            bool HasDisplayTime() const { return valid && presentRefreshCount == syncRefreshCount; }
        };
        Statistics GetStatistics() const;

        // 마지막 Present()의 번호 (GetLastPresentCount). swapchain을 새로 만들면 다시 1부터 센다.
        uint32_t LastPresentId() const { return m_lastPresentId; }

        uint32_t CurrentBackBufferIndex() const { return m_swapChain->GetCurrentBackBufferIndex(); }
        ID3D12Resource* BackBuffer(uint32_t index) const { return m_backBuffers[index].Get(); }
        // _SRGB RTV. 선형 색으로 그리는 패스(메시)가 쓴다.
        D3D12_CPU_DESCRIPTOR_HANDLE Rtv(uint32_t index) const;
        // 같은 버퍼의 UNORM RTV. 감마 공간 색을 그대로 쓰는 패스(ImGui)가 쓴다 (결정 0011).
        D3D12_CPU_DESCRIPTOR_HANDLE RtvUnorm(uint32_t index) const;

        uint32_t Width() const { return m_width; }
        uint32_t Height() const { return m_height; }
        uint32_t MaxFrameLatency() const { return m_maxFrameLatency; }

    private:
        void AcquireBackBuffers();

        const Device* m_device = nullptr;
        ComPtr<IDXGISwapChain3> m_swapChain;
        HANDLE m_frameLatencyWaitable = nullptr;
        // back buffer RTV 전용 힙 (앞 kBufferCount개는 _SRGB, 뒤 kBufferCount개는 UNORM). 범용 디스크립터 할당기는 M2에서 만든다.
        ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
        uint32_t m_rtvDescriptorSize = 0;
        std::array<ComPtr<ID3D12Resource>, kBufferCount> m_backBuffers;
        uint32_t m_width = 0;
        uint32_t m_height = 0;
        uint32_t m_maxFrameLatency = 1;
        UINT m_flags = 0;
        bool m_tearingSupported = false;
        uint32_t m_lastPresentId = 0;
    };
}
