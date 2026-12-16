// Renderer의 실행 중 설정 변경: 크기(Resize), frames-in-flight(SetFramesInFlight), 렌더링 기능(SetRenderFeatures) (결정 0048).

#include "Renderer/Renderer.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Renderer/RendererInternal.h"

#include <algorithm>
#include <memory>

namespace RendererInternal
{
    void LogRtReflectionSettings(const RenderFeatures& features)
    {
        const ReflectionSettings& r = features.reflections;
        Log::Info("RT reflections: {} (resolution {}, sampling {}, max roughness {:.2f}, fade {:.2f}, mip {}, hit shadows {}, alpha test {}, "
            "composite {}, normal offset {:.2f} px, override {} (roughness {:.2f}, metallic {:.2f})). Frames without a TLAS have no reflections",
            UsesRayTracedReflections(features) ? "on" : "off", RtReflectionResolutionName(r.resolution), RtReflectionSamplingName(r.sampling),
            r.maxRoughness, r.roughnessFade, RtReflectionMipName(r.mip), r.hitShadows ? "on" : "off", r.alphaTest ? "on" : "off",
            RtReflectionCompositeName(r.composite), r.normalOffsetPixels, RtReflectionOverrideName(r.materialOverride), r.overrideRoughness,
            r.overrideMetallic);
        const RtDenoiseSettings& d = r.denoise;
        Log::Info("RT reflection denoise: {} -> {} (reprojection {}, history {}, max history {} frames, clamp {}, spatial passes {})",
            RtDenoiseModeName(d.mode), RtDenoiseModeName(ResolveRtDenoiseMode(r)), RtDenoiseReprojectionName(d.reprojection),
            RtDenoiseHistoryName(d.history), d.maxHistoryFrames, d.clamp ? "on" : "off", d.spatialPasses);
    }
}

using RendererInternal::LogRtReflectionSettings;

void Renderer::Resize(uint32_t width, uint32_t height)
{
    THREAD_CHECK(m_owner, "Renderer::Resize");
    if (width == m_swapChain->Width() && height == m_swapChain->Height())
    {
        return;
    }
    const int64_t start = Clock::Now();
    // 모든 슬롯의 GPU 작업(back buffer 참조 포함)을 기다린 뒤 다시 만든다.
    m_directQueue->Flush();
    m_swapChain->Resize(width, height);
    // 깊이는 그래프 transient다 (M4-3). 크기가 바뀌면 그래프 desc만 바뀐다. 옛 크기의 transient 힙과 캐시(리소스, 뷰)를 놓아
    // 다음 프레임 그래프가 새 크기로 만들게 한다 (결정 0028). Flush 뒤라 GPU가 다 썼으므로 큐를 비워 바로 파괴한다 (결정 0015).
    const int64_t transientStart = Clock::Now();
    m_transientAllocator.Trim();
    // TAA history도 새 크기로 다시 만든다 (다음 TAA 프레임, 그 프레임은 history 없음. 결정 0040).
    m_history.Release();
    // 반사 디노이즈 history도 같다 (결정 0047).
    m_denoiseHistory.Release();
    m_releaseQueue->ReleaseAllAfterFlush();
    const int64_t transientTicks = Clock::Now() - transientStart;
    // 기다리는 동안 모든 슬롯이 끝났다. 슬롯 펜스 값은 그대로 둬도 되지만, 다음 대기가 바로 통과한다는 것을 분명히 한다.
    // GPU 결과는 슬롯 번호가 그대로이므로 평소처럼 다음 BeginFrame들이 읽는다.
    m_slotFenceValues.fill(0);
    MarkFrame(FrameTiming::kFlagResized);
    m_resizeGraphPending = true;
    m_resizeBackendStats = m_transientBackend->GetStats();
    Log::Info("Swapchain resized to {}x{} ({:.2f} ms, transient heap released {:.3f} ms; the next frame graph recreates it)", width,
        height, Clock::ToMilliseconds(Clock::Now() - start), Clock::ToMilliseconds(transientTicks));
}

void Renderer::SetFramesInFlight(uint32_t count)
{
    THREAD_CHECK(m_owner, "Renderer::SetFramesInFlight");
    count = std::clamp(count, 1u, kMaxFramesInFlight);
    if (count == m_framesInFlight)
    {
        return;
    }
    LogFifStats();
    LogUploadRingStats();
    LogGraphStats();
    LogTransientStats("frames in flight change");
    m_uploadRing->ResetStats();
    m_graphStats = {};

    const int64_t start = Clock::Now();
    const uint32_t width = m_swapChain->Width();
    const uint32_t height = m_swapChain->Height();
    // 큐 깊이(SetMaximumFrameLatency)를 바꾸면서 waitable의 남은 신호 수가 새 깊이와 맞도록 swapchain까지 새로 만든다 (결정 0004).
    ReleaseFrameResources();
    // 큐를 비운 뒤에 남긴다. 이 구간에 넣은 것이 모두 파괴된 상태다.
    LogReleaseStats("frames in flight change");
    LogDescriptorStats("frames in flight change");
    const uint32_t previous = m_framesInFlight;
    m_framesInFlight = count;
    if (!CreateFrameResources(width, height))
    {
        Log::Fatal("Failed to recreate frame resources for frames in flight {}", count);
    }
    // 다음 BeginFrame이 같은 프레임 번호로 다시 시작한다. 그 프레임이 새 swapchain의 첫 프레임이다.
    MarkFrame(FrameTiming::kFlagFifChanged);
    Log::Info("Frames in flight: {} -> {} ({:.2f} ms)", previous, count, Clock::ToMilliseconds(Clock::Now() - start));
}

