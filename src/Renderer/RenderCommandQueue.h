#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

// 게임 쪽 → 렌더 쪽 명령 큐 (M3-1, 결정 0021). UE ENQUEUE_RENDER_COMMAND에 해당한다.
//
// 저장소: 블록 단위로 늘어나는 바이트 아레나 하나. 명령은 클로저(람다)를 아레나에 그대로 만들고, 명령 머리(실행 함수 +
// 다음 명령)로 넣은 순서대로 잇는다. 명령이 들고 가는 배열(오브젝트 트랜스폼 등)도 같은 아레나에 복사한다
// (AllocateArray, CopyArray). 그래서 명령은 게임 쪽 데이터를 가리키지 않고, 비운 뒤에는 아레나를 처음부터 다시 쓴다.
// 블록은 버리지 않으므로 한 번 늘어난 뒤로는 프레임마다 힙 할당이 없다.
//
// 스레드: 이 클래스 자체는 동기화하지 않는다. 한 시점에 한 스레드가 쓰거나 비운다. M3-1은 한 스레드에서 쓰고 비운다.
// M3-2에서 렌더 스레드를 띄우면 큐 두 개를 번갈아(게임 쪽이 하나를 채우는 동안 렌더 쪽이 다른 하나를 비움) 쓰거나
// 넘기는 지점에 동기화를 붙인다.
//
// 클로저 규칙
// - 실행 인자는 Context&다 (렌더러에서는 Renderer).
// - 복사나 이동으로 만들 수 있어야 하고, 실행 뒤 바로 소멸자가 불린다. 실행하지 않고 버리면(Discard) 소멸자만 불린다.
// - 아레나 배열(std::span)은 그 명령이 실행될 때까지 유효하다. 같은 묶음 안의 다른 명령이 들고 가도 된다.
class CommandArena
{
public:
    // 클로저를 실행하고(context가 nullptr이 아니면) 소멸시킨다.
    using InvokeFn = void (*)(void* closure, void* context);

    struct Stats
    {
        // 지금 묶음 (마지막 Execute 또는 Discard 뒤)
        uint32_t commands = 0;
        uint64_t bytes = 0;          // 명령 머리 + 클로저 + 배열, 정렬 패딩 포함
        // 누적
        uint64_t executedCommands = 0;
        uint64_t executedBatches = 0;
        uint64_t peakBatchBytes = 0;
        uint32_t peakBatchCommands = 0;
        uint32_t blockAllocations = 0; // 힙에서 블록을 새로 잡은 횟수
        uint64_t reservedBytes = 0;    // 잡아 둔 블록 바이트 합
    };

    explicit CommandArena(size_t blockBytes = 64 * 1024);
    ~CommandArena();

    CommandArena(const CommandArena&) = delete;
    CommandArena& operator=(const CommandArena&) = delete;

    // 정렬된 빈 공간. 블록 하나보다 크면 그 크기의 블록을 따로 잡는다.
    void* Allocate(size_t size, size_t alignment);

    // 클로저 자리를 잡고 명령 목록 끝에 잇는다. 돌려준 자리에 클로저를 만들어야 한다.
    void* AllocateCommand(size_t closureSize, size_t closureAlignment, InvokeFn invoke);

    // 넣은 순서대로 실행하고 비운다. 실행 중에 새 명령이 들어오면(명령이 명령을 넣으면) 그것도 이번에 실행한다.
    void ExecuteAll(void* context);
    // 실행하지 않고 소멸자만 부르고 비운다 (종료 때 남은 명령).
    void DiscardAll();

    bool Empty() const { return m_head == nullptr; }
    uint32_t PendingCommands() const { return m_stats.commands; }
    const Stats& GetStats() const { return m_stats; }

private:
    struct CommandHeader
    {
        InvokeFn invoke = nullptr;
        CommandHeader* next = nullptr;
        void* closure = nullptr;
    };

    struct Block
    {
        std::unique_ptr<std::byte[]> memory;
        size_t size = 0;
    };

    // 다음 블록으로 넘어가거나 새 블록을 잡는다. size + alignment가 들어가는 블록을 고른다.
    void NextBlock(size_t size, size_t alignment);
    void Reset();

    size_t m_blockBytes;
    std::vector<Block> m_blocks;
    size_t m_blockIndex = 0;
    size_t m_offset = 0;
    CommandHeader* m_head = nullptr;
    CommandHeader* m_tail = nullptr;
    Stats m_stats;
};

template <class Context>
class CommandQueue
{
public:
    explicit CommandQueue(size_t blockBytes = 64 * 1024) : m_arena(blockBytes) {}
    ~CommandQueue() { m_arena.DiscardAll(); }

    CommandQueue(const CommandQueue&) = delete;
    CommandQueue& operator=(const CommandQueue&) = delete;

    // 게임 쪽. command는 void(Context&)로 부를 수 있어야 한다.
    template <class F>
    void Enqueue(F&& command)
    {
        using Closure = std::decay_t<F>;
        static_assert(std::is_invocable_v<Closure&, Context&>, "명령은 void(Context&)로 불려야 한다");
        void* memory = m_arena.AllocateCommand(sizeof(Closure), alignof(Closure), &Invoke<Closure>);
        ::new (memory) Closure(std::forward<F>(command));
    }

    // 명령이 들고 갈 배열 자리 (값은 비어 있다). 실행할 때까지 유효하다.
    template <class T>
    std::span<T> AllocateArray(size_t count)
    {
        static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>, "아레나 배열은 소멸자를 부르지 않는다");
        if (count == 0)
        {
            return {};
        }
        T* data = static_cast<T*>(m_arena.Allocate(sizeof(T) * count, alignof(T)));
        return { data, count };
    }

    template <class T>
    std::span<const T> CopyArray(std::span<const T> source)
    {
        std::span<T> copy = AllocateArray<std::remove_const_t<T>>(source.size());
        if (!source.empty())
        {
            std::memcpy(copy.data(), source.data(), source.size_bytes());
        }
        return copy;
    }

    // 렌더 쪽. 넣은 순서대로 실행하고 비운다.
    void Execute(Context& context) { m_arena.ExecuteAll(&context); }
    void Discard() { m_arena.DiscardAll(); }

    bool Empty() const { return m_arena.Empty(); }
    const CommandArena::Stats& GetStats() const { return m_arena.GetStats(); }

private:
    template <class Closure>
    static void Invoke(void* closure, void* context)
    {
        Closure* typed = static_cast<Closure*>(closure);
        if (context != nullptr)
        {
            (*typed)(*static_cast<Context*>(context));
        }
        typed->~Closure();
    }

    CommandArena m_arena;
};
