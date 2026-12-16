// Renderer의 통계와 로그: GPU 결과 모으기, 프레임 기록·표시 시각·상태 꺼내기, 구간 통계 로그(fif, 업로드 링, 지연 삭제,
// 디스크립터, 그래프, transient, RT, 시각 보정) (결정 0048). 로그 형식은 도구와 문서가 파싱하므로 바꾸지 않는다.

#include "Renderer/Renderer.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "RenderGraph/BarrierBaseline.h"
#include "Renderer/DenoiseMath.h"

#include <algorithm>
#include <format>
#include <string>

namespace
{
    void Accumulate(RHI::DeferredReleaseQueue::Stats& total, const RHI::DeferredReleaseQueue::Stats& section)
    {
        total.released += section.released;
        total.destroyed += section.destroyed;
        total.descriptorRanges += section.descriptorRanges;
        total.descriptors += section.descriptors;
        total.peakPending = std::max(total.peakPending, section.peakPending);
        total.peakPendingBytes = std::max(total.peakPendingBytes, section.peakPendingBytes);
        for (uint32_t i = 0; i < RHI::DeferredReleaseQueue::Stats::kLagBuckets; ++i)
        {
            total.frameLag[i] += section.frameLag[i];
        }
        total.destroyedByFlush += section.destroyedByFlush;
        total.violations += section.violations;
        total.retireCalls += section.retireCalls;
        total.retireTicks += section.retireTicks;
    }
}

void Renderer::CollectGpuResults(uint32_t slot)
{
    if (!m_gpuTimer->HasPending(slot))
    {
        return;
    }
    const uint64_t frameIndex = m_gpuTimer->PendingFrameIndex(slot);
    FrameTiming& timing = TimingFor(frameIndex);
    bool& pending = m_timingPending[frameIndex % kTimingRingSize];
    if (!pending || timing.frameIndex != frameIndex)
    {
        // 기록 링이 GPU 결과보다 먼저 덮였다. kTimingRingSize가 fif 상한 + 1보다 크면 일어나지 않는다.
        Log::Warning("Frame timing for frame {} is missing, dropping its GPU result", frameIndex);
        RHI::GpuTimer::FrameResult discarded;
        m_gpuTimer->Collect(slot, discarded);
        return;
    }
    m_gpuTimer->Collect(slot, timing.gpu);
    timing.collectQpc = Clock::Now();
    pending = false;
    m_completed.push_back(timing);
}

void Renderer::CollectAllGpuResults()
{
    if (!m_gpuTimer)
    {
        return; // Initialize가 GpuTimer 앞에서 실패했다.
    }
    std::array<uint32_t, RHI::GpuTimer::kMaxSlots> slots{};
    uint32_t count = 0;
    for (uint32_t slot = 0; slot < RHI::GpuTimer::kMaxSlots; ++slot)
    {
        if (m_gpuTimer->HasPending(slot))
        {
            slots[count++] = slot;
        }
    }
    std::sort(slots.begin(), slots.begin() + count, [this](uint32_t a, uint32_t b)
    {
        return m_gpuTimer->PendingFrameIndex(a) < m_gpuTimer->PendingFrameIndex(b);
    });
    for (uint32_t i = 0; i < count; ++i)
    {
        CollectGpuResults(slots[i]);
    }
}

void Renderer::TakeCompletedFrames(std::vector<FrameTiming>& out)
{
    THREAD_CHECK(m_owner, "Renderer::TakeCompletedFrames");
    out.clear();
    std::swap(out, m_completed);
}

void Renderer::TakeDisplaySamples(std::vector<DisplaySample>& out)
{
    THREAD_CHECK(m_owner, "Renderer::TakeDisplaySamples");
    out.clear();
    std::swap(out, m_displaySamples);
}

RenderStatus Renderer::GetStatus() const
{
    THREAD_CHECK(m_owner, "Renderer::GetStatus");
    RenderStatus status;
    status.frameIndex = m_frameIndex;
    status.framesInFlight = m_framesInFlight;
    status.vsync = m_vsync;
    status.proxies = m_proxies.Count();
    status.uploadRing = GetUploadRingStatus();
    status.descriptors = GetDescriptorStats();
    return status;
}

