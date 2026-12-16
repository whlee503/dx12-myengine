#include "Renderer/RenderThread.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/ThreadCheck.h"

#include <imgui.h>

#include <algorithm>
#include <cassert>

const char* GameLeadWaitName(GameLeadWait wait)
{
    return wait == GameLeadWait::Begun ? "begun" : "finished";
}

RenderThread::RenderThread(Renderer& renderer)
    : m_renderer(renderer)
    , m_commands(m_queues[0])
{
}

RenderThread::~RenderThread()
{
    Stop();
}

void RenderThread::Start(const RenderThreadDesc& desc)
{
    assert(!m_started);
    m_desc = desc;
    m_desc.gameLead = std::clamp(desc.gameLead, 1u, kMaxGameLead);
    m_queueCount = m_desc.gameLead + 1;
    m_gameFrameStart = Clock::Now();
    m_renderFrames.reserve(16);
    m_renderDisplay.reserve(16);
    m_mailFrames.reserve(16);
    m_mailDisplay.reserve(16);
    m_started = true;
    if (m_desc.threaded)
    {
        BatchHandoff::Callbacks callbacks;
        callbacks.threadStart = [this]
        {
            PROFILE_THREAD_NAME("Render");
            // 여기부터 렌더 쪽 객체는 이 스레드가 소유한다. 게임 스레드는 Start 뒤로 Renderer를 부르지 않는다.
            m_renderer.BindOwnerThread();
        };
        callbacks.beforeWait = [this]
        {
            // 다음 프레임의 슬롯과 present 자리를 먼저 기다린다 (결정 0004의 대기 위치를 렌더 스레드에서 지킨다).
            m_renderer.BeginFrame();
        };
        callbacks.execute = [this](uint64_t batch, int64_t idleTicks)
        {
            ExecuteBatch(batch, idleTicks);
        };
        m_handoff.Start(std::move(callbacks));
    }
    if (m_desc.threaded)
    {
        Log::Info("Render thread: on, game lead {}, lead wait {} (the game thread starts frame F+1 after the render thread finished frame F-{}{}), "
            "{} command queues", m_desc.gameLead, GameLeadWaitName(m_desc.leadWait), m_desc.gameLead,
            m_desc.leadWait == GameLeadWait::Begun ? " and began the next one" : "", m_queueCount);
    }
    else
    {
        Log::Info("Render thread: off (commands run on the main thread at the end of each game frame), {} command queues", m_queueCount);
    }
}

void RenderThread::Stop()
{
    if (!m_started)
    {
        return;
    }
    if (m_desc.threaded)
    {
        m_handoff.Stop();
        // join 뒤라 렌더 스레드의 쓰기가 모두 보인다. Shutdown 명령을 거치지 않고 끝났다면(오류 경로) 소멸자가 이 스레드에서
        // Renderer::Shutdown을 부르므로 소유를 돌려받는다.
        m_renderer.BindOwnerThread();
    }
    m_started = false;
}

void RenderThread::BeginGameFrame()
{
    if (!m_desc.threaded)
    {
        const int64_t start = Clock::Now();
        m_renderer.BeginFrame();
        m_gameWaitTicks += Clock::Now() - start;
    }
}

uint64_t RenderThread::SubmitFrame(FrameDesc frame)
{
    frame.frameIndex = m_nextFrameIndex++;
    frame.renderThread = m_desc.threaded;
    frame.gameLead = m_desc.threaded ? m_desc.gameLead : 0;
    frame.leadWaitBegun = m_desc.threaded && m_desc.leadWait == GameLeadWait::Begun;
    const int64_t now = Clock::Now();
    frame.gameStartQpc = m_gameFrameStart;
    frame.gameWaitTicks = m_gameWaitTicks;
    frame.gameWorkTicks = (now - m_gameFrameStart) - m_gameWaitTicks;
    m_commands.RenderFrame(frame);
    SubmitCurrentQueue();
    ++m_gameStats.frames;
    PROFILE_FRAME_MARK_NAMED("Game");

    // 다음 게임 프레임은 여기서 시작한다. 단일 모드는 위에서 이 프레임을 실행(기록, 제출, present)한 뒤다.
    m_gameFrameStart = Clock::Now();
    m_gameWaitTicks = 0;
    if (m_desc.threaded)
    {
        // 앞섬 제한: 렌더 스레드가 이 프레임 - gameLead까지 끝내야 다음 프레임을 시작한다 (묶음 수로 센다).
        // Begun이면 그다음 묶음의 BeginFrame까지 기다린다 (결정 0024). 시작 수 required+1은 끝낸 수 required 이상을 뜻한다.
        const uint64_t submitted = m_handoff.Submitted();
        const uint64_t required = submitted - std::min<uint64_t>(submitted, m_desc.gameLead);
        if (m_desc.leadWait == GameLeadWait::Begun)
        {
            PROFILE_SCOPE("Wait for render thread");
            m_gameWaitTicks += m_handoff.WaitUntilBegun(required + 1);
        }
        else
        {
            m_gameWaitTicks += WaitForBatches(required);
        }
    }
    UseQueue(m_desc.threaded ? m_handoff.Submitted() : m_submitted);
    return frame.frameIndex;
}

