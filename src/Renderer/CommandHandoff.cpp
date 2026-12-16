#include "Renderer/CommandHandoff.h"

#include "Core/Clock.h"

#include <cassert>

BatchHandoff::BatchHandoff()
{
    m_batchEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_doneEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

BatchHandoff::~BatchHandoff()
{
    Stop();
    if (m_batchEvent != nullptr)
    {
        ::CloseHandle(m_batchEvent);
    }
    if (m_doneEvent != nullptr)
    {
        ::CloseHandle(m_doneEvent);
    }
}

void BatchHandoff::Start(Callbacks callbacks)
{
    assert(!m_thread.joinable());
    m_callbacks = std::move(callbacks);
    m_quit.store(false, std::memory_order_relaxed);
    m_thread = std::thread([this] { ThreadMain(); });
}

void BatchHandoff::Stop()
{
    if (!m_thread.joinable())
    {
        return;
    }
    m_quit.store(true, std::memory_order_release);
    ::SetEvent(m_batchEvent);
    m_thread.join();
}

uint64_t BatchHandoff::Submit()
{
    // 게임 스레드만 늘리므로 relaxed로 읽어도 된다. 늘린 값은 release로 써서 렌더 쪽이 큐 내용을 보게 한다.
    const uint64_t batch = m_submitted.load(std::memory_order_relaxed);
    m_submitted.store(batch + 1, std::memory_order_release);
    ::SetEvent(m_batchEvent);
    return batch;
}

int64_t BatchHandoff::WaitUntilCompleted(uint64_t count)
{
    assert(count <= Submitted());
    return WaitUntil(m_completed, count);
}

int64_t BatchHandoff::WaitUntilBegun(uint64_t count)
{
    // 묶음 count-1을 받을 준비이므로 그 앞 묶음(count-1개)까지는 넘겨 있어야 한다.
    assert(count <= Submitted() + 1);
    return WaitUntil(m_begun, count);
}

int64_t BatchHandoff::WaitUntil(const std::atomic<uint64_t>& counter, uint64_t count)
{
    if (counter.load(std::memory_order_acquire) >= count)
    {
        return 0;
    }
    const int64_t start = Clock::Now();
    while (counter.load(std::memory_order_acquire) < count)
    {
        const DWORD result = ::MsgWaitForMultipleObjectsEx(1, &m_doneEvent, INFINITE, QS_SENDMESSAGE, 0);
        if (result == WAIT_OBJECT_0 + 1)
        {
            // 다른 스레드(DXGI, 다른 프로세스)가 이 창에 보낸 메시지만 처리한다. PM_NOREMOVE라 posted 메시지는 큐에 남는다.
            MSG message{};
            ::PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            ++m_sentMessageWakeups;
        }
    }
    const int64_t ticks = Clock::Now() - start;
    ++m_gameWaits;
    m_gameWaitTicks += ticks;
    return ticks;
}

BatchHandoff::Stats BatchHandoff::GetStats() const
{
    Stats stats;
    stats.submitted = Submitted();
    stats.completed = Completed();
    stats.gameWaits = m_gameWaits;
    stats.gameWaitTicks = m_gameWaitTicks;
    stats.sentMessageWakeups = m_sentMessageWakeups;
    stats.renderIdleTicks = m_renderIdleTicks;
    return stats;
}

void BatchHandoff::ThreadMain()
{
    if (m_callbacks.threadStart)
    {
        m_callbacks.threadStart();
    }
    uint64_t executed = 0;
    for (;;)
    {
        if (m_callbacks.beforeWait)
        {
            m_callbacks.beforeWait();
        }
        // 묶음 executed를 받을 준비가 끝났다 (앞섬 대기 begun이 기다리는 값). 앞 묶음이 끝났을 때와 같은 이벤트로 깨운다.
        m_begun.store(executed + 1, std::memory_order_release);
        ::SetEvent(m_doneEvent);
        const int64_t waitStart = Clock::Now();
        // 넘어온 묶음이 남아 있으면 끝내라는 신호가 있어도 먼저 실행한다.
        while (m_submitted.load(std::memory_order_acquire) == executed && !m_quit.load(std::memory_order_acquire))
        {
            ::WaitForSingleObject(m_batchEvent, INFINITE);
        }
        if (m_submitted.load(std::memory_order_acquire) == executed)
        {
            break; // 끝내라는 신호이고 남은 묶음이 없다
        }
        const int64_t idleTicks = Clock::Now() - waitStart;
        m_renderIdleTicks += idleTicks;
        m_callbacks.execute(executed, idleTicks);
        ++executed;
        m_completed.store(executed, std::memory_order_release);
        ::SetEvent(m_doneEvent);
    }
    if (m_callbacks.threadEnd)
    {
        m_callbacks.threadEnd();
    }
}