UploadRingStatus Renderer::GetUploadRingStatus() const
{
    UploadRingStatus status;
    if (m_uploadRing)
    {
        status.stats = m_uploadRing->GetStats();
        status.capacity = m_uploadRing->Capacity();
        status.inUseBytes = m_uploadRing->InUseBytes();
    }
    return status;
}

RHI::DescriptorHeap::Stats Renderer::GetDescriptorStats() const
{
    return m_bindlessHeap ? m_bindlessHeap->GetStats() : RHI::DescriptorHeap::Stats{};
}

ResourceSnapshot Renderer::GetResourceSnapshot() const
{
    THREAD_CHECK(m_owner, "Renderer::GetResourceSnapshot");
    ResourceSnapshot snapshot;
    if (m_allocator)
    {
        snapshot.memory = m_allocator->GetMemoryStats();
    }
    snapshot.descriptors = GetDescriptorStats();
    if (m_releaseQueue)
    {
        snapshot.releasePending = m_releaseQueue->PendingCount();
        snapshot.releasePendingBytes = m_releaseQueue->PendingBytes();
    }
    return snapshot;
}

void Renderer::LogFifStats() const
{
    if (m_stats.frames == 0)
    {
        return;
    }
    const auto average = [](int64_t ticks, uint64_t count)
    {
        return count > 0 ? Clock::ToMilliseconds(ticks) / static_cast<double>(count) : 0.0;
    };
    // 참고값. 평균이고 프레임 시간은 BeginFrame 사이 간격이다. 측정 규칙(중앙값, p95)은 --measure의 CSV가 따른다.
    const double queuedAverage = m_stats.queuedSamples > 0
        ? static_cast<double>(m_stats.queuedSum) / static_cast<double>(m_stats.queuedSamples) : -1.0;
    Log::Info("Frames in flight {} stats: frames {}, avg frame interval {:.3f} ms, avg latency wait {:.3f} ms, avg fence wait {:.3f} ms, "
        "queued presents after wait avg {:.2f} max {} ({} samples)",
        m_framesInFlight, m_stats.frames,
        average(m_stats.intervalTicks, m_stats.intervals),
        average(m_stats.latencyWaitTicks, m_stats.waits),
        average(m_stats.fenceWaitTicks, m_stats.waits),
        queuedAverage, m_stats.queuedMax, m_stats.queuedSamples);
}

void Renderer::LogUploadRingStats() const
{
    if (!m_uploadRing || m_uploadRing->GetStats().commits == 0)
    {
        return;
    }
    // 바이트는 정렬 패딩과 끝에서 버린 영역을 포함한다. 프레임마다 Commit 한 번이므로 commits = 프레임 수다.
    const RHI::UploadRing::Stats& stats = m_uploadRing->GetStats();
    const uint64_t capacity = m_uploadRing->Capacity();
    Log::Info("Upload ring (frames in flight {}): frames {}, bytes per frame avg {:.0f} max {}, peak in use {} bytes ({:.3f}% of {:.2f} MiB), "
        "wraps {}, stalls {} ({:.3f} ms)",
        m_framesInFlight, stats.commits,
        static_cast<double>(stats.committedBytes) / static_cast<double>(stats.commits), stats.maxCommitBytes,
        stats.peakInUseBytes, 100.0 * static_cast<double>(stats.peakInUseBytes) / static_cast<double>(capacity), static_cast<double>(capacity) / (1024.0 * 1024.0),
        stats.wraps, stats.stalls, Clock::ToMilliseconds(stats.stallTicks));
}