void RenderThread::Flush()
{
    PROFILE_SCOPE("Flush render commands");
    const int64_t start = Clock::Now();
    if (!m_commands.Queue().Empty())
    {
        SubmitCurrentQueue();
    }
    const uint64_t submitted = m_desc.threaded ? m_handoff.Submitted() : m_submitted;
    WaitForBatches(submitted);
    UseQueue(submitted);
    ++m_gameStats.flushes;
    // 단일 모드에서는 명령을 실행한 시간이다. 게임 쪽 작업에서 빼고 렌더 쪽을 기다린 시간으로 센다.
    m_gameWaitTicks += Clock::Now() - start;
}

const UiDrawSnapshot* RenderThread::CaptureUi(ImDrawData* drawData)
{
    if (drawData == nullptr)
    {
        return nullptr;
    }
    bool texturesPending = false;
    if (drawData->Textures != nullptr)
    {
        for (const ImTextureData* texture : *drawData->Textures)
        {
            texturesPending = texturesPending || texture->Status != ImTextureStatus_OK;
        }
    }
    if (texturesPending)
    {
        // 백엔드가 텍스처를 올리고 TexID를 정해야 그리기 데이터의 텍스처 참조를 풀 수 있다. 렌더 쪽이 처리하는 동안
        // 게임 쪽은 Flush에서 기다리므로 ImGui 텍스처 목록을 두 스레드가 함께 건드리지 않는다.
        m_commands.UpdateUiTextures(drawData->Textures);
        Flush();
        ++m_gameStats.uiTextureFlushes;
    }
    const uint64_t submitted = m_desc.threaded ? m_handoff.Submitted() : m_submitted;
    UiDrawSnapshot& snapshot = m_uiSnapshots[submitted % m_queueCount];
    const int64_t captureStart = Clock::Now();
    snapshot.Capture(*drawData);
    m_gameStats.uiCaptureTicks += Clock::Now() - captureStart;
    m_gameStats.uiCaptureBytes += snapshot.CopiedBytes();
    ++m_gameStats.uiCaptures;
    return &snapshot;
}

void RenderThread::TakeCompletedFrames(std::vector<FrameTiming>& out)
{
    out.clear();
    std::scoped_lock lock(m_mailboxMutex);
    std::swap(out, m_mailFrames);
}

void RenderThread::TakeDisplaySamples(std::vector<DisplaySample>& out)
{
    out.clear();
    std::scoped_lock lock(m_mailboxMutex);
    std::swap(out, m_mailDisplay);
}

RenderStatus RenderThread::Status() const
{
    std::scoped_lock lock(m_mailboxMutex);
    return m_mailStatus;
}

RenderThread::Stats RenderThread::GetStats() const
{
    Stats stats = m_gameStats;
    if (m_desc.threaded)
    {
        const BatchHandoff::Stats handoff = m_handoff.GetStats();
        stats.batches = handoff.completed;
        stats.gameWaits = handoff.gameWaits;
        stats.gameWaitTicks = handoff.gameWaitTicks;
        stats.sentMessageWakeups = handoff.sentMessageWakeups;
        stats.renderIdleTicks = handoff.renderIdleTicks;
    }
    else
    {
        stats.batches = m_submitted;
    }
    stats.mailboxPublishes = m_mailboxPublishes;
    stats.mailboxPublishTicks = m_mailboxPublishTicks;
    return stats;
}

CommandArena::Stats RenderThread::QueueStats() const
{
    CommandArena::Stats total;
    for (uint32_t i = 0; i < m_queueCount; ++i)
    {
        const CommandArena::Stats& stats = m_queues[i].GetStats();
        total.executedBatches += stats.executedBatches;
        total.executedCommands += stats.executedCommands;
        total.peakBatchBytes = std::max(total.peakBatchBytes, stats.peakBatchBytes);
        total.peakBatchCommands = std::max(total.peakBatchCommands, stats.peakBatchCommands);
        total.blockAllocations += stats.blockAllocations;
        total.reservedBytes += stats.reservedBytes;
    }
    return total;
}

void RenderThread::LogStats() const
{
    const Stats stats = GetStats();
    Log::Info("Render thread ({}, game lead {}, lead wait {}): frames {}, batches {} (flushes {}, UI texture flushes {}), "
        "game waited for the render side {} times ({:.2f} ms total), sent messages handled while waiting {}, "
        "render idle {:.2f} ms total, mailbox publish avg {:.3f} us over {} batches, UI draw data copies {} (avg {:.1f} KiB, {:.2f} us)",
        m_desc.threaded ? "on" : "off", m_desc.threaded ? m_desc.gameLead : 0, m_desc.threaded ? GameLeadWaitName(m_desc.leadWait) : "none", stats.frames, stats.batches, stats.flushes,
        stats.uiTextureFlushes, stats.gameWaits, Clock::ToMilliseconds(stats.gameWaitTicks), stats.sentMessageWakeups,
        Clock::ToMilliseconds(stats.renderIdleTicks),
        stats.mailboxPublishes > 0 ? Clock::ToMilliseconds(stats.mailboxPublishTicks) * 1000.0 / static_cast<double>(stats.mailboxPublishes) : 0.0,
        stats.mailboxPublishes, stats.uiCaptures,
        stats.uiCaptures > 0 ? static_cast<double>(stats.uiCaptureBytes) / 1024.0 / static_cast<double>(stats.uiCaptures) : 0.0,
        stats.uiCaptures > 0 ? Clock::ToMilliseconds(stats.uiCaptureTicks) * 1000.0 / static_cast<double>(stats.uiCaptures) : 0.0);
}

