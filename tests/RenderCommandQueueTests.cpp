// 렌더 커맨드 큐 (src/Renderer/RenderCommandQueue.h, 결정 0021). 순수 CPU라 렌더러 없이 돈다.
// 순서, 복사 수명, 클로저 소멸, 여러 프레임(묶음) 경계에서 아레나 재사용을 본다.
#include "Renderer/RenderCommandQueue.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <memory>
#include <numeric>
#include <vector>

namespace
{
    struct TestContext
    {
        std::vector<int> order;
        uint64_t sum = 0;
    };

    using TestQueue = CommandQueue<TestContext>;

    // 소멸자가 불린 횟수를 센다.
    struct DestroyCounter
    {
        int* count = nullptr;
        explicit DestroyCounter(int* c) : count(c) {}
        DestroyCounter(const DestroyCounter&) = delete;
        DestroyCounter(DestroyCounter&& other) noexcept : count(other.count) { other.count = nullptr; }
        ~DestroyCounter()
        {
            if (count != nullptr)
            {
                ++*count;
            }
        }
    };
}

TEST_CASE("commands run in enqueue order and the queue is empty afterwards")
{
    TestQueue queue;
    TestContext context;
    for (int i = 0; i < 5; ++i)
    {
        queue.Enqueue([i](TestContext& c) { c.order.push_back(i); });
    }
    CHECK_FALSE(queue.Empty());
    CHECK(queue.GetStats().commands == 5);
    queue.Execute(context);
    CHECK(queue.Empty());
    CHECK(context.order == std::vector<int>{ 0, 1, 2, 3, 4 });
    CHECK(queue.GetStats().executedCommands == 5);
    CHECK(queue.GetStats().executedBatches == 1);
}

TEST_CASE("copied arrays do not depend on the game side data")
{
    TestQueue queue;
    TestContext context;
    {
        std::vector<uint32_t> source(1000);
        std::iota(source.begin(), source.end(), 1u);
        const std::span<const uint32_t> copy = queue.CopyArray(std::span<const uint32_t>(source));
        queue.Enqueue([copy](TestContext& c)
        {
            for (const uint32_t v : copy)
            {
                c.sum += v;
            }
        });
        // 게임 쪽이 원본을 바꾸고 버린다.
        std::fill(source.begin(), source.end(), 0u);
    }
    queue.Execute(context);
    CHECK(context.sum == 1000ull * 1001ull / 2ull);
}

TEST_CASE("closures are destroyed once after execution and discarded commands do not run")
{
    TestQueue queue;
    TestContext context;
    int destroyed = 0;
    queue.Enqueue([counter = DestroyCounter(&destroyed)](TestContext& c) { c.order.push_back(1); });
    CHECK(destroyed == 0);
    queue.Execute(context);
    CHECK(destroyed == 1);
    CHECK(context.order.size() == 1);

    queue.Enqueue([counter = DestroyCounter(&destroyed)](TestContext& c) { c.order.push_back(2); });
    queue.Discard();
    CHECK(destroyed == 2);
    CHECK(context.order.size() == 1);
    CHECK(queue.Empty());

    // 큐 소멸자도 남은 명령을 버린다.
    {
        TestQueue local;
        local.Enqueue([counter = DestroyCounter(&destroyed)](TestContext&) {});
    }
    CHECK(destroyed == 3);
}

TEST_CASE("captured shared ownership is released when the command finishes")
{
    TestQueue queue;
    TestContext context;
    auto scene = std::make_shared<std::vector<int>>(10, 7);
    queue.Enqueue([scene](TestContext& c) { c.sum += static_cast<uint64_t>((*scene)[3]); });
    CHECK(scene.use_count() == 2);
    queue.Execute(context);
    CHECK(scene.use_count() == 1);
    CHECK(context.sum == 7);
}

TEST_CASE("commands enqueued while executing run in the same batch")
{
    TestQueue queue;
    TestContext context;
    queue.Enqueue([&queue](TestContext& c)
    {
        c.order.push_back(1);
        queue.Enqueue([](TestContext& inner) { inner.order.push_back(3); });
    });
    queue.Enqueue([](TestContext& c) { c.order.push_back(2); });
    queue.Execute(context);
    CHECK(context.order == std::vector<int>{ 1, 2, 3 });
    CHECK(queue.Empty());
}

TEST_CASE("over-aligned closures and arrays are aligned")
{
    struct alignas(64) Wide
    {
        float values[16];
    };
    TestQueue queue(256);
    TestContext context;
    for (int i = 0; i < 20; ++i)
    {
        const std::span<Wide> array = queue.AllocateArray<Wide>(3);
        CHECK(reinterpret_cast<uintptr_t>(array.data()) % 64 == 0);
        Wide wide{};
        wide.values[0] = static_cast<float>(i);
        queue.Enqueue([wide](TestContext& c)
        {
            CHECK(reinterpret_cast<uintptr_t>(&wide) % 64 == 0);
            c.sum += static_cast<uint64_t>(wide.values[0]);
        });
    }
    queue.Execute(context);
    CHECK(context.sum == 190);
}

TEST_CASE("arrays larger than a block get their own block")
{
    TestQueue queue(1024);
    TestContext context;
    std::vector<uint64_t> big(10000, 3);
    const std::span<const uint64_t> copy = queue.CopyArray(std::span<const uint64_t>(big));
    queue.Enqueue([copy](TestContext& c)
    {
        for (const uint64_t v : copy)
        {
            c.sum += v;
        }
    });
    queue.Execute(context);
    CHECK(context.sum == 30000);
    CHECK(queue.GetStats().reservedBytes >= big.size() * sizeof(uint64_t));
}

TEST_CASE("frame boundaries: the arena is reused and stops allocating once warmed up")
{
    TestQueue queue(4096);
    TestContext context;
    std::vector<uint32_t> source;
    uint32_t allocationsAfterWarmup = 0;
    for (uint32_t frame = 0; frame < 200; ++frame)
    {
        // 프레임마다 크기가 다른 묶음 (최대 2000개, 8KB). 묶음마다 결과가 맞아야 한다.
        const uint32_t count = 1 + (frame * 37) % 2000;
        source.assign(count, frame);
        const std::span<const uint32_t> copy = queue.CopyArray(std::span<const uint32_t>(source));
        const uint32_t expectedFrame = frame;
        queue.Enqueue([copy, expectedFrame](TestContext& c)
        {
            for (const uint32_t v : copy)
            {
                REQUIRE(v == expectedFrame);
            }
            c.sum += copy.size();
        });
        queue.Enqueue([frame](TestContext& c) { c.order.push_back(static_cast<int>(frame)); });
        queue.Execute(context);
        CHECK(queue.Empty());
        if (frame == 100)
        {
            allocationsAfterWarmup = queue.GetStats().blockAllocations;
        }
    }
    CHECK(context.order.size() == 200);
    CHECK(context.order.back() == 199);
    CHECK(queue.GetStats().executedBatches == 200);
    // 앞 100프레임 안에 최대 묶음 크기가 지나갔으므로 그 뒤로는 블록을 새로 잡지 않는다.
    CHECK(queue.GetStats().blockAllocations == allocationsAfterWarmup);
    CHECK(queue.GetStats().peakBatchCommands == 2);
}

TEST_CASE("executing an empty queue is a no-op")
{
    TestQueue queue;
    TestContext context;
    queue.Execute(context);
    CHECK(queue.GetStats().executedBatches == 0);
    CHECK(queue.GetStats().blockAllocations == 0);
}