void Renderer::LogReleaseStats(const char* reason)
{
    THREAD_CHECK(m_owner, "Renderer::LogReleaseStats");
    if (!m_releaseQueue)
    {
        return;
    }
    const RHI::DeferredReleaseQueue::Stats& stats = m_releaseQueue->GetStats();
    if (stats.released != 0 || stats.destroyed != 0)
    {
        // frame lag k: Commit한 프레임에서 k프레임 뒤의 BeginFrame에서 파괴했다. 마지막 칸은 그 이상.
        Log::Info("Deferred release ({}, frames in flight {}): released {}, destroyed {} (descriptor ranges {}, descriptors {}), "
            "frame lag 0:{} 1:{} 2:{} 3:{} 4+:{}, destroyed at flush {}, peak pending {} ({:.1f} KiB), violations {}, "
            "retire avg {:.3f} us over {} calls",
            reason, m_framesInFlight, stats.released, stats.destroyed, stats.descriptorRanges, stats.descriptors,
            stats.frameLag[0], stats.frameLag[1], stats.frameLag[2], stats.frameLag[3], stats.frameLag[4],
            stats.destroyedByFlush, stats.peakPending, static_cast<double>(stats.peakPendingBytes) / 1024.0, stats.violations,
            stats.retireCalls > 0 ? Clock::ToMilliseconds(stats.retireTicks) * 1000.0 / static_cast<double>(stats.retireCalls) : 0.0,
            stats.retireCalls);
    }
    if (m_releaseTestInterval != 0)
    {
        // 같은 SRV 인덱스가 다시 발급될 때, 그 인덱스를 마지막으로 쓴 프레임의 펜스가 완료되어 있었는지.
        // 이른 재발급은 GPU가 읽는 중인 디스크립터를 덮어쓴다는 뜻이므로 지연 삭제 위반으로 센다.
        Log::Info("Deferred release test: bindless SRV indices reused {} times, {} before the GPU finished with them",
            m_releaseTestIndexReuses, m_releaseTestEarlyReuses);
        if (m_releaseTestEarlyReuses != 0)
        {
            Log::Error("Deferred release test: {} descriptor indices were reissued before the GPU finished with them", m_releaseTestEarlyReuses);
        }
        m_releaseStatsTotal.violations += m_releaseTestEarlyReuses;
        m_releaseTestIndexReuses = 0;
        m_releaseTestEarlyReuses = 0;
    }
    Accumulate(m_releaseStatsTotal, stats);
    m_releaseQueue->ResetStats();
}

void Renderer::LogDescriptorStats(const char* label) const
{
    if (m_bindlessHeap)
    {
        m_bindlessHeap->LogStats(label);
    }
}

void Renderer::LogCalibrationStats() const
{
    const RHI::GpuTimer::CalibrationStats& stats = m_gpuTimer->Calibration();
    if (stats.calls == 0)
    {
        return;
    }
    const double elapsedSeconds = Clock::ToMilliseconds(stats.elapsedTicks) / 1000.0;
    const double driftUs = Clock::ToMilliseconds(stats.driftTicks) * 1000.0;
    Log::Info("GPU clock calibration (every {} ms): {} calls, {} retries over {} us, avg cost {:.2f} us, max {:.2f} us, "
        "max error between calibrations {:.2f} us, drift from first calibration {:.2f} us after {:.2f} s ({:.3f} ppm)",
        RHI::GpuTimer::kCalibrationIntervalMs, stats.calls, stats.retries, RHI::GpuTimer::kCalibrationCostLimitUs,
        Clock::ToMilliseconds(stats.costTicksSum) * 1000.0 / static_cast<double>(stats.calls),
        Clock::ToMilliseconds(stats.costTicksMax) * 1000.0,
        Clock::ToMilliseconds(stats.stepErrorTicksMaxAbs) * 1000.0,
        driftUs, elapsedSeconds,
        elapsedSeconds > 0.0 ? driftUs / elapsedSeconds : 0.0);
}

