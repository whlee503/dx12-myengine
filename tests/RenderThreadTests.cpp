// 게임 → 렌더 스레드 묶음 넘기기 (src/Renderer/CommandHandoff.h, 결정 0023). 렌더러 없이 명령 큐와 스레드 두 개로 돈다.
// RenderThread와 같은 방식(큐 lead + 1개를 돌려 쓰고, 넘긴 뒤 앞섬 제한까지 기다림)으로 오래 돌려 순서, 앞섬, 큐를 두 스레드가
// 함께 쓰지 않는지, flush 결과가 보이는지, 기다리는 동안 보낸 메시지를 처리하는지(교착 방지) 본다.
#include "Renderer/CommandHandoff.h"
#include "Renderer/RenderCommandQueue.h"

#include <doctest/doctest.h>

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <random>
#include <thread>
#include <vector>

namespace
{
    struct RenderSide
    {
        // 실행한 명령의 순번 (넣은 순서와 같아야 한다).
        std::vector<uint64_t> sequence;
        uint64_t arraySumErrors = 0;
        std::thread::id thread;
        uint64_t foreignThreadCommands = 0;
    };

    using Queue = CommandQueue<RenderSide>;

    struct HandoffHarness
    {
        static constexpr uint32_t kMaxQueues = 3;

        uint32_t lead = 1;
        uint32_t queueCount = 2;
        std::array<Queue, kMaxQueues> queues;
        // 큐마다 지금 쓰는 쪽 (0 없음, 1 게임 쪽이 채우는 중, 2 렌더 쪽이 실행하는 중). 겹치면 overlaps를 센다.
        std::array<std::atomic<int>, kMaxQueues> owner{};
        std::atomic<uint64_t> overlaps{ 0 };
        std::atomic<uint64_t> beforeWaitCalls{ 0 };
        RenderSide render;
        BatchHandoff handoff;

        explicit HandoffHarness(uint32_t gameLead) : lead(gameLead), queueCount(gameLead + 1)
        {
            BatchHandoff::Callbacks callbacks;
            callbacks.threadStart = [this] { render.thread = std::this_thread::get_id(); };
            callbacks.beforeWait = [this] { beforeWaitCalls.fetch_add(1, std::memory_order_relaxed); };
            callbacks.execute = [this](uint64_t batch, int64_t)
            {
                const uint32_t q = static_cast<uint32_t>(batch % queueCount);
                int expected = 0;
                if (!owner[q].compare_exchange_strong(expected, 2))
                {
                    overlaps.fetch_add(1);
                }
                queues[q].Execute(render);
                owner[q].store(0);
            };
            handoff.Start(std::move(callbacks));
        }

        Queue& BeginFill(uint64_t batch)
        {
            const uint32_t q = static_cast<uint32_t>(batch % queueCount);
            int expected = 0;
            if (!owner[q].compare_exchange_strong(expected, 1))
            {
                overlaps.fetch_add(1);
            }
            return queues[q];
        }

        void EndFill(uint64_t batch)
        {
            owner[batch % queueCount].store(0);
        }
    };

    // 명령 하나: 순번과 아레나 배열을 들고 가서, 실행할 때 배열 합과 스레드를 확인한다.
    void EnqueueCommand(Queue& queue, uint64_t sequence, uint32_t arrayLength)
    {
        std::vector<uint64_t> values(arrayLength);
        uint64_t sum = 0;
        for (uint32_t i = 0; i < arrayLength; ++i)
        {
            values[i] = sequence * 31 + i;
            sum += values[i];
        }
        const std::span<const uint64_t> copy = queue.CopyArray(std::span<const uint64_t>(values));
        queue.Enqueue([sequence, copy, sum](RenderSide& side)
        {
            uint64_t actual = 0;
            for (const uint64_t v : copy)
            {
                actual += v;
            }
            if (actual != sum)
            {
                ++side.arraySumErrors;
            }
            if (std::this_thread::get_id() != side.thread)
            {
                ++side.foreignThreadCommands;
            }
            side.sequence.push_back(sequence);
        });
    }

