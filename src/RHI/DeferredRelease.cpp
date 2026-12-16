#include "RHI/DeferredRelease.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/CommandQueue.h"

#include <algorithm>

namespace
{
    // 위반 로그는 처음 몇 번만 남긴다 (일부러 어기는 시험 실행에서 로그가 넘치지 않게).
    constexpr uint64_t kMaxViolationLogs = 8;
    constexpr uint64_t kFlushFrame = UINT64_MAX;
}

RHI::DeferredReleaseQueue::~DeferredReleaseQueue()
{
    if (PendingCount() != 0)
    {
        // 소멸자는 GPU 완료를 확인할 수 없다. Renderer::Shutdown이 Flush 뒤 ReleaseAllAfterFlush를 불러 비워 둬야 한다.
        Log::Warning("DeferredReleaseQueue destroyed with {} pending entries (released without a GPU completion check)", PendingCount());
    }
}

void RHI::DeferredReleaseQueue::Initialize(CommandQueue& queue)
{
    m_owner.Bind();
    m_queue = &queue;
}

void RHI::DeferredReleaseQueue::Push(Entry&& entry)
{
    THREAD_CHECK(m_owner, "DeferredReleaseQueue::Release");
    m_pendingBytes += entry.bytes;
    m_uncommitted.push_back(std::move(entry));
    ++m_stats.released;
    m_stats.peakPending = std::max<uint64_t>(m_stats.peakPending, PendingCount());
    m_stats.peakPendingBytes = std::max(m_stats.peakPendingBytes, m_pendingBytes);
}

void RHI::DeferredReleaseQueue::Release(GpuResource&& resource)
{
    if (!resource)
    {
        return;
    }
    Entry entry;
    entry.bytes = resource.AllocatedBytes();
    entry.object = resource.Detach();
    Push(std::move(entry));
}

void RHI::DeferredReleaseQueue::Release(ComPtr<IUnknown> object)
{
    if (!object)
    {
        return;
    }
    Entry entry;
    entry.object = std::move(object);
    Push(std::move(entry));
}

uint32_t RHI::DeferredReleaseQueue::RegisterDescriptorHeap(DescriptorFreeFunction free)
{
    m_descriptorHeaps.push_back(std::move(free));
    return static_cast<uint32_t>(m_descriptorHeaps.size() - 1);
}

void RHI::DeferredReleaseQueue::ReleaseDescriptors(uint32_t heap, uint32_t first, uint32_t count)
{
    if (heap >= m_descriptorHeaps.size())
    {
        Log::Fatal("DeferredReleaseQueue::ReleaseDescriptors: heap {} is not registered ({} heaps)", heap, m_descriptorHeaps.size());
    }
    if (count == 0)
    {
        return;
    }
    Entry entry;
    entry.descriptorHeap = heap;
    entry.descriptorFirst = first;
    entry.descriptorCount = count;
    Push(std::move(entry));
}

void RHI::DeferredReleaseQueue::Commit(uint64_t fenceValue, uint64_t frameIndex)
{
    THREAD_CHECK(m_owner, "DeferredReleaseQueue::Commit");
    if (m_uncommitted.empty())
    {
        return;
    }
    if (fenceValue < m_lastCommitFence)
    {
        // 펜스 값 순서가 깨지면 앞에서부터 회수하는 가정이 틀린다.
        Log::Fatal("DeferredReleaseQueue::Commit: fence value {} is older than the previous commit {}", fenceValue, m_lastCommitFence);
    }
    m_lastCommitFence = fenceValue;
    for (Entry& entry : m_uncommitted)
    {
        entry.fenceValue = fenceValue;
        entry.commitFrame = frameIndex;
        m_entries.push_back(std::move(entry));
    }
    m_uncommitted.clear();
}

void RHI::DeferredReleaseQueue::Retire(uint64_t completedFenceValue, uint64_t frameIndex)
{
    THREAD_CHECK(m_owner, "DeferredReleaseQueue::Retire");
    const int64_t start = Clock::Now();
    DestroyUpTo(completedFenceValue, frameIndex);
    ++m_stats.retireCalls;
    m_stats.retireTicks += Clock::Now() - start;
}

