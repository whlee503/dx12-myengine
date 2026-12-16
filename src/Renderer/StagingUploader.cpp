#include "Renderer/StagingUploader.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/CommandQueue.h"
#include "RHI/DeferredRelease.h"
#include "RHI/DescriptorHeap.h"

#include <algorithm>

namespace
{
    uint64_t AlignUp(uint64_t value, uint64_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }
}

StagingUploader::StagingUploader(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::CommandQueue& queue,
    RHI::DeferredReleaseQueue& releaseQueue, RHI::DescriptorHeap& bindlessHeap)
    : m_device(device)
    , m_allocator(allocator)
    , m_queue(queue)
    , m_releaseQueue(releaseQueue)
    , m_bindlessHeap(bindlessHeap)
{
}

StagingUploader::~StagingUploader()
{
    if (m_list != nullptr)
    {
        // Begin 뒤 Finish 없이 끝났다 (실패 경로). 기록한 것을 버리고 GPU를 기다린 뒤 놓는다.
        m_context->End();
        m_list = nullptr;
        m_queue.WaitForValue(m_lastFence);
    }
    for (uint32_t i = 0; i < 2; ++i)
    {
        if (m_buffers[i])
        {
            m_buffers[i].Get()->Unmap(0, nullptr);
            m_releaseQueue.Release(std::move(m_buffers[i]));
        }
    }
    m_releaseQueue.Release(std::move(m_queryReadback));
    if (m_queryHeap)
    {
        m_releaseQueue.Release(RHI::ComPtr<IUnknown>(m_queryHeap));
        m_queryHeap.Reset();
    }
}

bool StagingUploader::Begin(const Desc& desc, BeforeSubmit beforeSubmit)
{
    m_desc = desc;
    m_desc.bufferCount = std::clamp(desc.bufferCount, 1u, 2u);
    m_beforeSubmit = std::move(beforeSubmit);

    for (uint32_t i = 0; i < m_desc.bufferCount; ++i)
    {
        // 업로드 전체 크기의 버퍼 하나는 수백 MiB라 D3D12MA가 committed로 둔다. 버퍼 둘도 따로 잡는다.
        m_buffers[i] = m_allocator.CreateBuffer(m_desc.bufferBytes, D3D12_HEAP_TYPE_UPLOAD,
            i == 0 ? L"SceneStaging0" : L"SceneStaging1", RHI::Placement::Committed);
        if (!m_buffers[i])
        {
            return false;
        }
        const D3D12_RANGE noRead{ 0, 0 };
        void* mapped = nullptr;
        RHI_CHECK(m_buffers[i].Get()->Map(0, &noRead, &mapped));
        m_mapped[i] = static_cast<uint8_t*>(mapped);
        m_stats.stagingCapacity += m_desc.bufferBytes;
    }

    m_context = std::make_unique<RHI::CommandContext>();
    if (!m_context->Initialize(m_device, D3D12_COMMAND_LIST_TYPE_DIRECT, L"SceneUpload", m_desc.bufferCount))
    {
        return false;
    }

    RHI_CHECK(m_queue.Native()->GetTimestampFrequency(&m_timestampFrequency));
    D3D12_QUERY_HEAP_DESC queryDesc{};
    queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    queryDesc.Count = kMaxSubmits * kQueriesPerSubmit;
    RHI_CHECK(m_device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&m_queryHeap)));
    m_queryHeap->SetName(L"SceneUploadTimestamps");
    m_queryReadback = m_allocator.CreateBuffer(queryDesc.Count * sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK, L"SceneUploadTimestampReadback");
    if (!m_queryReadback)
    {
        return false;
    }

    StartBatch();
    return true;
}

void StagingUploader::StartBatch()
{
    const uint32_t slot = m_current;
    // 이 버퍼(와 같은 번호의 command allocator)를 마지막으로 쓴 제출이 끝나야 다시 쓴다.
    if (m_bufferFence[slot] > m_queue.CompletedValue())
    {
        const int64_t start = Clock::Now();
        m_queue.WaitForValue(m_bufferFence[slot]);
        m_stats.stallTicks += Clock::Now() - start;
        ++m_stats.stalls;
    }
    m_offset = 0;
    m_list = m_context->Begin(slot);
    // 밉 생성 compute가 bindless 힙을 쓴다 (DIRECTLY_INDEXED 루트 시그니처보다 먼저 묶는다).
    ID3D12DescriptorHeap* heaps[] = { m_bindlessHeap.Native() };
    m_list->SetDescriptorHeaps(1, heaps);
    if (m_stats.submits < kMaxSubmits)
    {
        m_list->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, m_stats.submits * kQueriesPerSubmit);
    }
}

