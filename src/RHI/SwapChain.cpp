#include "RHI/SwapChain.h"

#include "Core/Log.h"
#include "RHI/CommandQueue.h"
#include "RHI/Device.h"

#include <string>

RHI::SwapChain::~SwapChain()
{
    if (m_frameLatencyWaitable != nullptr)
    {
        ::CloseHandle(m_frameLatencyWaitable);
    }
}

bool RHI::SwapChain::Initialize(const Device& device, const CommandQueue& queue, HWND hwnd, uint32_t width, uint32_t height, uint32_t maxFrameLatency)
{
    m_device = &device;
    m_tearingSupported = device.IsTearingSupported();
    m_maxFrameLatency = maxFrameLatency;
    // 두 플래그 모두 생성할 때부터 있어야 하고, ResizeBuffers에도 같은 플래그를 넘겨야 한다.
    m_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (m_tearingSupported)
    {
        m_flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = kBufferFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kBufferCount;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    desc.Flags = m_flags;

    ComPtr<IDXGISwapChain1> swapChain1;
    HRESULT hr = device.Factory()->CreateSwapChainForHwnd(queue.Native(), hwnd, &desc, nullptr, nullptr, &swapChain1);
    if (FAILED(hr))
    {
        Log::Error("CreateSwapChainForHwnd failed: hr={}", HResultToString(hr));
        return false;
    }
    // 전체 화면 전환(Alt+Enter)은 범위 밖이다.
    RHI_CHECK(device.Factory()->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER));
    RHI_CHECK(swapChain1.As(&m_swapChain));

    // waitable 플래그가 없으면 SetMaximumFrameLatency가 실패한다 (D3D12에는 IDXGIDevice1 경로가 없다).
    RHI_CHECK(m_swapChain->SetMaximumFrameLatency(maxFrameLatency));
    m_frameLatencyWaitable = m_swapChain->GetFrameLatencyWaitableObject();
    if (m_frameLatencyWaitable == nullptr)
    {
        Log::Error("GetFrameLatencyWaitableObject returned null");
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heapDesc.NumDescriptors = kBufferCount * 2;
    heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = device.Native()->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_rtvHeap));
    if (FAILED(hr))
    {
        Log::Error("CreateDescriptorHeap(RTV) failed: hr={}", HResultToString(hr));
        return false;
    }
    m_rtvHeap->SetName(L"SwapChainRtvHeap");
    m_rtvDescriptorSize = device.Native()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    m_width = width;
    m_height = height;
    AcquireBackBuffers();
    Log::Info("Swapchain created: {}x{}, {} buffers, FLIP_DISCARD, max frame latency {} (waitable), tearing flag {}",
        width, height, kBufferCount, maxFrameLatency, m_tearingSupported ? "on" : "off");
    return true;
}

void RHI::SwapChain::Resize(uint32_t width, uint32_t height)
{
    if (width == m_width && height == m_height)
    {
        return;
    }

    // ResizeBuffers는 back buffer를 가리키는 참조가 하나라도 남아 있으면 실패한다.
    for (ComPtr<ID3D12Resource>& buffer : m_backBuffers)
    {
        buffer.Reset();
    }

    const HRESULT hr = m_swapChain->ResizeBuffers(kBufferCount, width, height, kBufferFormat, m_flags);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
    {
        m_device->FatalDeviceRemoved(hr, "IDXGISwapChain::ResizeBuffers");
    }
    RHI_CHECK(hr);

    m_width = width;
    m_height = height;
    AcquireBackBuffers();
}

bool RHI::SwapChain::WaitForFrameLatency(uint32_t timeoutMs)
{
    const DWORD result = ::WaitForSingleObjectEx(m_frameLatencyWaitable, timeoutMs, TRUE);
    return result == WAIT_OBJECT_0;
}

void RHI::SwapChain::Present(bool vsync)
{
    const UINT syncInterval = vsync ? 1 : 0;
    const UINT flags = (!vsync && m_tearingSupported) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    const HRESULT hr = m_swapChain->Present(syncInterval, flags);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
    {
        m_device->FatalDeviceRemoved(hr, "IDXGISwapChain::Present");
    }
    RHI_CHECK(hr);
    // 표시 시각(GetFrameStatistics)과 맞춰 볼 present 번호. 실패하면 0으로 둔다 (맞춰 보지 않는다).
    UINT presentId = 0;
    m_lastPresentId = SUCCEEDED(m_swapChain->GetLastPresentCount(&presentId)) ? presentId : 0;
}

RHI::SwapChain::Statistics RHI::SwapChain::GetStatistics() const
{
    Statistics result;
    DXGI_FRAME_STATISTICS stats{};
    UINT lastPresentCount = 0;
    if (FAILED(m_swapChain->GetFrameStatistics(&stats)) || FAILED(m_swapChain->GetLastPresentCount(&lastPresentCount)))
    {
        return result;
    }
    result.valid = true;
    result.lastPresentCount = lastPresentCount;
    result.presentCount = stats.PresentCount;
    result.presentRefreshCount = stats.PresentRefreshCount;
    result.syncRefreshCount = stats.SyncRefreshCount;
    result.syncQpc = stats.SyncQPCTime.QuadPart;
    return result;
}

D3D12_CPU_DESCRIPTOR_HANDLE RHI::SwapChain::Rtv(uint32_t index) const
{
    return CD3DX12_CPU_DESCRIPTOR_HANDLE(m_rtvHeap->GetCPUDescriptorHandleForHeapStart(), static_cast<INT>(index), m_rtvDescriptorSize);
}

D3D12_CPU_DESCRIPTOR_HANDLE RHI::SwapChain::RtvUnorm(uint32_t index) const
{
    return CD3DX12_CPU_DESCRIPTOR_HANDLE(m_rtvHeap->GetCPUDescriptorHandleForHeapStart(), static_cast<INT>(kBufferCount + index), m_rtvDescriptorSize);
}

void RHI::SwapChain::AcquireBackBuffers()
{
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format = kRtvFormat;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    D3D12_RENDER_TARGET_VIEW_DESC unormDesc = rtvDesc;
    unormDesc.Format = kBufferFormat;

    for (uint32_t i = 0; i < kBufferCount; ++i)
    {
        RHI_CHECK(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])));
        m_backBuffers[i]->SetName((L"BackBuffer[" + std::to_wstring(i) + L"]").c_str());
        m_device->Native()->CreateRenderTargetView(m_backBuffers[i].Get(), &rtvDesc, Rtv(i));
        m_device->Native()->CreateRenderTargetView(m_backBuffers[i].Get(), &unormDesc, RtvUnorm(i));
    }
}
