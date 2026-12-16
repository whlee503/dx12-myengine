#pragma once

#include "RHI/RHICommon.h"

#include <cstdint>

namespace RHI
{
    // 커맨드 큐 하나와 그 큐 전용 펜스.
    // 펜스 값은 Signal()마다 1씩 오르며, 값 N이 완료되었다는 것은 N 이전에 제출한 모든 작업이 끝났다는 뜻이다.
    class CommandQueue
    {
    public:
        CommandQueue() = default;
        ~CommandQueue();

        CommandQueue(const CommandQueue&) = delete;
        CommandQueue& operator=(const CommandQueue&) = delete;

        bool Initialize(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, const wchar_t* name);

        void Execute(ID3D12CommandList* commandList);

        // 지금까지 제출한 작업 뒤에 펜스 signal을 넣고 그 값을 돌려준다.
        uint64_t Signal();

        // 펜스가 value에 도달할 때까지 CPU 스레드를 재운다.
        void WaitForValue(uint64_t value);

        // Signal() 후 그 값까지 기다린다. 이 큐의 GPU 작업이 모두 끝난다.
        void Flush();

        uint64_t CompletedValue() const;
        // 마지막 Signal() 값. Flush 뒤에는 CompletedValue() 이하다.
        uint64_t LastSignaledValue() const { return m_lastSignaledValue; }
        ID3D12CommandQueue* Native() const { return m_queue.Get(); }

    private:
        ComPtr<ID3D12CommandQueue> m_queue;
        ComPtr<ID3D12Fence> m_fence;
        HANDLE m_fenceEvent = nullptr;
        uint64_t m_lastSignaledValue = 0;
    };
}
