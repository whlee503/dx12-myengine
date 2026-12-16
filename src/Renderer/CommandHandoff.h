#pragma once

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

// 게임 스레드 → 렌더 스레드 명령 묶음 넘기기 (M3-2, 결정 0023). 큐 자체는 모르고 묶음 번호만 다룬다.
//
// - 게임 쪽은 묶음 하나(명령 큐 하나)를 다 채우면 Submit으로 넘긴다. 묶음 번호는 0부터 넘긴 순서다.
//   묶음 b가 쓰는 큐는 호출한 쪽이 정한다 (RenderThread는 b % 큐 수).
// - 렌더 스레드는 넘어온 묶음을 번호 순서대로 하나씩 실행한다 (Callbacks::execute). 실행을 마치면 완료 수를 늘린다.
// - 게임 쪽은 WaitUntilCompleted(n)로 묶음 n개가 끝날 때까지 기다린다. FlushRenderingCommands와 앞섬 제한(finished)이 쓴다.
// - 렌더 스레드는 묶음을 기다리기 전에 beforeWait(Renderer::BeginFrame: 슬롯과 present 자리 대기)를 하고, 끝나면 시작 수를 늘린다.
//   게임 쪽은 WaitUntilBegun(n)으로 렌더 스레드가 묶음 n-1을 받을 준비(BeginFrame)까지 마칠 때까지 기다린다. 앞섬 제한(begun,
//   M3-3 결정 0024)이 쓴다. 시작 수 n은 끝낸 수 n-1 이상을 뜻한다.
//
// 동기화
// - 넘긴 수(m_submitted), 시작 수(m_begun), 끝낸 수(m_completed)는 atomic이다. 게임 쪽이 큐에 쓴 것은 m_submitted의 release/acquire로,
//   렌더 쪽이 실행하며 쓴 것(씬 로드 결과 등)은 m_completed의 release/acquire로 상대 스레드에 보인다.
// - 깨우기는 자동 리셋 이벤트 둘이다. 기다리는 쪽은 언제나 수를 먼저 확인하고 기다리므로 신호를 놓치지 않는다.
//
// 교착 방지
// - DXGI(ResizeBuffers, Present)나 다른 프로세스의 SetWindowPos는 창 스레드(게임 스레드)에 메시지를 보내고(SendMessage)
//   처리될 때까지 기다릴 수 있다. 그때 게임 스레드가 렌더 스레드를 기다리고 있으면 서로 기다린다.
// - 그래서 게임 쪽 대기는 MsgWaitForMultipleObjectsEx(QS_SENDMESSAGE)로 하고, 보낸 메시지가 오면 PeekMessage(PM_QS_SENDMESSAGE)로
//   그것만 처리한다. 입력 같은 posted 메시지는 꺼내지 않는다 (다음 PumpMessages가 처리한다. 입력 샘플링 자리는 그대로다).
class BatchHandoff
{
public:
    struct Callbacks
    {
        // 렌더 스레드가 시작하자마자 한 번 (소유 넘겨받기, 스레드 이름).
        std::function<void()> threadStart;
        // 묶음을 기다리기 전에 매번 (Renderer::BeginFrame: 다음 프레임의 슬롯과 present 자리를 먼저 기다린다).
        std::function<void()> beforeWait;
        // 묶음 실행. idleTicks는 이 묶음을 기다린 시간 (QPC tick, beforeWait 뒤부터).
        std::function<void(uint64_t batch, int64_t idleTicks)> execute;
        // 렌더 스레드가 끝나기 직전에 한 번.
        std::function<void()> threadEnd;
    };

    struct Stats
    {
        uint64_t submitted = 0;
        uint64_t completed = 0;
        // 게임 쪽 대기 (앞섬 제한, flush). 실제로 기다린 호출 수와 시간, 기다리는 동안 처리한 보낸 메시지로 깬 횟수.
        uint64_t gameWaits = 0;
        int64_t gameWaitTicks = 0;
        uint64_t sentMessageWakeups = 0;
        // 렌더 쪽이 묶음을 기다린 시간 (렌더 스레드만 쓰고, Stop 뒤에 읽는다).
        int64_t renderIdleTicks = 0;
    };

    BatchHandoff();
    ~BatchHandoff();

    BatchHandoff(const BatchHandoff&) = delete;
    BatchHandoff& operator=(const BatchHandoff&) = delete;

    // 렌더 스레드를 띄운다.
    void Start(Callbacks callbacks);
    // 넘긴 묶음을 모두 실행하게 한 뒤 렌더 스레드를 끝낸다 (join). Start하지 않았으면 아무것도 하지 않는다.
    void Stop();
    bool Running() const { return m_thread.joinable(); }

    // 게임 쪽. 채운 묶음을 넘기고 그 번호를 돌려준다.
    uint64_t Submit();
    // 게임 쪽. 끝난 묶음이 count개가 될 때까지 기다린다. 기다리는 동안 보낸 메시지를 처리한다. 기다린 시간(QPC tick).
    int64_t WaitUntilCompleted(uint64_t count);
    // 게임 쪽. 렌더 스레드가 묶음 count-1을 기다리기 전의 beforeWait까지 마칠 때까지 기다린다 (그 앞 묶음은 모두 끝났다).
    // 기다리는 동안 보낸 메시지를 처리한다. 기다린 시간(QPC tick).
    int64_t WaitUntilBegun(uint64_t count);

    uint64_t Submitted() const { return m_submitted.load(std::memory_order_relaxed); }
    uint64_t Completed() const { return m_completed.load(std::memory_order_acquire); }
    uint64_t Begun() const { return m_begun.load(std::memory_order_acquire); }

    // Stop 뒤에 읽으면 렌더 쪽 값까지 맞다.
    Stats GetStats() const;

private:
    void ThreadMain();
    int64_t WaitUntil(const std::atomic<uint64_t>& counter, uint64_t count);

    Callbacks m_callbacks;
    std::thread m_thread;
    HANDLE m_batchEvent = nullptr;
    HANDLE m_doneEvent = nullptr;
    std::atomic<uint64_t> m_submitted{ 0 };
    std::atomic<uint64_t> m_completed{ 0 };
    std::atomic<uint64_t> m_begun{ 0 };
    std::atomic<bool> m_quit{ false };
    // 게임 쪽 통계 (게임 스레드만 쓴다).
    uint64_t m_gameWaits = 0;
    int64_t m_gameWaitTicks = 0;
    uint64_t m_sentMessageWakeups = 0;
    // 렌더 쪽 통계 (렌더 스레드만 쓴다).
    int64_t m_renderIdleTicks = 0;
};