void RHI::DeferredReleaseQueue::ReleaseAllAfterFlush()
{
    THREAD_CHECK(m_owner, "DeferredReleaseQueue::ReleaseAllAfterFlush");
    // Flush가 마지막 Signal 값까지 기다렸으므로, 지금까지 제출한 작업은 모두 끝났다.
    // Commit하지 않은 항목도 그 작업 안에서만 쓰였을 수 있으므로 마지막 Signal 값에 묶는다.
    const uint64_t lastSignaled = m_queue->LastSignaledValue();
    Commit(std::max(lastSignaled, m_lastCommitFence), kFlushFrame);
    DestroyUpTo(lastSignaled, kFlushFrame);
    if (!m_entries.empty())
    {
        // 마지막 Signal 뒤의 값으로 Commit한 것이 있다는 뜻이다. Destroy의 검사가 기다린 뒤 파괴한다.
        Log::Warning("DeferredReleaseQueue: {} entries committed past the last signaled value {}", m_entries.size(), lastSignaled);
        DestroyUpTo(UINT64_MAX, kFlushFrame);
    }
}

void RHI::DeferredReleaseQueue::DestroyUpTo(uint64_t completedFenceValue, uint64_t frameIndex)
{
    if (m_entries.empty() || m_entries.front().fenceValue > completedFenceValue)
    {
        return;
    }
    // 실제 완료 값. 넘겨받은 값을 믿지 않고 펜스에서 다시 읽는다 (위반을 잡으려는 것이다).
    uint64_t actualCompleted = m_queue->CompletedValue();
    while (!m_entries.empty() && m_entries.front().fenceValue <= completedFenceValue)
    {
        Destroy(m_entries.front(), actualCompleted, frameIndex);
        m_entries.pop_front();
    }
}

void RHI::DeferredReleaseQueue::Destroy(Entry& entry, uint64_t& actualCompleted, uint64_t frameIndex)
{
    if (entry.fenceValue > actualCompleted)
    {
        // 완료 값을 잘못 넘겼거나 펜스 값을 잘못 묶었다. GPU가 아직 쓰고 있을 수 있다.
        // 방금 읽은 값이 오래되었을 수 있으므로 한 번 더 읽고 판단한다.
        actualCompleted = m_queue->CompletedValue();
    }
    if (entry.fenceValue > actualCompleted)
    {
        ++m_stats.violations;
        if (m_stats.violations <= kMaxViolationLogs)
        {
            Log::Error("Deferred release violation: entry committed at fence {} (frame {}) destroyed while the queue has completed only {}; "
                "waiting for the GPU before destroying it", entry.fenceValue, entry.commitFrame, actualCompleted);
        }
        m_queue->WaitForValue(entry.fenceValue);
        actualCompleted = m_queue->CompletedValue();
    }

    if (frameIndex == kFlushFrame || entry.commitFrame == kFlushFrame)
    {
        ++m_stats.destroyedByFlush;
    }
    else
    {
        const uint64_t lag = frameIndex >= entry.commitFrame ? frameIndex - entry.commitFrame : 0;
        ++m_stats.frameLag[std::min<uint64_t>(lag, Stats::kLagBuckets - 1)];
    }

    if (entry.object)
    {
        entry.object.Reset();
    }
    else
    {
        m_descriptorHeaps[entry.descriptorHeap](entry.descriptorFirst, entry.descriptorCount);
        ++m_stats.descriptorRanges;
        m_stats.descriptors += entry.descriptorCount;
    }
    m_pendingBytes -= entry.bytes;
    ++m_stats.destroyed;
}

void RHI::DeferredReleaseQueue::ResetStats()
{
    m_stats = {};
    m_stats.peakPending = PendingCount();
    m_stats.peakPendingBytes = m_pendingBytes;
}
