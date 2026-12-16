// Renderer의 프레임 시작: 프레임 표시(MarkFrame), 슬롯과 present 자리 대기(BeginFrame), 명령 묶음 실행(ExecuteCommands)
// (결정 0048). M9-2에서 RendererFrame.cpp가 30 KB를 넘어 본문을 고치지 않고 이 세 함수를 옮겼다. 프레임 기록·제출·present
// (RenderFrame)는 RendererFrame.cpp.

#include "Renderer/Renderer.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "RHI/PixEvents.h"

#include <algorithm>

namespace
{

    // frame latency waitable을 기다리는 최대 시간. 정상이면 한 프레임(수 ms) 안에 풀린다.
    // 넘기면 present와 대기의 짝이 어긋난 것이므로 경고를 남기고 진행한다 (멈춰 있지 않게).
    constexpr uint32_t kFrameLatencyTimeoutMs = 1000;
}

void Renderer::MarkFrame(uint32_t flag)
{
    if (m_frameBegun)
    {
        TimingFor(m_frameIndex).flags |= flag;
    }
    else
    {
        m_nextFrameFlags |= flag;
    }
}

void Renderer::BeginFrame()
{
    if (!IsInitialized())
    {
        return; // Shutdown 명령 뒤 (렌더 스레드가 다음 묶음을 기다리기 전에 부른다)
    }
    THREAD_CHECK(m_owner, "Renderer::BeginFrame");
    if (m_frameBegun)
    {
        return;
    }
    m_frameBegun = true;

    const int64_t frameStart = Clock::Now();
    if (m_stats.lastFrameStart != 0)
    {
        m_stats.intervalTicks += frameStart - m_stats.lastFrameStart;
        ++m_stats.intervals;
    }
    m_stats.lastFrameStart = frameStart;

    // 직전 프레임의 CPU 프레임 간격은 이 시각에서 끝난다. 직전 프레임 기록을 이미 내놓았으면(fif 변경 뒤) 건드리지 않는다.
    if (m_frameIndex > 0)
    {
        const uint64_t previous = m_frameIndex - 1;
        FrameTiming& previousTiming = TimingFor(previous);
        if (m_timingPending[previous % kTimingRingSize] && previousTiming.frameIndex == previous && previousTiming.nextStartQpc == 0)
        {
            previousTiming.nextStartQpc = frameStart;
        }
    }

    FrameTiming& timing = TimingFor(m_frameIndex);
    timing = {};
    timing.frameIndex = m_frameIndex;
    timing.framesInFlight = m_framesInFlight;
    timing.flags = m_nextFrameFlags;
    timing.width = m_swapChain->Width();
    timing.height = m_swapChain->Height();
    timing.startQpc = frameStart;
    m_nextFrameFlags = 0;

    {
        PROFILE_SCOPE("Wait for frame latency");
        PIX_CPU_SCOPE(RHI::PixColor::Wait, "Wait for frame latency");
        if (!m_swapChain->WaitForFrameLatency(kFrameLatencyTimeoutMs))
        {
            Log::Warning("Frame latency waitable timed out after {} ms (frame {})", kFrameLatencyTimeoutMs, m_frameIndex);
        }
    }
    const int64_t afterLatencyWait = Clock::Now();

    const uint32_t slot = static_cast<uint32_t>(m_frameIndex % m_framesInFlight);
    {
        PROFILE_SCOPE("Wait for slot fence");
        PIX_CPU_SCOPE(RHI::PixColor::Wait, "Wait for slot %u fence %llu", slot, m_slotFenceValues[slot]);
        m_directQueue->WaitForValue(m_slotFenceValues[slot]);
    }
    const int64_t afterFenceWait = Clock::Now();

    timing.latencyWaitTicks = afterLatencyWait - frameStart;
    timing.fenceWaitTicks = afterFenceWait - afterLatencyWait;
    ++m_stats.waits;
    m_stats.latencyWaitTicks += timing.latencyWaitTicks;
    m_stats.fenceWaitTicks += timing.fenceWaitTicks;

    // 슬롯의 GPU 작업이 끝났으므로 그 슬롯이 fif 프레임 전에 남긴 timestamp를 읽을 수 있다.
    {
        PROFILE_SCOPE("Collect GPU timestamps");
        CollectGpuResults(slot);
    }

    // 업로드 링도 같은 자리에서 회수한다. 슬롯 펜스 값 이하는 끝났고, 큐의 완료 값이 더 앞서 있으면 그만큼 더 돌려받는다 (결정 0008).
    const uint64_t completed = m_directQueue->CompletedValue();
    m_uploadRing->Retire(completed);
    // 지연 삭제 큐도 같은 값으로 회수한다 (결정 0015).
    m_releaseQueue->Retire(completed, m_frameIndex);

    const RHI::SwapChain::Statistics presentStats = m_swapChain->GetStatistics();
    const int32_t queued = presentStats.valid ? presentStats.QueuedPresents() : -1;
    if (queued >= 0)
    {
        ++m_stats.queuedSamples;
        m_stats.queuedSum += static_cast<uint64_t>(queued);
        m_stats.queuedMax = std::max(m_stats.queuedMax, queued);
    }
    // 마지막으로 화면에 나간 present의 vblank 시각. 통계는 vblank마다 갱신되므로 한 vblank에 present가 여러 번 나가면
    // 그중 마지막 것만 잡힌다 (결정 0010).
    // 그 present가 나간 vblank에서 통계를 읽었을 때만 표시 시각을 안다. 같은 vblank 안에서 여러 번 읽으면 한 번만 남긴다.
    const uint64_t displayedId = (static_cast<uint64_t>(m_swapChainGeneration) << 32) | presentStats.presentCount;
    if (presentStats.HasDisplayTime() && displayedId != m_lastDisplaySampleId)
    {
        m_lastDisplaySampleId = displayedId;
        m_displaySamples.push_back({ displayedId, presentStats.syncQpc });
    }
    // 대기를 뺀 BeginFrame의 일 (GPU 결과 읽기, 회수, 통계). 이 프레임의 렌더 작업 시간에 넣는다 (fif 변경 뒤 다시 부르면 더한다).
    m_beginFrameWorkTicks += (Clock::Now() - frameStart) - timing.latencyWaitTicks - timing.fenceWaitTicks;
}

void Renderer::ExecuteCommands(RenderCommandQueue& queue, int64_t idleTicks)
{
    // 렌더 쪽 진입점. 소유 스레드(단일: 메인, 분리: 렌더 스레드)에서만 불린다 (결정 0023).
    THREAD_CHECK(m_owner, "Renderer::ExecuteCommands");
    PROFILE_SCOPE("Execute render commands");
    m_frameIdleTicks += idleTicks;
    const int64_t batchStart = Clock::Now();
    m_commandBatchStart = batchStart;
    m_commandBatchCommands = queue.GetStats().commands;
    m_commandBatchBytes = queue.GetStats().bytes;
    m_renderFrameEnd = 0;
    queue.Execute(*this);
    // 이 묶음에서 RenderFrame 뒤에 실행한 것(보통 없다)과 RenderFrame이 없던 묶음(flush)은 다음 프레임의 렌더 작업에 넣는다.
    const int64_t end = Clock::Now();
    m_frameExecuteTicks += end - (m_renderFrameEnd != 0 ? m_renderFrameEnd : batchStart);
    m_commandBatchStart = 0;
}
