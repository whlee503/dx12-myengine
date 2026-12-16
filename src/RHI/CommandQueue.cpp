#include "RHI/CommandQueue.h"

#include "Core/Log.h"

RHI::CommandQueue::~CommandQueue()
{
    if (m_fenceEvent != nullptr)
    {
        ::CloseHandle(m_fenceEvent);
    }
}

bool RHI::CommandQueue::Initialize(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, const wchar_t* name)
{
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = type;
    desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    HRESULT hr = device->CreateCommandQueue(&desc, IID_PPV_ARGS(&m_queue));
    if (FAILED(hr))
    {
        Log::Error("CreateCommandQueue failed: hr={}", HResultToString(hr));
        return false;
    }
    m_queue->SetName(name);

    hr = device->CreateFence(m_lastSignaledValue, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence));
    if (FAILED(hr))
    {
        Log::Error("CreateFence failed: hr={}", HResultToString(hr));
        return false;
    }
    m_fence->SetName(L"QueueFence");

    m_fenceEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (m_fenceEvent == nullptr)
    {
        Log::Error("CreateEventW failed (error {})", ::GetLastError());
        return false;
    }
    return true;
}

void RHI::CommandQueue::Execute(ID3D12CommandList* commandList)
{
    ID3D12CommandList* lists[] = { commandList };
    m_queue->ExecuteCommandLists(1, lists);
}

uint64_t RHI::CommandQueue::Signal()
{
    ++m_lastSignaledValue;
    RHI_CHECK(m_queue->Signal(m_fence.Get(), m_lastSignaledValue));
    return m_lastSignaledValue;
}

void RHI::CommandQueue::WaitForValue(uint64_t value)
{
    // device가 제거되면 GetCompletedValue()가 UINT64_MAX를 돌려주므로 여기서 멈춰 있지 않는다.
    if (m_fence->GetCompletedValue() >= value)
    {
        return;
    }
    RHI_CHECK(m_fence->SetEventOnCompletion(value, m_fenceEvent));
    ::WaitForSingleObject(m_fenceEvent, INFINITE);
}

void RHI::CommandQueue::Flush()
{
    WaitForValue(Signal());
}

uint64_t RHI::CommandQueue::CompletedValue() const
{
    return m_fence->GetCompletedValue();
}
