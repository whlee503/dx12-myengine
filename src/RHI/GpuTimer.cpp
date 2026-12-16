#include "RHI/GpuTimer.h"

#include "Core/Clock.h"
#include "Core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

RHI::GpuTimer::~GpuTimer() = default;

bool RHI::GpuTimer::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue)
{
    m_queue = queue;

    HRESULT hr = queue->GetTimestampFrequency(&m_frequency);
    if (FAILED(hr) || m_frequency == 0)
    {
        Log::Error("GetTimestampFrequency failed: hr={}", HResultToString(hr));
        return false;
    }

    D3D12_QUERY_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    heapDesc.Count = kMaxSlots * kQueriesPerSlot;
    hr = device->CreateQueryHeap(&heapDesc, IID_PPV_ARGS(&m_queryHeap));
    if (FAILED(hr))
    {
        Log::Error("CreateQueryHeap failed: hr={}", HResultToString(hr));
        return false;
    }
    m_queryHeap->SetName(L"GpuTimerQueries");

    // ResolveQueryData의 대상은 COPY_DEST 상태로 계속 둔다. readback 힙은 다른 상태로 바꿀 수 없다.
    const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_READBACK);
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(sizeof(uint64_t) * heapDesc.Count);
    hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_readback));
    if (FAILED(hr))
    {
        Log::Error("CreateCommittedResource (timestamp readback) failed: hr={}", HResultToString(hr));
        return false;
    }
    m_readback->SetName(L"GpuTimerReadback");

    Calibrate();
    m_firstGpuRef = m_gpuRef;
    m_firstQpcRef = m_qpcRef;
    m_calibrationStats = {};
    Log::Info("GPU timestamp frequency: {} Hz (QPC {} Hz)", m_frequency, Clock::Frequency());
    return true;
}

void RHI::GpuTimer::BeginFrame(uint32_t slot, uint64_t frameIndex)
{
    SlotState& state = m_slots[slot];
    if (state.pending)
    {
        Log::Warning("GpuTimer slot {} still holds frame {} (not collected), dropping it", slot, state.frameIndex);
    }
    state = {};
    state.frameIndex = frameIndex;
    m_recordingSlot = slot;
}

uint32_t RHI::GpuTimer::BeginScope(ID3D12GraphicsCommandList* list, const char* name)
{
    SlotState& state = m_slots[m_recordingSlot];
    if (state.scopeCount >= kMaxScopes)
    {
        // 프레임마다 경고하면 로그가 넘친다. 실행에서 처음 한 번만 남기고 나머지는 센다.
        if (m_droppedTotal == 0)
        {
            Log::Warning("GPU scope '{}' dropped: more than {} scopes in frame {} (counted in FrameResult::droppedScopes)",
                name != nullptr ? name : "", kMaxScopes, state.frameIndex);
        }
        ++state.droppedScopes;
        ++m_droppedTotal;
        return kInvalidScope;
    }
    const uint32_t scope = state.scopeCount++;
    state.names[scope] = name;
    list->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, m_recordingSlot * kQueriesPerSlot + scope * 2);
    return scope;
}

void RHI::GpuTimer::EndScope(ID3D12GraphicsCommandList* list, uint32_t scope)
{
    if (scope == kInvalidScope)
    {
        return;
    }
    SlotState& state = m_slots[m_recordingSlot];
    state.ended[scope] = true;
    list->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, m_recordingSlot * kQueriesPerSlot + scope * 2 + 1);
}

void RHI::GpuTimer::EndFrame(ID3D12GraphicsCommandList* list)
{
    SlotState& state = m_slots[m_recordingSlot];
    // 쓰지 않은 query를 resolve하면 정의되지 않은 값이 나온다. 닫히지 않은 구간은 여기서 닫는다.
    for (uint32_t scope = 0; scope < state.scopeCount; ++scope)
    {
        if (!state.ended[scope])
        {
            Log::Warning("GPU scope '{}' was not ended (frame {})", state.names[scope], state.frameIndex);
            EndScope(list, scope);
        }
    }
    if (state.scopeCount > 0)
    {
        const uint32_t first = m_recordingSlot * kQueriesPerSlot;
        list->ResolveQueryData(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first, state.scopeCount * 2,
            m_readback.Get(), sizeof(uint64_t) * first);
        state.pending = true;
    }
    m_recordingSlot = UINT32_MAX;
}