void Renderer::LogGraphShape(uint64_t frameIndex)
{
    // 패스 이름과 배리어 수가 바뀐 프레임에만 남긴다 (첫 프레임, 캡처 프레임, UI를 켜고 끈 프레임 등).
    constexpr uint32_t kMaxShapeLogs = 16;
    uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](uint64_t value)
    {
        hash = (hash ^ value) * 1099511628211ull;
    };
    for (const RG::PassHandle pass : m_graph.ExecutionOrder())
    {
        for (const char ch : m_graph.Pass(pass).name)
        {
            mix(static_cast<uint8_t>(ch));
        }
        mix(0x100);
    }
    mix(m_graph.Stats().barriers);
    mix(m_graph.Stats().barrierBatches);
    mix(m_graph.Stats().discards);
    if (hash == m_graphShapeHash)
    {
        return;
    }
    m_graphShapeHash = hash;
    if (m_graphShapeLogs >= kMaxShapeLogs)
    {
        return;
    }
    ++m_graphShapeLogs;
    std::string passes;
    for (const RG::PassHandle pass : m_graph.ExecutionOrder())
    {
        const auto barriers = m_graph.PassBarriers(pass);
        std::format_to(std::back_inserter(passes), "{}{}", passes.empty() ? "" : ", ", m_graph.Pass(pass).name);
        if (!barriers.empty())
        {
            std::format_to(std::back_inserter(passes), " [{} barriers]", barriers.size());
        }
    }
    const RG::CompileStats& stats = m_graph.Stats();
    std::string barriers;
    for (const RG::BarrierRecord& barrier : m_graph.Barriers())
    {
        const std::string_view resource = m_graph.Resource(barrier.resource).name;
        if (barrier.type == RG::BarrierType::Uav)
        {
            std::format_to(std::back_inserter(barriers), "{}{} UAV", barriers.empty() ? "" : "; ", resource);
        }
        else if (barrier.type == RG::BarrierType::Aliasing)
        {
            std::format_to(std::back_inserter(barriers), "{}{} ALIASING (before {})", barriers.empty() ? "" : "; ", resource,
                barrier.aliasBefore.IsValid() ? m_graph.Resource(barrier.aliasBefore).name : std::string_view("NULL"));
        }
        else
        {
            std::format_to(std::back_inserter(barriers), "{}{} {} -> {}", barriers.empty() ? "" : "; ", resource,
                RG::ResourceStateToString(barrier.before), RG::ResourceStateToString(barrier.after));
        }
    }
    // 비교 기준: 패스마다 COMMON(쉬는 상태)을 오가는 단순 수동 방식의 수 (M4-4 측정, BarrierBaseline.h).
    const RG::NaiveBarrierCount naive = RG::CountNaiveBarriers(m_graph);
    Log::Info("Render graph (frame {}): {} passes ({} culled): {}, final [{} barriers] | barriers {} in {} calls "
        "(UAV {}, aliasing {}, implicit promotions {}, decays {}), discards {}, deactivations {}, naive per-pass baseline {} in {} calls: {}",
        frameIndex, stats.passes, stats.culledPasses, passes, m_graph.FinalBarriers().size(), stats.barriers, stats.barrierBatches,
        stats.uavBarriers, stats.aliasingBarriers, stats.implicitPromotions, stats.implicitDecays, stats.discards, stats.deactivations,
        naive.barriers, naive.calls, barriers.empty() ? "none" : barriers);
}

void Renderer::LogGraphStats() const
{
    if (m_graphStats.frames == 0)
    {
        return;
    }
    const double frames = static_cast<double>(m_graphStats.frames);
    // 참고값(평균). 측정 규칙(중앙값, p95)은 --measure CSV의 barrier_calls, barriers, graph_*_ms 열이 따른다.
    Log::Info("Render graph (frames in flight {}): frames {}, passes per frame avg {:.2f}, barriers per frame avg {:.3f} max {}, "
        "ResourceBarrier calls per frame avg {:.3f} max {}, declare avg {:.2f} us, compile avg {:.2f} us, execute avg {:.2f} us "
        "(execute includes recording the passes)",
        m_framesInFlight, m_graphStats.frames, static_cast<double>(m_graphStats.passes) / frames,
        static_cast<double>(m_graphStats.barriers) / frames, m_graphStats.barriersMax,
        static_cast<double>(m_graphStats.barrierCalls) / frames, m_graphStats.barrierCallsMax,
        Clock::ToMilliseconds(m_graphStats.declareTicks) * 1000.0 / frames,
        Clock::ToMilliseconds(m_graphStats.compileTicks) * 1000.0 / frames,
        Clock::ToMilliseconds(m_graphStats.executeTicks) * 1000.0 / frames);
    constexpr double kMiB = 1024.0 * 1024.0;
    Log::Info("Render graph transients (frames in flight {}): per frame avg {:.2f} resources, aliasing barriers {:.3f}, discards {:.3f}, "
        "cache hits {} misses {}, heap max {:.2f} MiB, used max {:.2f} MiB, without aliasing max {:.2f} MiB",
        m_framesInFlight, static_cast<double>(m_graphStats.transients) / frames, static_cast<double>(m_graphStats.aliasingBarriers) / frames,
        static_cast<double>(m_graphStats.discards) / frames, m_graphStats.cacheHits, m_graphStats.cacheMisses,
        static_cast<double>(m_graphStats.heapBytesMax) / kMiB, static_cast<double>(m_graphStats.requiredBytesMax) / kMiB,
        static_cast<double>(m_graphStats.unaliasedBytesMax) / kMiB);
}