    // begun: 앞섬 대기가 렌더 스레드의 다음 beforeWait(BeginFrame)까지 기다린다 (GameLeadWait::Begun, 결정 0024).
    void RunFrames(uint32_t lead, uint32_t frames, bool begun)
    {
        HandoffHarness h(lead);
        std::mt19937 random(1234 + lead);
        uint64_t sequence = 0;
        uint64_t leadViolations = 0;
        uint64_t begunViolations = 0;
        uint32_t flushes = 0;
        for (uint32_t frame = 0; frame < frames; ++frame)
        {
            const uint64_t batch = h.handoff.Submitted();
            Queue& queue = h.BeginFill(batch);
            const uint32_t commands = 1 + random() % 5;
            for (uint32_t c = 0; c < commands; ++c)
            {
                EnqueueCommand(queue, sequence++, random() % 64);
            }
            h.EndFill(batch);
            h.handoff.Submit();

            // RenderThread::SubmitFrame과 같은 앞섬 제한.
            const uint64_t submitted = h.handoff.Submitted();
            const uint64_t required = submitted - std::min<uint64_t>(submitted, lead);
            if (begun)
            {
                h.handoff.WaitUntilBegun(required + 1);
                // 시작 수 required+1이면 묶음 required의 beforeWait가 이미 돌았고, 그 앞 묶음은 모두 끝났다.
                if (h.handoff.Begun() < required + 1 || h.beforeWaitCalls.load() < required + 1)
                {
                    ++begunViolations;
                }
            }
            else
            {
                h.handoff.WaitUntilCompleted(required);
            }
            if (h.handoff.Completed() + lead < submitted)
            {
                ++leadViolations;
            }

            // 가끔 flush (씬 로드, 재로드 상태 찍기처럼): 넘긴 것을 모두 끝낼 때까지 기다리고, 그 결과가 보여야 한다.
            if (frame % 97 == 13)
            {
                const uint64_t flushBatch = h.handoff.Submitted();
                Queue& flushQueue = h.BeginFill(flushBatch);
                uint64_t result = 0;
                flushQueue.Enqueue([&result, frame](RenderSide&) { result = 1000000ull + frame; });
                h.EndFill(flushBatch);
                h.handoff.Submit();
                h.handoff.WaitUntilCompleted(h.handoff.Submitted());
                CHECK(result == 1000000ull + frame);
                ++flushes;
            }
        }
        h.handoff.Stop();

        CHECK(h.render.thread != std::this_thread::get_id());
        CHECK(h.overlaps.load() == 0);
        CHECK(leadViolations == 0);
        CHECK(begunViolations == 0);
        CHECK(h.render.arraySumErrors == 0);
        CHECK(h.render.foreignThreadCommands == 0);
        REQUIRE(h.render.sequence.size() == sequence);
        bool ordered = true;
        for (uint64_t i = 0; i < sequence; ++i)
        {
            ordered = ordered && h.render.sequence[i] == i;
        }
        CHECK(ordered);
        CHECK(h.handoff.Completed() == frames + flushes);
        // 묶음마다 한 번 + 끝내기 전 한 번 이상.
        CHECK(h.beforeWaitCalls.load() >= frames + flushes);
        for (uint32_t q = 0; q < h.queueCount; ++q)
        {
            CHECK(h.queues[q].Empty());
        }
    }

    // 렌더 쪽이 보내는(SendMessage) 메시지를 받을 창 (메시지 전용).
    std::atomic<uint32_t> g_sentMessages{ 0 };

    LRESULT CALLBACK TestWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_USER + 1)
        {
            g_sentMessages.fetch_add(1);
            return 42;
        }
        return ::DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

TEST_CASE("handoff: game lead 1, long run on two threads keeps order, lead and queue ownership")
{
    RunFrames(1, 100000, false);
}

TEST_CASE("handoff: game lead 2, long run on two threads keeps order, lead and queue ownership")
{
    RunFrames(2, 100000, false);
}

TEST_CASE("handoff: game lead 1 waiting for the next begin frame keeps order, lead and queue ownership")
{
    RunFrames(1, 100000, true);
}

TEST_CASE("handoff: game lead 2 waiting for the next begin frame keeps order, lead and queue ownership")
{
    RunFrames(2, 100000, true);
}

TEST_CASE("handoff: stop runs the batches that were submitted but not waited for")
{
    HandoffHarness h(2);
    uint64_t sequence = 0;
    for (uint64_t batch = 0; batch < 3; ++batch)
    {
        // 기다리지 않고 큐 셋을 모두 채워 넘긴다 (앞섬 2에서 가능한 최대).
        Queue& queue = h.BeginFill(batch);
        EnqueueCommand(queue, sequence++, 8);
        EnqueueCommand(queue, sequence++, 0);
        h.EndFill(batch);
        h.handoff.Submit();
    }
    h.handoff.Stop();
    CHECK(h.handoff.Completed() == 3);
    CHECK(h.render.sequence.size() == sequence);
    CHECK(h.overlaps.load() == 0);
}

TEST_CASE("handoff: the waiting game thread handles messages sent from the render thread (no deadlock)")
{
    // DXGI가 창 스레드에 메시지를 보내고 기다리는 경우를 흉내 낸다. 게임 스레드가 렌더 스레드를 기다리는 동안 렌더 스레드가
    // 게임 스레드의 창에 SendMessage를 한다. 대기가 보낸 메시지를 처리하지 않으면 둘이 서로 기다린다 (이 테스트가 멈춘다).
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TestWindowProc;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MyEngineHandoffTestWindow";
    ::RegisterClassExW(&wc);
    HWND hwnd = ::CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    REQUIRE(hwnd != nullptr);
    g_sentMessages = 0;

    std::atomic<uint32_t> replies{ 0 };
    {
        HandoffHarness h(1);
        constexpr uint32_t kBatches = 50;
        for (uint32_t batch = 0; batch < kBatches; ++batch)
        {
            Queue& queue = h.BeginFill(batch);
            queue.Enqueue([hwnd, &replies](RenderSide&)
            {
                if (::SendMessageW(hwnd, WM_USER + 1, 0, 0) == 42)
                {
                    replies.fetch_add(1);
                }
            });
            h.EndFill(batch);
            h.handoff.Submit();
            h.handoff.WaitUntilCompleted(h.handoff.Submitted());
        }
        h.handoff.Stop();
        CHECK(h.handoff.GetStats().sentMessageWakeups >= 1);
    }
    CHECK(g_sentMessages.load() == 50);
    CHECK(replies.load() == 50);
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
}
