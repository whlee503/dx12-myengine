#include "Renderer/RenderCommandQueue.h"

#include <algorithm>
#include <cassert>

namespace
{
    size_t AlignUp(size_t value, size_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }
}

CommandArena::CommandArena(size_t blockBytes)
    : m_blockBytes(std::max<size_t>(blockBytes, 256))
{
}

CommandArena::~CommandArena()
{
    // 실행 함수가 클로저 타입을 안다. 남은 명령은 CommandQueue가 DiscardAll로 먼저 정리한다.
    assert(m_head == nullptr);
}

void CommandArena::NextBlock(size_t size, size_t alignment)
{
    const size_t needed = size + alignment;
    // 이미 잡아 둔 다음 블록 중 들어가는 것을 쓴다. 들어가지 않는 블록은 이번 묶음에서 건너뛴다.
    while (m_blockIndex + 1 < m_blocks.size())
    {
        ++m_blockIndex;
        m_offset = 0;
        if (m_blocks[m_blockIndex].size >= needed)
        {
            return;
        }
    }
    Block block;
    block.size = std::max(m_blockBytes, needed);
    block.memory = std::make_unique<std::byte[]>(block.size);
    m_stats.reservedBytes += block.size;
    ++m_stats.blockAllocations;
    m_blocks.push_back(std::move(block));
    m_blockIndex = m_blocks.size() - 1;
    m_offset = 0;
}

void* CommandArena::Allocate(size_t size, size_t alignment)
{
    assert(alignment != 0 && (alignment & (alignment - 1)) == 0);
    size = std::max<size_t>(size, 1);
    for (;;)
    {
        if (m_blockIndex < m_blocks.size())
        {
            Block& block = m_blocks[m_blockIndex];
            const uintptr_t base = reinterpret_cast<uintptr_t>(block.memory.get());
            const size_t aligned = AlignUp(base + m_offset, alignment) - base;
            if (aligned + size <= block.size)
            {
                m_stats.bytes += (aligned + size) - m_offset;
                m_offset = aligned + size;
                return block.memory.get() + aligned;
            }
        }
        NextBlock(size, alignment);
    }
}

void* CommandArena::AllocateCommand(size_t closureSize, size_t closureAlignment, InvokeFn invoke)
{
    CommandHeader* header = static_cast<CommandHeader*>(Allocate(sizeof(CommandHeader), alignof(CommandHeader)));
    void* closure = Allocate(closureSize, closureAlignment);
    ::new (header) CommandHeader{ invoke, nullptr, closure };
    if (m_tail != nullptr)
    {
        m_tail->next = header;
    }
    else
    {
        m_head = header;
    }
    m_tail = header;
    ++m_stats.commands;
    return closure;
}

void CommandArena::ExecuteAll(void* context)
{
    assert(context != nullptr);
    if (m_head == nullptr)
    {
        Reset();
        return;
    }
    uint64_t executed = 0;
    // 실행 중에 붙는 명령도 next로 이어지므로 같은 순회에서 실행된다.
    for (CommandHeader* header = m_head; header != nullptr; header = header->next)
    {
        header->invoke(header->closure, context);
        ++executed;
    }
    m_stats.executedCommands += executed;
    ++m_stats.executedBatches;
    Reset();
}

void CommandArena::DiscardAll()
{
    for (CommandHeader* header = m_head; header != nullptr; header = header->next)
    {
        header->invoke(header->closure, nullptr);
    }
    Reset();
}

void CommandArena::Reset()
{
    m_stats.peakBatchBytes = std::max(m_stats.peakBatchBytes, m_stats.bytes);
    m_stats.peakBatchCommands = std::max(m_stats.peakBatchCommands, m_stats.commands);
    m_stats.bytes = 0;
    m_stats.commands = 0;
    m_head = nullptr;
    m_tail = nullptr;
    m_blockIndex = 0;
    m_offset = 0;
}
