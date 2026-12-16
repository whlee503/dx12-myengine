#include "App/StatsPanel.h"

#include "Core/Clock.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>

namespace
{
    constexpr const char* kMetricNames[] = {
        "CPU frame interval",
        "CPU work",
        "  waitable wait",
        "  fence wait",
        "  Present() call",
        "Game thread work",
        "  game wait (render side)",
        "Render thread work",
        "  render idle (game side)",
        "GPU Frame",
        "    outside passes",
        "Input -> GPU done",
    };

    float Ms(int64_t ticks)
    {
        return static_cast<float>(Clock::ToMilliseconds(ticks));
    }

    void FormatBytes(char* out, size_t size, uint64_t bytes)
    {
        if (bytes >= 1024ull * 1024ull)
        {
            snprintf(out, size, "%.2f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        }
        else if (bytes >= 1024ull)
        {
            snprintf(out, size, "%.1f KiB", static_cast<double>(bytes) / 1024.0);
        }
        else
        {
            snprintf(out, size, "%llu B", static_cast<unsigned long long>(bytes));
        }
    }
}

static_assert(std::size(kMetricNames) == 12);

StatsPanel::StatsPanel()
{
    m_scratch.reserve(kHistoryFrames);
    m_last.fill(-1.0f);
}

void StatsPanel::Add(const FrameTiming& timing)
{
    // --measure와 같이 fif 변경, 크기 변경 프레임과 결과가 없는 프레임은 뺀다.
    if (timing.flags != 0 || timing.nextStartQpc == 0 || !timing.HasGpu())
    {
        ++m_excluded;
        return;
    }

    std::array<float, kMetricCount> values{};
    values[kCpuInterval] = Ms(timing.nextStartQpc - timing.startQpc);
    values[kCpuWork] = Ms(timing.nextStartQpc - timing.startQpc - timing.latencyWaitTicks - timing.fenceWaitTicks);
    values[kLatencyWait] = Ms(timing.latencyWaitTicks);
    values[kFenceWait] = Ms(timing.fenceWaitTicks);
    values[kPresent] = Ms(timing.presentTicks);
    // 단일 스레드 모드는 한 스레드가 게임 쪽과 렌더 쪽을 차례로 하고, 렌더 유휴는 0이다 (결정 0023).
    values[kGameWork] = Ms(timing.gameWorkTicks);
    values[kGameWait] = Ms(timing.gameWaitTicks);
    values[kRenderWork] = Ms(timing.renderWorkTicks);
    values[kRenderIdle] = Ms(timing.renderIdleTicks);
    values[kGpuFrame] = static_cast<float>(timing.GpuFrame().milliseconds);
    const double outside = timing.GpuOutsideScopesMs();
    // 분해능(약 1 us) 때문에 패스 합이 Frame보다 조금 클 수 있다. 그때는 0으로 본다. 패스 구간이 없으면(-1) 비운다.
    values[kGpuOutside] = outside < -0.5 ? -1.0f : static_cast<float>(std::max(outside, 0.0));
    values[kInputLatency] = timing.HasInputLatency() ? Ms(timing.InputLatencyTicks()) : -1.0f;

    for (uint32_t metric = 0; metric < kMetricCount; ++metric)
    {
        m_history[metric][m_next] = values[metric];
        m_last[metric] = values[metric];
    }

    // 패스 구간. 이 프레임에 없는 구간은 이 칸이 비어 있다(음수).
    for (const std::unique_ptr<ScopeTrack>& track : m_scopes)
    {
        track->history[m_next] = -1.0f;
        track->last = -1.0f;
    }
    size_t previous = SIZE_MAX;
    for (uint32_t i = 1; i < timing.gpu.scopeCount; ++i)
    {
        const RHI::GpuTimer::Scope& scope = timing.gpu.scopes[i];
        m_labelScratch = scope.name != nullptr ? scope.name : "?";
        if (const uint32_t occurrence = timing.GpuScopeOccurrence(i); occurrence > 1)
        {
            m_labelScratch += '#';
            m_labelScratch += std::to_string(occurrence);
        }
        previous = FindOrInsertScope(m_labelScratch, previous);
        ScopeTrack& track = *m_scopes[previous];
        track.history[m_next] = static_cast<float>(scope.milliseconds);
        track.last = track.history[m_next];
    }
    m_droppedScopes += timing.gpu.droppedScopes;

    m_next = (m_next + 1) % kHistoryFrames;
    m_count = std::min(m_count + 1, kHistoryFrames);
}

size_t StatsPanel::FindOrInsertScope(const std::string& label, size_t after)
{
    for (size_t i = 0; i < m_scopes.size(); ++i)
    {
        if (m_scopes[i]->label == label)
        {
            return i;
        }
    }
    auto track = std::make_unique<ScopeTrack>();
    track->label = label;
    track->history.fill(-1.0f);
    const size_t position = after == SIZE_MAX ? 0 : after + 1;
    m_scopes.insert(m_scopes.begin() + static_cast<std::ptrdiff_t>(position), std::move(track));
    return position;
}

void StatsPanel::Refresh()
{
    // 창(최근 kHistoryFrames) 안에 한 번도 나오지 않은 구간은 지운다.
    for (size_t i = 0; i < m_scopes.size();)
    {
        ScopeTrack& track = *m_scopes[i];
        m_scratch.clear();
        for (uint32_t f = 0; f < m_count; ++f)
        {
            if (track.history[f] >= 0.0f)
            {
                m_scratch.push_back(track.history[f]);
            }
        }
        if (m_scratch.empty())
        {
            m_scopes.erase(m_scopes.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        track.summary.samples = static_cast<uint32_t>(m_scratch.size());
        track.summary.percentiles = ComputePercentiles(m_scratch);
        ++i;
    }

    for (uint32_t metric = 0; metric < kMetricCount; ++metric)
    {
        m_scratch.clear();
        for (uint32_t i = 0; i < m_count; ++i)
        {
            const float value = m_history[metric][i];
            if (value >= 0.0f)
            {
                m_scratch.push_back(value);
            }
        }
        m_summary[metric].samples = static_cast<uint32_t>(m_scratch.size());
        m_summary[metric].percentiles = ComputePercentiles(m_scratch);
    }

    // 그래프는 오래된 것부터.
    const uint32_t first = m_count < kHistoryFrames ? 0 : m_next;
    for (uint32_t i = 0; i < m_count; ++i)
    {
        const uint32_t index = (first + i) % kHistoryFrames;
        m_plotInterval[i] = m_history[kCpuInterval][index];
        m_plotLatency[i] = std::max(m_history[kInputLatency][index], 0.0f);
    }
}

void StatsPanel::DrawRow(const char* label, float last, const Summary& summary)
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    if (last >= 0.0f)
    {
        ImGui::Text("%8.4f", last);
    }
    else
    {
        ImGui::TextUnformatted("       -");
    }
    ImGui::TableNextColumn();
    if (summary.samples > 0)
    {
        ImGui::Text("%8.4f", summary.percentiles.median);
        ImGui::TableNextColumn();
        ImGui::Text("%8.4f", summary.percentiles.p95);
        ImGui::TableNextColumn();
        ImGui::Text("%8.4f", summary.percentiles.mean);
    }
    else
    {
        ImGui::TextUnformatted("       -");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("       -");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("       -");
    }
}

void StatsPanel::Draw(const Status& status, Controls& controls)
{
    const int64_t now = Clock::Now();
    if (m_lastRefreshQpc == 0 || Clock::ToMilliseconds(now - m_lastRefreshQpc) >= kRefreshMs)
    {
        Refresh();
        m_lastRefreshQpc = now;
    }

    ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.88f);
    if (!ImGui::Begin("Frame stats (F1 hides)", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::End();
        return;
    }

    ImGui::Text("%s | %ux%u | vsync %s | frame %llu", status.build, status.width, status.height, status.vsync ? "on" : "off",
        static_cast<unsigned long long>(status.frameIndex));
    if (status.renderThread)
    {
        ImGui::Text("Render thread on, game lead %u (render side values lag a frame or two)", status.gameLead);
    }
    else
    {
        ImGui::TextUnformatted("Render thread off (single thread)");
    }

    ImGui::TextUnformatted("Frames in flight");
    for (uint32_t fif = 1; fif <= Renderer::kMaxFramesInFlight; ++fif)
    {
        ImGui::SameLine();
        char label[8];
        snprintf(label, sizeof(label), "%u", fif);
        if (ImGui::RadioButton(label, status.framesInFlight == fif) && status.framesInFlight != fif)
        {
            controls.requestedFif = fif;
        }
    }

    ImGui::SeparatorText("Frame times (ms)");
    ImGui::Text("last %u frames, refreshed every %.0f ms, excluded %llu", m_count, kRefreshMs, static_cast<unsigned long long>(m_excluded));
    if (ImGui::BeginTable("stats", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
    {
        ImGui::TableSetupColumn("");
        ImGui::TableSetupColumn("last");
        ImGui::TableSetupColumn("median");
        ImGui::TableSetupColumn("p95");
        ImGui::TableSetupColumn("mean");
        ImGui::TableHeadersRow();
        for (uint32_t metric = 0; metric < kMetricCount; ++metric)
        {
            DrawRow(kMetricNames[metric], m_last[metric], m_summary[metric]);
            if (metric == kGpuFrame) // 패스 구간 줄은 GPU Frame 바로 아래
            {
                for (const std::unique_ptr<ScopeTrack>& track : m_scopes)
                {
                    char label[96];
                    snprintf(label, sizeof(label), "  GPU %s", track->label.c_str());
                    DrawRow(label, track->last, track->summary);
                }
            }
        }
        ImGui::EndTable();
    }
    // GPU timestamp 분해능은 약 1 us다 (결정 0006). 그보다 짧은 패스는 중앙값이 분해능 단위로 끊기므로 평균을 본다 (결정 0035).
    ImGui::TextDisabled("GPU timestamp resolution ~0.001 ms: read mean for passes near it");
    if (m_droppedScopes > 0)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "GPU scopes dropped (over %u per frame): %llu", RHI::GpuTimer::kMaxScopes,
            static_cast<unsigned long long>(m_droppedScopes));
    }
    if (m_count > 1)
    {
        ImGui::PlotLines("##interval", m_plotInterval.data(), static_cast<int>(m_count), 0, "CPU frame interval", 0.0f, FLT_MAX, ImVec2(0.0f, 28.0f * ImGui::GetStyle().FontScaleDpi));
        ImGui::PlotLines("##latency", m_plotLatency.data(), static_cast<int>(m_count), 0, "Input -> GPU done", 0.0f, FLT_MAX, ImVec2(0.0f, 28.0f * ImGui::GetStyle().FontScaleDpi));
    }

    ImGui::SeparatorText("Upload ring");
    {
        const UploadRingStatus& ring = status.uploadRing;
        char inUse[32], capacity[32], peak[32];
        FormatBytes(inUse, sizeof(inUse), ring.inUseBytes);
        FormatBytes(capacity, sizeof(capacity), ring.capacity);
        FormatBytes(peak, sizeof(peak), ring.stats.peakInUseBytes);
        const double perFrame = ring.stats.commits > 0 ? static_cast<double>(ring.stats.committedBytes) / static_cast<double>(ring.stats.commits) : 0.0;
        ImGui::Text("in use %s / %s, peak %s", inUse, capacity, peak);
        ImGui::Text("per frame avg %.0f B, max %llu B", perFrame, static_cast<unsigned long long>(ring.stats.maxCommitBytes));
        ImGui::Text("wraps %llu, stalls %llu (%.3f ms)", static_cast<unsigned long long>(ring.stats.wraps),
            static_cast<unsigned long long>(ring.stats.stalls), Clock::ToMilliseconds(ring.stats.stallTicks));
    }

    ImGui::SeparatorText("Bindless descriptors");
    {
        const RHI::DescriptorHeap::Stats& descriptors = status.descriptors;
        ImGui::Text("live %u, peak %u, high water %u / %u", descriptors.allocator.live, descriptors.allocator.peakLive,
            descriptors.allocator.highWater, descriptors.allocator.capacity);
        ImGui::Text("pending release %u (peak %u)", descriptors.pendingRelease, descriptors.peakPendingRelease);
    }

    if (ImGui::CollapsingHeader("Load", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawLoad(controls);
    }

    ImGui::End();

    DrawFeatures(controls);
}

void StatsPanel::DrawLoad(Controls& controls)
{
    LoadSettings& load = controls.load;
    ImGui::SetNextItemWidth(200.0f);
    ImGui::SliderFloat("CPU load (ms)", &load.cpuLoadMs, 0.0f, 30.0f, "%.2f");
    int objects = static_cast<int>(load.objects);
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::SliderInt("Objects", &objects, 1, 200000, "%d", ImGuiSliderFlags_Logarithmic))
    {
        load.objects = static_cast<uint32_t>(std::max(objects, 1));
    }
    int drawMode = load.drawMode == MeshDrawMode::Instanced ? 0 : 1;
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::Combo("Draw mode", &drawMode, "instanced\0per-object\0"))
    {
        load.drawMode = drawMode == 0 ? MeshDrawMode::Instanced : MeshDrawMode::DrawPerObject;
    }
    int iterations = static_cast<int>(load.pixelShaderIterations);
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::SliderInt("PS iterations", &iterations, 0, 2000000, "%d", ImGuiSliderFlags_Logarithmic))
    {
        load.pixelShaderIterations = static_cast<uint32_t>(std::max(iterations, 0));
    }
    ImGui::TextUnformatted("Preset");
    for (uint32_t preset = 0; preset < static_cast<uint32_t>(LoadPreset::Count); ++preset)
    {
        ImGui::SameLine();
        if (ImGui::Button(LoadPresetName(static_cast<LoadPreset>(preset))))
        {
            load = LoadPresetSettings(static_cast<LoadPreset>(preset));
        }
    }
    ImGui::Checkbox("Highlight (C)", &controls.highlight);
}

void StatsPanel::DrawFeatures(Controls& controls)
{
    // 통계 창과 따로, 화면 오른쪽 위 (F1로 함께 숨는다).
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - 10.0f, 10.0f), ImGuiCond_FirstUseEver, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.88f);
    if (!ImGui::Begin("Render features", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::End();
        return;
    }
    RenderFeatures& f = controls.features;
    const RenderFeatures& applied = controls.applied;
    const bool deferred = applied.renderPath == RenderPath::Deferred && controls.sceneLoaded;
    if (!deferred)
    {
        ImGui::TextDisabled("Deferred features apply to a glTF scene on the deferred path");
    }
    // 처리 단계 (결정 0041): [C] 상수만, [G] 다음 프레임 그래프 모양, [P] PSO를 다시 만든다.
    ImGui::TextDisabled("[C] constants  [G] graph shape  [P] pipelines (no GPU wait)");

    ImGui::SeparatorText("TAA");
    ImGui::Checkbox("TAA [G]", &f.taa.enabled);
    ImGui::BeginDisabled(!applied.taa.enabled);
    int jitter = f.taa.jitterSamples == 0 ? 0 : f.taa.jitterSamples == 8 ? 1 : 2;
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Jitter [C]", &jitter, "off\0Halton 8\0Halton 16\0"))
    {
        f.taa.jitterSamples = jitter == 0 ? 0u : jitter == 1 ? 8u : 16u;
    }
    int clamp = static_cast<int>(f.taa.clamp);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Clamp [C]", &clamp, "none\0RGB min/max\0YCoCg variance clip\0"))
    {
        f.taa.clamp = static_cast<TaaClamp>(clamp);
    }
    int filter = static_cast<int>(f.taa.historyFilter);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("History filter [C]", &filter, "bilinear\0Catmull-Rom\0"))
    {
        f.taa.historyFilter = static_cast<TaaHistoryFilter>(filter);
    }
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Blend [C]", &f.taa.blend, 0.01f, 1.0f, "%.3f", ImGuiSliderFlags_Logarithmic);
    ImGui::Checkbox("Dilate motion [C]", &f.taa.dilate);
    ImGui::Checkbox("Luma-weighted blend [C]", &f.taa.lumaWeight);
    ImGui::Checkbox("Reconstruction filter [C]", &f.taa.reconstruction);
    ImGui::EndDisabled();
    int motion = f.motionVectors == MotionVectorMode::GBuffer ? 1 : 0;
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Motion vectors [P]", &motion, "depth reprojection\0G-buffer target\0"))
    {
        f.motionVectors = motion == 1 ? MotionVectorMode::GBuffer : MotionVectorMode::Depth;
    }

    ImGui::SeparatorText("Shadows");
    ImGui::Checkbox("Shadows [P]", &f.shadows.enabled);
    ImGui::BeginDisabled(!applied.shadows.enabled);
    int pcf = f.shadows.filter == ShadowFilter::Hardware2x2 ? 0 : f.shadows.filter == ShadowFilter::Pcf3x3 ? 1 : 2;
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("PCF [P]", &pcf, "1 (2x2 HW)\0" "3x3\0" "5x5\0"))
    {
        f.shadows.filter = pcf == 0 ? ShadowFilter::Hardware2x2 : pcf == 1 ? ShadowFilter::Pcf3x3 : ShadowFilter::Pcf5x5;
    }
    // RT 섀도우 (M6-3, 결정 0045). TLAS가 없으면(BLAS 없이 올린 씬) 렌더러가 CSM으로 그린다.
    int method = static_cast<int>(f.shadows.method);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Method [P]", &method, "cascaded shadow maps\0ray traced\0"))
    {
        f.shadows.method = static_cast<ShadowMethod>(method);
    }
    ImGui::BeginDisabled(!UsesRayTracedShadows(applied));
    int rtPass = static_cast<int>(f.shadows.rt.pass);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("RT pass [P]", &rtPass, "mask pass\0inline in lighting\0"))
    {
        f.shadows.rt.pass = static_cast<RtShadowPass>(rtPass);
    }
    ImGui::Checkbox("RT alpha test [C]", &f.shadows.rt.alphaTest);
    int cull = static_cast<int>(f.shadows.rt.cull);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("RT cull [C]", &cull, "none\0back facing\0front facing\0"))
    {
        f.shadows.rt.cull = static_cast<RtShadowCull>(cull);
    }
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Sun half angle [C]", &f.shadows.rt.coneAngleDegrees, 0.0f, 2.0f, "%.2f deg");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("RT normal offset [C]", &f.shadows.rt.normalOffsetPixels, 0.0f, 8.0f, "%.2f px");
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    ImGui::SeparatorText("Output");
    int hdr = static_cast<int>(f.hdrFormat);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("HDR format [P]", &hdr, "RGBA16F\0R11G11B10F\0"))
    {
        f.hdrFormat = static_cast<HdrFormat>(hdr);
    }
    int view = static_cast<int>(f.debugView);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Debug view [C/G]", &view,
        "none\0base color\0normal\0metallic\0roughness\0occlusion\0depth\0cascade\0shadow\0diffuse\0specular\0motion\0RT geometry\0"
        "RT reflection\0"))
    {
        f.debugView = static_cast<DebugView>(view);
    }
    if (f.debugView != applied.debugView)
    {
        ImGui::TextDisabled("(cascade and shadow views need shadows on, reflection view needs RT reflections)");
    }
    if (f.taa.enabled && !applied.taa.enabled && applied.debugView != DebugView::None)
    {
        ImGui::TextDisabled("(TAA is not used with this debug view)");
    }

    ImGui::SeparatorText("Render graph");
    ImGui::Checkbox("Split barriers [G]", &f.splitBarriers);

    // M6-2 (결정 0043). BLAS는 씬 로드 옵션(--rt-blas)이라 여기서 켜지 않는다. BLAS가 없으면 TLAS 없이 그린다.
    ImGui::SeparatorText("Ray tracing");
    ImGui::Checkbox("TLAS [G]", &f.rayTracing.tlas);
    int update = static_cast<int>(f.rayTracing.update);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("TLAS update [C]", &update, "auto\0rebuild\0refit\0"))
    {
        f.rayTracing.update = static_cast<RayTracing::TlasUpdateMode>(update);
    }

    // RT 반사 (M6-4, 결정 0046). BLAS가 없으면 렌더러가 반사 없이 그린다.
    ImGui::SeparatorText("Reflections");
    int reflections = static_cast<int>(f.reflections.method);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Reflections [G]", &reflections, "off (ambient)\0ray traced\0"))
    {
        f.reflections.method = static_cast<ReflectionMethod>(reflections);
    }
    ImGui::BeginDisabled(!UsesRayTracedReflections(applied));
    int resolution = static_cast<int>(f.reflections.resolution);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Resolution [G]", &resolution, "full\0half\0"))
    {
        f.reflections.resolution = static_cast<RtReflectionResolution>(resolution);
    }
    int composite = static_cast<int>(f.reflections.composite);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Composite [P]", &composite, "pass after lighting\0in lighting\0"))
    {
        f.reflections.composite = static_cast<RtReflectionComposite>(composite);
    }
    int sampling = static_cast<int>(f.reflections.sampling);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Sampling [C]", &sampling, "mirror\0GGX 1 spp\0"))
    {
        f.reflections.sampling = static_cast<RtReflectionSampling>(sampling);
    }
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Max roughness [C]", &f.reflections.maxRoughness, 0.0f, 1.01f, "%.2f");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Roughness fade [C]", &f.reflections.roughnessFade, 0.0f, 0.5f, "%.2f");
    int mip = static_cast<int>(f.reflections.mip);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Hit texture mip [C]", &mip, "0\0ray cone\0"))
    {
        f.reflections.mip = static_cast<RtReflectionMip>(mip);
    }
    ImGui::Checkbox("Hit shadows [C]", &f.reflections.hitShadows);
    ImGui::Checkbox("Reflection alpha test [C]", &f.reflections.alphaTest);
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Reflection normal offset [C]", &f.reflections.normalOffsetPixels, 0.0f, 8.0f, "%.2f px");
    int materialOverride = static_cast<int>(f.reflections.materialOverride);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Override [C]", &materialOverride, "none\0floor\0all\0"))
    {
        f.reflections.materialOverride = static_cast<RtReflectionOverride>(materialOverride);
    }
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Override roughness [C]", &f.reflections.overrideRoughness, 0.0f, 1.0f, "%.2f");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Override metallic [C]", &f.reflections.overrideMetallic, 0.0f, 1.0f, "%.2f");

    // 반사 디노이즈 (M6-5, 결정 0047). auto는 GGX면 full, mirror면 off.
    int denoise = static_cast<int>(f.reflections.denoise.mode);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Denoise [G]", &denoise, "auto\0off\0temporal\0temporal + spatial\0"))
    {
        f.reflections.denoise.mode = static_cast<RtDenoiseMode>(denoise);
    }
    ImGui::BeginDisabled(!UsesReflectionDenoise(applied));
    int reprojection = static_cast<int>(f.reflections.denoise.reprojection);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Reprojection [C]", &reprojection, "surface motion\0hit distance\0"))
    {
        f.reflections.denoise.reprojection = static_cast<RtDenoiseReprojection>(reprojection);
    }
    int history = static_cast<int>(f.reflections.denoise.history);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("History [G]", &history, "pair (ping-pong)\0copy pass\0"))
    {
        f.reflections.denoise.history = static_cast<RtDenoiseHistory>(history);
    }
    int historyFrames = static_cast<int>(f.reflections.denoise.maxHistoryFrames);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::SliderInt("History frames [C]", &historyFrames, 1, 64))
    {
        f.reflections.denoise.maxHistoryFrames = static_cast<uint32_t>(std::clamp(historyFrames, 1, 64));
    }
    ImGui::Checkbox("History clamp [C]", &f.reflections.denoise.clamp);
    int spatialPasses = static_cast<int>(f.reflections.denoise.spatialPasses);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::SliderInt("Spatial passes [G]", &spatialPasses, 1, 4))
    {
        f.reflections.denoise.spatialPasses = static_cast<uint32_t>(std::clamp(spatialPasses, 1, 4));
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    ImGui::End();
}
