#include "RenderGraph/FrameArena.h"

#include <algorithm>
#include <cstring>

namespace RG
{
    void* FrameArena::Allocate(size_t size, size_t alignment)
    {
        if (size == 0)
        {
            size = 1;
        }
        // 지금 블록부터 들어가는 블록을 찾는다. Reset 뒤에는 앞 프레임의 블록을 차례로 다시 쓴다.
        while (m_current < m_blocks.size())
        {
            Block& block = m_blocks[m_current];
            const uintptr_t base = reinterpret_cast<uintptr_t>(block.memory.get());
            const uintptr_t aligned = (base + m_offset + alignment - 1) & ~(static_cast<uintptr_t>(alignment) - 1);
            const size_t begin = static_cast<size_t>(aligned - base);
            if (begin + size <= block.size)
            {
                m_offset = begin + size;
                return block.memory.get() + begin;
            }
            ++m_current;
            m_offset = 0;
        }

        // 새 블록. 블록보다 큰 요청은 그 크기의 블록 하나를 쓴다.
        Block block;
        block.size = std::max(m_blockSize, size + alignment);
        block.memory = std::make_unique<std::byte[]>(block.size);
        m_blocks.push_back(std::move(block));
        m_current = m_blocks.size() - 1;
        m_offset = 0;
        return Allocate(size, alignment);
    }

    std::string_view FrameArena::CopyString(std::string_view text)
    {
        if (text.empty())
        {
            return {};
        }
        char* memory = static_cast<char*>(Allocate(text.size(), 1));
        std::memcpy(memory, text.data(), text.size());
        return { memory, text.size() };
    }

    void FrameArena::Reset()
    {
        m_current = 0;
        m_offset = 0;
    }

    size_t FrameArena::ReservedBytes() const
    {
        size_t bytes = 0;
        for (const Block& block : m_blocks)
        {
            bytes += block.size;
        }
        return bytes;
    }
}