void RenderThread::ExecuteBatch(uint64_t batch, int64_t idleTicks)
{
    PROFILE_SCOPE("Render batch");
    RenderCommandQueue& queue = m_queues[batch % m_queueCount];
    m_renderer.ExecuteCommands(queue, idleTicks);

    // 결과를 우편함에 넣는다. 렌더 쪽 목록은 Renderer와 바꿔치기하므로 한 번 커진 뒤로는 할당이 없다.
    const int64_t start = Clock::Now();
    m_renderer.TakeCompletedFrames(m_renderFrames);
    m_renderer.TakeDisplaySamples(m_renderDisplay);
    const bool hasStatus = m_renderer.IsInitialized();
    const RenderStatus status = hasStatus ? m_renderer.GetStatus() : RenderStatus{};
    {
        std::scoped_lock lock(m_mailboxMutex);
        m_mailFrames.insert(m_mailFrames.end(), m_renderFrames.begin(), m_renderFrames.end());
        m_mailDisplay.insert(m_mailDisplay.end(), m_renderDisplay.begin(), m_renderDisplay.end());
        if (hasStatus)
        {
            m_mailStatus = status;
        }
    }
    m_mailboxPublishTicks += Clock::Now() - start;
    ++m_mailboxPublishes;
}

void RenderThread::SubmitCurrentQueue()
{
    if (m_desc.threaded)
    {
        m_handoff.Submit();
    }
    else
    {
        ExecuteBatch(m_submitted, 0);
        ++m_submitted;
    }
}

int64_t RenderThread::WaitForBatches(uint64_t count)
{
    if (!m_desc.threaded)
    {
        return 0; // 단일 모드는 넘기는 자리에서 실행했다
    }
    PROFILE_SCOPE("Wait for render thread");
    return m_handoff.WaitUntilCompleted(count);
}

void RenderThread::UseQueue(uint64_t batch)
{
    RenderCommandQueue& queue = m_queues[batch % m_queueCount];
    // 이 큐를 쓰던 묶음은 앞섬 대기나 flush로 이미 끝났다.
    assert(queue.Empty());
    m_commands.SetQueue(queue);
}

RendererShutdownResult ShutdownRendering(RenderThread& renderThread)
{
    RenderCommands& commands = renderThread.Commands();
    RendererShutdownResult shutdown;
    commands.Shutdown(&shutdown);
    renderThread.Flush();
    renderThread.Stop();
    renderThread.LogStats();
    const CommandArena::Stats queueStats = renderThread.QueueStats();
    Log::Info("Render command queues ({}): {} batches, {} commands, peak batch {} commands / {:.1f} KiB, {} block allocations ({:.1f} KiB reserved), "
        "proxies alive on the game side {}",
        renderThread.QueueCount(), queueStats.executedBatches, queueStats.executedCommands, queueStats.peakBatchCommands,
        static_cast<double>(queueStats.peakBatchBytes) / 1024.0, queueStats.blockAllocations,
        static_cast<double>(queueStats.reservedBytes) / 1024.0, commands.LiveProxies());
    return shutdown;
}

int RenderingExitCode(const RendererShutdownResult& shutdown, bool debugLayer, bool benchFailed, bool checkFailed)
{
    const RHI::DebugLayer::Summary& summary = shutdown.validation;
    const uint64_t releaseViolations = shutdown.releaseTotal.violations;
    if (!shutdown.done)
    {
        Log::Error("Renderer shutdown command did not run");
    }
    Log::Info("Deferred release summary: released {}, destroyed {}, violations {}",
        shutdown.releaseTotal.released, shutdown.releaseTotal.destroyed, releaseViolations);
    const uint64_t threadViolations = ThreadCheck::Violations();
    if (ThreadCheck::kEnabled)
    {
        Log::Info("Thread ownership summary: {} checks, violations {}", ThreadCheck::Checks(), threadViolations);
    }
    if (benchFailed)
    {
        return 1;
    }
    if (debugLayer)
    {
        Log::Info("Validation summary: warnings {}, live objects {} (checked: {})",
            summary.warnings, summary.liveObjects, summary.liveObjectsChecked);
        if (!summary.IsClean())
        {
            return 2;
        }
    }
    if (releaseViolations != 0 || checkFailed || threadViolations != 0)
    {
        return 2;
    }
    return 0;
}
