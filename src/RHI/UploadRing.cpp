#include "RHI/UploadRing.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/CommandQueue.h"

#include <algorithm>

namespace
{
    constexpr uint64_t AlignUp(uint64_t value, uint64_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }
}

RHI::UploadRing::~UploadRing()
{
    if (m_buffer && m_cpuBase != nullptr)
    {
        m_buffer.Get()->Unmap(0, nullptr);
    }
}

bool RHI::UploadRing::Initialize(GpuAllocator& allocator, CommandQueue& queue, uint64_t capacity, const wchar_t* name)
{
    m_queue = &queue;
    m_capacity = AlignUp(std::max<uint64_t>(capacity, kMaxAlignment), kMaxAlignment);
    m_buffer = allocator.CreateBuffer(m_capacity, D3D12_HEAP_TYPE_UPLOAD, name, Placement::Committed);
    if (!m_buffer)
    {
        return false;
    }
    // UPLOAD 힙은 계속 매핑해 둬도 된다. CPU는 쓰기만 하므로 읽기 범위는 비운다.
    const D3D12_RANGE noRead{ 0, 0 };
    void* mapped = nullptr;
    const HRESULT hr = m_buffer.Get()->Map(0, &noRead, &mapped);
    if (FAILED(hr))
    {
        Log::Error("UploadRing Map failed: hr={}", HResultToString(hr));
        return false;
    }
    m_cpuBase = static_cast<uint8_t*>(mapped);
    m_gpuBase = m_buffer.GpuAddress();
    Log::Info("Upload ring: {:.1f} MiB (UPLOAD heap, committed, persistently mapped)", static_cast<double>(m_capacity) / (1024.0 * 1024.0));
    return true;
}

RHI::UploadRing::Allocation RHI::UploadRing::Allocate(uint64_t size, uint64_t alignment)
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > kMaxAlignment)
    {
        Log::Fatal("UploadRing::Allocate: alignment {} must be a power of two <= {}", alignment, kMaxAlignment);
    }
    if (size == 0)
    {
        size = 1;
    }
    if (size > m_capacity)
    {
        Log::Fatal("UploadRing::Allocate: {} bytes exceeds ring capacity {} bytes", size, m_capacity);
    }

    for (;;)
    {
        // capacity가 kMaxAlignment의 배수이므로 가상 위치를 정렬하면 실제 오프셋도 정렬된다.
        uint64_t start = AlignUp(m_head, alignment);
        const uint64_t offset = start % m_capacity;
        bool wrapped = false;
        if (offset + size > m_capacity)
        {
            // 끝에 들어가지 않으면 남은 끝부분을 버리고 처음부터 쓴다. 버린 영역도 이번 Commit에 묶인다.
            start += m_capacity - offset;
            wrapped = true;
        }
        const uint64_t end = start + size;
        if (end - m_tail <= m_capacity)
        {
            m_head = end;
            if (wrapped)
            {
                ++m_stats.wraps;
            }
            m_stats.peakInUseBytes = std::max(m_stats.peakInUseBytes, m_head - m_tail);
            const uint64_t physical = start % m_capacity;
            return { m_cpuBase + physical, m_gpuBase + physical, m_buffer.Get(), physical };
        }

        // 자리가 없다. GPU가 이미 끝낸 것부터 돌려받고, 그래도 없으면 가장 오래된 것을 기다린다.
        const size_t before = m_retirePoints.size();
        Retire(m_queue->CompletedValue());
        if (m_retirePoints.size() != before)
        {
            continue;
        }
        if (!WaitForOldest())
        {
            Log::Fatal("UploadRing: uncommitted allocations ({} bytes) plus a {}-byte request exceed capacity {} bytes. "
                "Increase the ring size.", m_head - m_committedHead, size, m_capacity);
        }
    }
}

bool RHI::UploadRing::WaitForOldest()
{
    if (m_retirePoints.empty())
    {
        return false;
    }
    const uint64_t fenceValue = m_retirePoints.front().fenceValue;
    if (!m_stallWarned)
    {
        Log::Warning("Upload ring full ({} bytes in use): waiting for fence {} on the CPU. Further stalls are counted in the ring stats.",
            m_head - m_tail, fenceValue);
        m_stallWarned = true;
    }
    const int64_t start = Clock::Now();
    m_queue->WaitForValue(fenceValue);
    ++m_stats.stalls;
    m_stats.stallTicks += Clock::Now() - start;
    Retire(fenceValue);
    return true;
}

void RHI::UploadRing::Commit(uint64_t fenceValue)
{
    if (m_head == m_committedHead)
    {
        return;
    }
    const uint64_t bytes = m_head - m_committedHead;
    m_retirePoints.push_back({ fenceValue, m_head });
    m_committedHead = m_head;
    ++m_stats.commits;
    m_stats.committedBytes += bytes;
    m_stats.maxCommitBytes = std::max(m_stats.maxCommitBytes, bytes);
}

void RHI::UploadRing::Retire(uint64_t completedFenceValue)
{
    while (!m_retirePoints.empty() && m_retirePoints.front().fenceValue <= completedFenceValue)
    {
        m_tail = m_retirePoints.front().end;
        m_retirePoints.pop_front();
    }
}

void RHI::UploadRing::Reset()
{
    if (m_head != m_committedHead)
    {
        Log::Warning("UploadRing::Reset: {} uncommitted bytes discarded", m_head - m_committedHead);
    }
    m_retirePoints.clear();
    m_head = 0;
    m_tail = 0;
    m_committedHead = 0;
}