bool RHI::GpuTimer::Collect(uint32_t slot, FrameResult& out)
{
    SlotState& state = m_slots[slot];
    if (!state.pending)
    {
        return false;
    }
    state.pending = false;

    const uint32_t queryCount = state.scopeCount * 2;
    const size_t begin = sizeof(uint64_t) * slot * kQueriesPerSlot;
    const D3D12_RANGE readRange{ begin, begin + sizeof(uint64_t) * queryCount };
    void* mapped = nullptr;
    RHI_CHECK(m_readback->Map(0, &readRange, &mapped));
    std::array<uint64_t, kQueriesPerSlot> ticks{};
    std::memcpy(ticks.data(), static_cast<const uint8_t*>(mapped) + begin, sizeof(uint64_t) * queryCount);
    const D3D12_RANGE writeRange{ 0, 0 };
    m_readback->Unmap(0, &writeRange);

    // 보정은 kCalibrationIntervalMs마다 한다. 매 프레임 하면 호출 비용(약 3us)이 vsync를 끈 clear 프레임의 CPU 작업 시간에 몇 %로 들어간다.
    if (Clock::ToMilliseconds(Clock::Now() - m_qpcRef) >= kCalibrationIntervalMs)
    {
        Calibrate();
    }

    out.frameIndex = state.frameIndex;
    out.scopeCount = state.scopeCount;
    out.droppedScopes = state.droppedScopes;
    for (uint32_t scope = 0; scope < state.scopeCount; ++scope)
    {
        Scope& result = out.scopes[scope];
        result.name = state.names[scope];
        result.gpuBegin = ticks[scope * 2];
        result.gpuEnd = ticks[scope * 2 + 1];
        result.qpcBegin = GpuToQpc(result.gpuBegin);
        result.qpcEnd = GpuToQpc(result.gpuEnd);
        result.milliseconds = result.gpuEnd >= result.gpuBegin ? TicksToMilliseconds(result.gpuEnd - result.gpuBegin) : 0.0;
    }
    return true;
}

double RHI::GpuTimer::TicksToMilliseconds(uint64_t ticks) const
{
    return static_cast<double>(ticks) * 1000.0 / static_cast<double>(m_frequency);
}

void RHI::GpuTimer::Calibrate()
{
    // 호출이 오래 걸린 쌍은 두 시각이 같은 순간이 아닐 수 있다 (2026-11-16 release에서 비용 85us, 환산 오차 81us가 한 번 나왔다).
    // 비용이 한도 안인 쌍이 나올 때까지 몇 번 다시 부르고, 끝까지 안 되면 가장 싼 쌍을 쓴다 (결정 0010).
    const int64_t costLimit = Clock::Frequency() * kCalibrationCostLimitUs / 1000000;
    uint64_t gpu = 0;
    uint64_t cpu = 0;
    int64_t cost = INT64_MAX;
    for (uint32_t attempt = 0; attempt < kCalibrationAttempts; ++attempt)
    {
        const int64_t start = Clock::Now();
        uint64_t attemptGpu = 0;
        uint64_t attemptCpu = 0;
        RHI_CHECK(m_queue->GetClockCalibration(&attemptGpu, &attemptCpu));
        const int64_t attemptCost = Clock::Now() - start;
        if (attemptCost < cost)
        {
            gpu = attemptGpu;
            cpu = attemptCpu;
            cost = attemptCost;
        }
        if (attemptCost <= costLimit)
        {
            break;
        }
        ++m_calibrationStats.retries;
    }

    if (m_gpuRef != 0)
    {
        const int64_t stepError = GpuToQpc(gpu) - static_cast<int64_t>(cpu);
        m_calibrationStats.stepErrorTicksMaxAbs = std::max(m_calibrationStats.stepErrorTicksMaxAbs, std::abs(stepError));
    }
    m_gpuRef = gpu;
    m_qpcRef = static_cast<int64_t>(cpu);

    ++m_calibrationStats.calls;
    m_calibrationStats.costTicksSum += cost;
    m_calibrationStats.costTicksMax = std::max(m_calibrationStats.costTicksMax, cost);
    if (m_firstGpuRef != 0)
    {
        // 처음 보정값만으로 지금의 GPU 시각을 QPC로 바꾸면 얼마나 어긋나는지. 보정 주기를 정하는 근거다.
        const double predicted = static_cast<double>(m_firstQpcRef)
            + static_cast<double>(static_cast<int64_t>(gpu - m_firstGpuRef)) * static_cast<double>(Clock::Frequency()) / static_cast<double>(m_frequency);
        m_calibrationStats.driftTicks = std::llround(predicted) - m_qpcRef;
        m_calibrationStats.elapsedTicks = m_qpcRef - m_firstQpcRef;
    }
}

int64_t RHI::GpuTimer::GpuToQpc(uint64_t gpuTicks) const
{
    // GPU 시각은 보정 시점보다 앞일 수 있으므로 부호 있는 차이로 바꾼다.
    const int64_t delta = static_cast<int64_t>(gpuTicks - m_gpuRef);
    return m_qpcRef + std::llround(static_cast<double>(delta) * static_cast<double>(Clock::Frequency()) / static_cast<double>(m_frequency));
}
