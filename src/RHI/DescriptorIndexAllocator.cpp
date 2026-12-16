#include "RHI/DescriptorIndexAllocator.h"

#include "Core/Log.h"

#include <algorithm>
#include <bit>

namespace
{
    constexpr uint64_t RangeMask(uint32_t bit, uint32_t count)
    {
        return (count == 64 ? ~0ull : ((1ull << count) - 1)) << bit;
    }
}

void RHI::DescriptorIndexAllocator::Initialize(uint32_t capacity)
{
    if (capacity == 0)
    {
        Log::Fatal("DescriptorIndexAllocator: capacity must be at least 1");
    }
    const uint32_t blocks = (capacity + kBlockSize - 1) / kBlockSize;
    m_used.assign(blocks, 0);
    const uint32_t tail = capacity % kBlockSize;
    if (tail != 0)
    {
        // 힙 밖의 비트는 언제나 사용 중으로 둔다.
        m_used.back() = ~RangeMask(0, tail);
    }
    // 요약: 블록마다 빈 비트가 하나라도 있으면 1. 처음에는 모든 블록이 비어 있다.
    m_hasFree.assign((blocks + kBlockSize - 1) / kBlockSize, 0);
    for (uint32_t block = 0; block < blocks; ++block)
    {
        m_hasFree[block / kBlockSize] |= 1ull << (block % kBlockSize);
    }
    m_stats = {};
    m_stats.capacity = capacity;
}

uint32_t RHI::DescriptorIndexAllocator::Allocate(uint32_t count)
{
    if (count == 0 || count > kMaxRange)
    {
        Log::Fatal("DescriptorIndexAllocator::Allocate: count {} is out of range 1~{}", count, kMaxRange);
    }
    // 요약 비트맵에서 빈 자리가 있는 블록만 낮은 번호부터 본다. 단일 인덱스는 처음 본 블록에서 끝난다.
    for (uint32_t word = 0; word < m_hasFree.size(); ++word)
    {
        uint64_t candidates = m_hasFree[word];
        while (candidates != 0)
        {
            const uint32_t block = word * kBlockSize + static_cast<uint32_t>(std::countr_zero(candidates));
            candidates &= candidates - 1;
            const uint64_t freeBits = ~m_used[block];
            // run: 그 비트부터 count개가 모두 비어 있는 자리. 오른쪽 시프트는 위에서 0을 채우므로 블록 경계를 넘는 자리는 빠진다.
            uint64_t run = freeBits;
            for (uint32_t k = 1; k < count && run != 0; ++k)
            {
                run &= freeBits >> k;
            }
            if (run == 0)
            {
                continue;
            }
            const uint32_t bit = static_cast<uint32_t>(std::countr_zero(run));
            m_used[block] |= RangeMask(bit, count);
            if (m_used[block] == ~0ull)
            {
                m_hasFree[word] &= ~(1ull << (block % kBlockSize));
            }
            const uint32_t first = block * kBlockSize + bit;
            m_stats.live += count;
            m_stats.peakLive = std::max(m_stats.peakLive, m_stats.live);
            m_stats.highWater = std::max(m_stats.highWater, first + count);
            ++m_stats.allocations;
            return first;
        }
    }
    ++m_stats.failures;
    return kInvalid;
}

void RHI::DescriptorIndexAllocator::Free(uint32_t first, uint32_t count)
{
    const uint32_t block = first / kBlockSize;
    const uint32_t bit = first % kBlockSize;
    if (count == 0 || count > kMaxRange || bit + count > kBlockSize || first + count > m_stats.capacity)
    {
        Log::Fatal("DescriptorIndexAllocator::Free: range [{}, {}) is invalid (capacity {})", first, first + count, m_stats.capacity);
    }
    const uint64_t mask = RangeMask(bit, count);
    if ((m_used[block] & mask) != mask)
    {
        // 발급하지 않은 인덱스를 놓거나 두 번 놓았다. 그대로 두면 같은 인덱스를 두 리소스가 쓰게 된다.
        Log::Fatal("DescriptorIndexAllocator::Free: range [{}, {}) is not fully allocated (double free?)", first, first + count);
    }
    m_used[block] &= ~mask;
    m_hasFree[block / kBlockSize] |= 1ull << (block % kBlockSize);
    m_stats.live -= count;
    ++m_stats.frees;
}

void RHI::DescriptorIndexAllocator::FreeRunStats(uint32_t& largestRun, uint32_t& runCount) const
{
    largestRun = 0;
    runCount = 0;
    uint32_t current = 0;
    for (uint32_t index = 0; index < m_stats.capacity; ++index)
    {
        const bool used = (m_used[index / kBlockSize] >> (index % kBlockSize)) & 1ull;
        if (used)
        {
            current = 0;
            continue;
        }
        if (current == 0)
        {
            ++runCount;
        }
        ++current;
        largestRun = std::max(largestRun, current);
    }
}