void Renderer::SetRenderFeatures(const RenderFeatures& requested)
{
    THREAD_CHECK(m_owner, "Renderer::SetRenderFeatures");
    RenderFeatures features = requested;
    NormalizeRenderFeatures(features);
    if (UsesRayTracedShadows(features) && !m_device->IsRayQuerySupported())
    {
        features.shadows.method = ShadowMethod::Cascaded; // 시작 때 경고를 남겼다
    }
    if (UsesRayTracedReflections(features) && !m_device->IsRayQuerySupported())
    {
        features.reflections.method = ReflectionMethod::Off;
    }
    const RenderFeatureChange change = ClassifyRenderFeatureChange(m_features, features);
    if (change == RenderFeatureChange::None)
    {
        return;
    }
    const int64_t start = Clock::Now();
    if (change == RenderFeatureChange::Pipelines)
    {
        // 새 PSO를 먼저 만든다. 실패하면 옛 설정 그대로 둔다. 옛 PSO는 앞 프레임 리스트가 GPU에서 쓰고 있을 수 있으므로
        // 지연 삭제 큐로 넘긴다 (다음 Commit의 펜스 값, 결정 0015). GPU를 기다리지 않는다.
        auto deferred = std::make_unique<DeferredPasses>();
        auto temporal = std::make_unique<TemporalPasses>();
        if (!deferred->Initialize(m_device->Native(), m_meshPass->RootSignature(), features, RHI::SwapChain::kRtvFormat, kDepthFormat)
            || !temporal->Initialize(m_device->Native(), deferred->HdrFormat(), RHI::SwapChain::kRtvFormat))
        {
            Log::Error("Render features: failed to create pipelines, keeping the previous settings");
            deferred->ReleaseTo(*m_releaseQueue);
            temporal->ReleaseTo(*m_releaseQueue);
            return;
        }
        m_deferred->ReleaseTo(*m_releaseQueue);
        m_temporal->ReleaseTo(*m_releaseQueue);
        m_deferred = std::move(deferred);
        m_temporal = std::move(temporal);
    }
    // split barrier는 다음 Compile부터 (결정 0036). HDR 포맷이 바뀌면 TAA history는 다음 TAA 프레임의 Prepare가 다시 만든다.
    m_graph.SetSplitBarriers(features.splitBarriers);
    // 반사나 디노이즈 설정이 바뀌면 그 뒤 첫 디노이즈 프레임은 history를 읽지 않는다 (결정 0047). 다른 기능의 변경은 반사 값을 바꾸지 않는다.
    if (!(m_features.reflections == features.reflections))
    {
        m_denoiseSettingsChanged = true;
    }
    m_features = features;
    m_rtShadowFallbackLogged = false;
    m_rtReflectionFallbackLogged = false;
    MarkFrame(FrameTiming::kFlagFeaturesChanged);
    const TaaSettings& taa = features.taa;
    Log::Info("Render features changed at frame {} ({}, {:.3f} ms): path {}, layout {}, HDR {}, lighting {}, debug view {}, "
        "shadows {} ({}, filter {}, {} x {}, RT pass {}, alpha test {}, cull {}, cone {:.2f}), motion vectors {}, "
        "TAA {} (jitter {}, clamp {}, filter {}, blend {:.3f}, dilate {}), split barriers {}", m_frameIndex,
        RenderFeatureChangeName(change), Clock::ToMilliseconds(Clock::Now() - start),
        RenderPathName(features.renderPath), GBufferLayoutName(features.gbufferLayout), HdrFormatName(features.hdrFormat),
        LightingPassTypeName(features.lightingPass), DebugViewName(features.debugView), features.shadows.enabled ? "on" : "off",
        ShadowMethodName(features.shadows.method), ShadowFilterName(features.shadows.filter), features.shadows.cascadeCount,
        features.shadows.mapSize, RtShadowPassName(features.shadows.rt.pass), features.shadows.rt.alphaTest ? "on" : "off",
        RtShadowCullName(features.shadows.rt.cull), features.shadows.rt.coneAngleDegrees,
        MotionVectorModeName(features.motionVectors), taa.enabled ? "on" : "off", taa.jitterSamples, TaaClampName(taa.clamp),
        TaaHistoryFilterName(taa.historyFilter), taa.blend, taa.dilate ? "on" : "off", features.splitBarriers ? "on" : "off");
    LogRtReflectionSettings(features);
}