void Renderer::LogTransientLayout(uint64_t frameIndex)
{
    // 배치가 바뀐 프레임(첫 프레임, 크기 변경 뒤, 그래프 모양이 바뀐 때)에만. 세 배치 방식의 크기를 함께 남긴다 (결정 0028 근거).
    constexpr uint32_t kMaxLayoutLogs = 16;
    if (m_transientLayoutLogs >= kMaxLayoutLogs)
    {
        return;
    }
    ++m_transientLayoutLogs;
    constexpr double kMiB = 1024.0 * 1024.0;
    const RG::TransientStats& stats = m_graph.Stats().transients;
    std::string resources;
    for (const RG::ResourceInfo& resource : m_graph.Resources())
    {
        if (resource.realized)
        {
            std::format_to(std::back_inserter(resources), "{}{} @{:.2f}+{:.2f} MiB", resources.empty() ? "" : ", ", resource.name,
                static_cast<double>(resource.memoryOffset) / kMiB, static_cast<double>(resource.memorySize) / kMiB);
        }
    }
    Log::Info("Render graph transients (frame {}): {} resources ({} share memory), heap {:.2f} MiB (used {:.2f}), placement "
        "size-descending {:.2f} / execution-order {:.2f} / no aliasing {:.2f} MiB, created {}, cache hits {}, heap creates {}: {}",
        frameIndex, stats.resources, stats.aliasedResources, static_cast<double>(stats.heapBytes) / kMiB,
        static_cast<double>(stats.requiredBytes) / kMiB,
        static_cast<double>(m_transientAllocator.PlacementBytes(RG::PlacementPolicy::SizeDescending)) / kMiB,
        static_cast<double>(m_transientAllocator.PlacementBytes(RG::PlacementPolicy::ExecutionOrder)) / kMiB,
        static_cast<double>(m_transientAllocator.PlacementBytes(RG::PlacementPolicy::NoAliasing)) / kMiB, stats.cacheMisses,
        stats.cacheHits, stats.heapCreates, resources.empty() ? "none" : resources);
}

void Renderer::LogTransientStats(const char* label) const
{
    if (!m_transientBackend)
    {
        return;
    }
    const TransientBackend::Stats& backend = m_transientBackend->GetStats();
    Log::Info("Render graph transient memory ({}): heap {:.2f} MiB, cached resources {}, created {} (live {}), heap creates {} "
        "({:.3f} ms), resource + view creates {:.3f} ms total (views {:.3f} ms), RTV live {}, DSV live {}",
        label, static_cast<double>(m_transientAllocator.HeapBytes()) / (1024.0 * 1024.0), m_transientAllocator.CachedResources(),
        backend.resourceCreates, m_transientBackend->LiveResources(), backend.heapCreates, Clock::ToMilliseconds(backend.heapCreateTicks),
        Clock::ToMilliseconds(backend.resourceCreateTicks), Clock::ToMilliseconds(backend.viewCreateTicks), m_rtvHeap ? m_rtvHeap->GetStats().allocator.live : 0,
        m_dsvHeap ? m_dsvHeap->GetStats().allocator.live : 0);
}

