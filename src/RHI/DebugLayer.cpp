#include "RHI/DebugLayer.h"

#include "Core/Log.h"

#include <dxgidebug.h>

#include <string_view>
#include <vector>

namespace
{
    struct State
    {
        RHI::ComPtr<ID3D12InfoQueue1> infoQueue;
        DWORD callbackCookie = 0;
        RHI::ComPtr<IDXGIInfoQueue> dxgiInfoQueue;

        // ReportLiveDeviceObjects / ReportLiveObjects가 도는 동안 true. 그 사이의 메시지는 누수 보고로 센다.
        bool reportingLiveObjects = false;
        RHI::DebugLayer::Summary summary;
    };

    State& GetState()
    {
        static State state;
        return state;
    }

    // 오류는 바로 중단하고, 경고는 센다. 정보성 메시지는 그대로 남긴다.
    void RouteMessage(std::string_view source, bool isError, bool isWarning, int id, std::string_view description)
    {
        State& state = GetState();
        if (isError)
        {
            Log::Fatal("{} ERROR #{}: {}", source, id, description);
        }
        if (isWarning)
        {
            ++state.summary.warnings;
            Log::Warning("{} WARNING #{}: {}", source, id, description);
            return;
        }
        Log::Info("{} #{}: {}", source, id, description);
    }

    void HandleD3D12Message(D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, const char* description)
    {
        State& state = GetState();
        const std::string_view text = description != nullptr ? description : "";

        if (state.reportingLiveObjects)
        {
            // device 자신(LIVE_DEVICE)과 요약 줄은 누수가 아니다. 그 밖의 "Live ..." 줄이 남은 객체다.
            if (id == D3D12_MESSAGE_ID_LIVE_DEVICE || id == D3D12_MESSAGE_ID_LIVE_OBJECT_SUMMARY)
            {
                Log::Info("D3D12 live: {}", text);
            }
            else
            {
                ++state.summary.liveObjects;
                Log::Warning("D3D12 live object: {}", text);
            }
            return;
        }

        const bool isError = severity == D3D12_MESSAGE_SEVERITY_CORRUPTION || severity == D3D12_MESSAGE_SEVERITY_ERROR;
        const bool isWarning = severity == D3D12_MESSAGE_SEVERITY_WARNING;
        RouteMessage("D3D12", isError, isWarning, static_cast<int>(id), text);
    }

    void __stdcall D3D12MessageCallback(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
        LPCSTR description, void*)
    {
        HandleD3D12Message(severity, id, description);
    }

    // 콜백을 등록하기 전(device 생성 중)에 쌓인 메시지를 옮긴다.
    void DrainStoredD3D12Messages(ID3D12InfoQueue* queue)
    {
        const UINT64 count = queue->GetNumStoredMessages();
        for (UINT64 i = 0; i < count; ++i)
        {
            SIZE_T size = 0;
            if (FAILED(queue->GetMessage(i, nullptr, &size)) || size == 0)
            {
                continue;
            }
            std::vector<std::byte> buffer(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
            if (SUCCEEDED(queue->GetMessage(i, message, &size)))
            {
                HandleD3D12Message(message->Severity, message->ID, message->pDescription);
            }
        }
        queue->ClearStoredMessages();
    }

    // DXGI 메시지 큐를 비운다. 돌려주는 값은 옮긴 메시지 수.
    uint32_t DrainDxgiMessages(IDXGIInfoQueue* queue, DXGI_DEBUG_ID producer, bool countAsLiveObjects)
    {
        State& state = GetState();
        const UINT64 count = queue->GetNumStoredMessages(producer);
        for (UINT64 i = 0; i < count; ++i)
        {
            SIZE_T size = 0;
            if (FAILED(queue->GetMessage(producer, i, nullptr, &size)) || size == 0)
            {
                continue;
            }
            std::vector<std::byte> buffer(size);
            auto* message = reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(buffer.data());
            if (FAILED(queue->GetMessage(producer, i, message, &size)))
            {
                continue;
            }
            const std::string_view text(message->pDescription, message->DescriptionByteLength > 0 ? message->DescriptionByteLength - 1 : 0);
            if (countAsLiveObjects)
            {
                ++state.summary.liveObjects;
                Log::Warning("DXGI live object: {}", text);
                continue;
            }
            const bool isError = message->Severity == DXGI_INFO_QUEUE_MESSAGE_SEVERITY_CORRUPTION ||
                                 message->Severity == DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR;
            const bool isWarning = message->Severity == DXGI_INFO_QUEUE_MESSAGE_SEVERITY_WARNING;
            RouteMessage("DXGI", isError, isWarning, message->ID, text);
        }
        queue->ClearStoredMessages(producer);
        return static_cast<uint32_t>(count);
    }
}

bool RHI::DebugLayer::Enable(bool gpuBasedValidation)
{
    ComPtr<ID3D12Debug1> debug;
    const HRESULT hr = ::D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
    if (FAILED(hr))
    {
        Log::Warning("D3D12 debug layer is not available: hr={}", HResultToString(hr));
        return false;
    }
    debug->EnableDebugLayer();
    debug->SetEnableGPUBasedValidation(gpuBasedValidation ? TRUE : FALSE);
    Log::Info("D3D12 debug layer enabled (GPU-based validation {})", gpuBasedValidation ? "on" : "off");
    return true;
}

void RHI::DebugLayer::AttachToDevice(ID3D12Device* device)
{
    State& state = GetState();

    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&state.infoQueue))))
    {
        // SetMuteDebugOutput(TRUE)는 쓰지 않는다. 디버거 출력만이 아니라 이 콜백 호출까지 막는다
        // (2026-11-11 확인). 그래서 디버거 출력 창에는 debug layer 원문과 Log 줄이 함께 보인다.
        DrainStoredD3D12Messages(state.infoQueue.Get());
        const HRESULT hr = state.infoQueue->RegisterMessageCallback(
            &D3D12MessageCallback, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &state.callbackCookie);
        if (FAILED(hr))
        {
            Log::Warning("ID3D12InfoQueue1::RegisterMessageCallback failed: hr={}", HResultToString(hr));
            state.callbackCookie = 0;
        }
    }
    else
    {
        Log::Warning("ID3D12InfoQueue1 is not available; debug layer messages go to the debugger output only");
    }

    // DXGI 디버그(dxgidebug.dll)는 Windows의 "그래픽 도구" 선택 기능이 있어야 열린다.
    if (FAILED(::DXGIGetDebugInterface1(0, IID_PPV_ARGS(&state.dxgiInfoQueue))))
    {
        Log::Warning("IDXGIInfoQueue is not available; DXGI messages and DXGI live objects are not checked");
    }
}