void StagingUploader::SubmitBatch()
{
    const bool timed = m_stats.submits < kMaxSubmits;
    const uint32_t firstQuery = m_stats.submits * kQueriesPerSubmit;
    if (timed)
    {
        m_list->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, firstQuery + 1);
    }
    if (m_beforeSubmit)
    {
        m_beforeSubmit(m_list);
    }
    if (timed)
    {
        m_list->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, firstQuery + 2);
        m_list->ResolveQueryData(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, firstQuery, kQueriesPerSubmit,
            m_queryReadback.Get(), firstQuery * sizeof(uint64_t));
    }
    m_context->End();
    m_queue.Execute(m_list);
    m_list = nullptr;
    m_lastFence = m_queue.Signal();
    m_bufferFence[m_current] = m_lastFence;
    ++m_stats.submits;
    m_current = (m_current + 1) % m_desc.bufferCount;
}

StagingUploader::Region StagingUploader::Allocate(uint64_t size, uint64_t alignment)
{
    if (size > m_desc.bufferBytes)
    {
        Log::Fatal("Staging allocation of {} bytes does not fit a {} byte staging buffer", size, m_desc.bufferBytes);
    }
    uint64_t offset = AlignUp(m_offset, alignment);
    if (offset + size > m_desc.bufferBytes)
    {
        if (m_desc.bufferCount == 1)
        {
            Log::Fatal("Staging buffer of {} bytes is full (needed {} more at offset {})", m_desc.bufferBytes, size, offset);
        }
        SubmitBatch();
        StartBatch();
        offset = 0;
    }
    m_offset = offset + size;
    m_stats.allocatedBytes += size;
    Region region;
    region.cpu = m_mapped[m_current] + offset;
    region.resource = m_buffers[m_current].Get();
    region.offset = offset;
    return region;
}

uint64_t StagingUploader::Finish()
{
    SubmitBatch();
    const int64_t waitStart = Clock::Now();
    m_queue.WaitForValue(m_lastFence);
    m_stats.finishWaitTicks = Clock::Now() - waitStart;

    // GPU 시간 (timestamp tick → ms).
    const uint32_t timed = std::min(m_stats.submits, kMaxSubmits);
    const D3D12_RANGE readRange{ 0, timed * kQueriesPerSubmit * sizeof(uint64_t) };
    void* mapped = nullptr;
    if (timed > 0 && SUCCEEDED(m_queryReadback.Get()->Map(0, &readRange, &mapped)))
    {
        const uint64_t* ticks = static_cast<const uint64_t*>(mapped);
        const double toMs = 1000.0 / static_cast<double>(m_timestampFrequency);
        for (uint32_t i = 0; i < timed; ++i)
        {
            const uint64_t start = ticks[i * kQueriesPerSubmit];
            const uint64_t copied = ticks[i * kQueriesPerSubmit + 1];
            const uint64_t end = ticks[i * kQueriesPerSubmit + 2];
            m_stats.gpuCopyMs += static_cast<double>(copied - start) * toMs;
            m_stats.gpuAfterCopyMs += static_cast<double>(end - copied) * toMs;
        }
        m_stats.gpuSpanMs = static_cast<double>(ticks[(timed - 1) * kQueriesPerSubmit + 2] - ticks[0]) * toMs;
        const D3D12_RANGE noWrite{ 0, 0 };
        m_queryReadback.Get()->Unmap(0, &noWrite);
    }

    // GPU가 다 썼다. 그래도 직접 놓지 않고 지연 삭제 큐로 넘긴다 (다음 프레임 제출의 펜스 값에 묶여 그 뒤에 파괴된다).
    for (uint32_t i = 0; i < 2; ++i)
    {
        if (m_buffers[i])
        {
            m_buffers[i].Get()->Unmap(0, nullptr);
            m_releaseQueue.Release(std::move(m_buffers[i]));
        }
    }
    m_releaseQueue.Release(std::move(m_queryReadback));
    m_releaseQueue.Release(RHI::ComPtr<IUnknown>(m_queryHeap));
    m_queryHeap.Reset();
    m_context.reset();
    return m_lastFence;
}