void Renderer::LogRayTracingStats() const
{
    // RT 섀도우 대체 (M6-3): TLAS를 한 번도 만들지 못한 실행(BLAS 없음)에도 남긴다.
    if (m_rtShadowFallbackFrames > 0)
    {
        Log::Info("RT shadows: {} frames drawn with cascaded shadow maps because there was no TLAS", m_rtShadowFallbackFrames);
    }
    if (m_rtReflectionFallbackFrames > 0)
    {
        Log::Info("RT reflections: {} frames drawn without reflections because there was no TLAS", m_rtReflectionFallbackFrames);
    }
    if (m_denoiseFrames > 0)
    {
        using DenoiseMath::ResetReason;
        const auto count = [this](ResetReason reason) { return m_denoiseResets[static_cast<size_t>(reason)]; };
        Log::Info("RT reflection denoise: {} frames, history resets: created {}, not written {}, camera cut {}, settings changed {}",
            m_denoiseFrames, count(ResetReason::Created), count(ResetReason::NotWritten), count(ResetReason::CameraCut),
            count(ResetReason::SettingsChanged));
    }
    if (!m_rtScene)
    {
        return;
    }
    const RayTracingScene::Stats& stats = m_rtScene->GetStats();
    if (stats.frames == 0)
    {
        return;
    }
    const uint64_t gathers = stats.builds + stats.updates;
    Log::Info("TLAS stats: {} frames (build {}, update {}, skip {}), reallocations {}, max instances {}, capacity {}, result {:.1f} KiB, "
        "scratch {:.1f} KiB, instance upload {:.1f} KiB/frame, gather + upload CPU {:.4f} ms per build/update",
        stats.frames, stats.builds, stats.updates, stats.skips, stats.reallocations, stats.maxInstances, stats.lastCapacity,
        static_cast<double>(stats.lastTlasBytes) / 1024.0, static_cast<double>(stats.lastScratchBytes) / 1024.0,
        gathers != 0 ? static_cast<double>(stats.instanceDescBytes) / 1024.0 / static_cast<double>(gathers) : 0.0,
        gathers != 0 ? Clock::ToMilliseconds(stats.gatherTicks) / static_cast<double>(gathers) : 0.0);
    if (stats.maxDynamicInstances > 0)
    {
        // 동적 인스턴스 (M9-5, 결정 0064, 0065): 큐브 BLAS를 같이 쓰는 인스턴스. 숨긴 것(크기 없음)은 마스크 0으로 들어간다.
        Log::Info("TLAS dynamic instances: max {}, hidden (mask 0) {} instance-gathers over {} builds/updates",
            stats.maxDynamicInstances, stats.hiddenInstances, gathers);
    }
    if (stats.maxSkinnedInstances > 0)
    {
        // 스킨드 인스턴스 (M10-3, 결정 0075): 프록시마다 자기 BLAS로 큐브 뒤 동적 번호에 들어간다. 숨긴 수는 위 줄에 같이 센다.
        Log::Info("TLAS skinned instances: max {}", stats.maxSkinnedInstances);
    }
}

void Renderer::LogSkinnedBlasStats() const
{
    const SkinnedBlas::Stats& stats = m_skinnedBlas.GetStats();
    if (stats.frames == 0)
    {
        return;
    }
    Log::Info("Skinned BLAS stats: {} frames, builds {}, refits {}, skips {}, layouts {}, reallocations {}, max BLAS {}, {} triangles, "
        "result {:.1f} KiB, scratch {:.1f} KiB (buffers {:.1f} + {:.1f} KiB), prepare CPU {:.4f} ms/frame (settings {}, interval {}, {})",
        stats.frames, stats.builds, stats.updates, stats.skips, stats.layouts, stats.reallocations, stats.maxBlases, stats.triangles,
        static_cast<double>(stats.resultBytes) / 1024.0, static_cast<double>(stats.scratchBytes) / 1024.0,
        static_cast<double>(stats.resultCapacity) / 1024.0, static_cast<double>(stats.scratchCapacity) / 1024.0,
        Clock::ToMilliseconds(stats.prepareTicks) / static_cast<double>(stats.frames),
        RayTracing::DeformingBlasUpdateName(m_features.rayTracing.skinnedBlas.update), m_features.rayTracing.skinnedBlas.rebuildInterval,
        RayTracing::BlasBuildPreferenceName(m_features.rayTracing.skinnedBlas.preference));
}