RHI::DebugLayer::ScopedMessageFilter::ScopedMessageFilter(const D3D12_MESSAGE_ID* deny, uint32_t count)
{
    State& state = GetState();
    if (!state.infoQueue || count == 0)
    {
        return;
    }
    // 콜백은 D3D12_MESSAGE_CALLBACK_FLAG_NONE으로 등록했으므로 저장 필터를 따른다.
    D3D12_INFO_QUEUE_FILTER filter{};
    filter.DenyList.NumIDs = count;
    filter.DenyList.pIDList = const_cast<D3D12_MESSAGE_ID*>(deny);
    m_pushed = SUCCEEDED(state.infoQueue->PushStorageFilter(&filter));
    if (!m_pushed)
    {
        Log::Warning("ID3D12InfoQueue::PushStorageFilter failed; the filtered messages will be reported");
    }
}

RHI::DebugLayer::ScopedMessageFilter::~ScopedMessageFilter()
{
    State& state = GetState();
    if (m_pushed && state.infoQueue)
    {
        state.infoQueue->PopStorageFilter();
    }
}

void RHI::DebugLayer::PollDxgiMessages()
{
    State& state = GetState();
    if (state.dxgiInfoQueue)
    {
        DrainDxgiMessages(state.dxgiInfoQueue.Get(), DXGI_DEBUG_DXGI, false);
    }
}

void RHI::DebugLayer::ReleaseDeviceAndReportLiveObjects(ComPtr<ID3D12Device>& device)
{
    State& state = GetState();

    ComPtr<ID3D12DebugDevice> debugDevice;
    if (!device || FAILED(device.As(&debugDevice)) || !state.infoQueue || state.callbackCookie == 0)
    {
        Log::Warning("Live object report skipped (debug device or message callback unavailable)");
        device.Reset();
        state.infoQueue.Reset();
        return;
    }

    // 여기서 device를 놓아도 debugDevice와 infoQueue가 참조를 들고 있어 device는 아직 살아 있다.
    // 보고에 남는 것은 device 자신뿐이어야 한다.
    device.Reset();
    state.reportingLiveObjects = true;
    debugDevice->ReportLiveDeviceObjects(D3D12_RLDO_DETAIL | D3D12_RLDO_IGNORE_INTERNAL);
    state.reportingLiveObjects = false;
    state.summary.liveObjectsChecked = true;

    state.infoQueue->UnregisterMessageCallback(state.callbackCookie);
    state.callbackCookie = 0;
    state.infoQueue.Reset();
    debugDevice.Reset();
}

void RHI::DebugLayer::ReportDxgiLiveObjects()
{
    State& state = GetState();
    if (!state.dxgiInfoQueue)
    {
        return;
    }

    // DXGI 큐에는 D3D12 메시지도 함께 쌓인다(DXGI_DEBUG_ALL로 읽으면 콜백과 중복된다).
    // D3D12 객체는 ReleaseDeviceAndReportLiveObjects가 이미 셌으므로 여기서는 DXGI 생산자만 본다.
    // 보고 전에 쌓여 있던 일반 메시지를 먼저 비워 누수 보고와 섞이지 않게 한다.
    DrainDxgiMessages(state.dxgiInfoQueue.Get(), DXGI_DEBUG_DXGI, false);

    ComPtr<IDXGIDebug1> dxgiDebug;
    if (SUCCEEDED(::DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgiDebug))))
    {
        dxgiDebug->ReportLiveObjects(DXGI_DEBUG_DXGI,
            static_cast<DXGI_DEBUG_RLO_FLAGS>(DXGI_DEBUG_RLO_DETAIL | DXGI_DEBUG_RLO_IGNORE_INTERNAL));
        DrainDxgiMessages(state.dxgiInfoQueue.Get(), DXGI_DEBUG_DXGI, true);
    }
    state.dxgiInfoQueue.Reset();
}

RHI::DebugLayer::Summary RHI::DebugLayer::GetSummary()
{
    return GetState().summary;
}
