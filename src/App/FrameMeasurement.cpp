#include "App/FrameMeasurement.h"

#include "App/Percentiles.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Text.h"

#include <algorithm>
#include <format>
#include <string>
#include <unordered_map>

namespace
{
    const char* PhaseName(uint8_t phase)
    {
        static constexpr const char* kNames[] = { "warmup", "sample", "excluded", "extra" };
        return kNames[phase];
    }

    double ScopeMs(const FrameTiming& timing, const char* name)
    {
        const RHI::GpuTimer::Scope* scope = timing.FindGpuScope(name);
        return scope != nullptr ? scope->milliseconds : -1.0;
    }

    // CSV 칸 하나. 쉼표, 따옴표, 줄바꿈이 있으면 따옴표로 감싼다 (패스 이름은 렌더러가 정하므로 미리 알 수 없다).
    void AppendCsvField(std::string& text, std::string_view field)
    {
        if (field.find_first_of(",\"\r\n") == std::string_view::npos)
        {
            text += field;
            return;
        }
        text += '"';
        for (const char c : field)
        {
            if (c == '"')
            {
                text += '"';
            }
            text += c;
        }
        text += '"';
    }

    void AppendOptionalMs(std::string& text, double ms)
    {
        if (ms >= 0.0)
        {
            std::format_to(std::back_inserter(text), "{:.4f},", ms);
        }
        else
        {
            text += ',';
        }
    }
}

std::filesystem::path FrameMeasurement::ScopesPathFor(const std::filesystem::path& path)
{
    std::filesystem::path result = path;
    result.replace_filename(path.stem().wstring() + L"_gpu_scopes" + path.extension().wstring());
    return result;
}

uint32_t FrameMeasurement::LabelFor(const char* name, uint32_t occurrence)
{
    const std::string_view base = name != nullptr ? std::string_view(name) : std::string_view("?");
    for (uint32_t i = 0; i < m_scopeLabels.size(); ++i)
    {
        // 처음 나온 순서로 찾는다. 이름 수는 패스 수 정도라 선형으로 충분하다.
        if (m_scopeOccurrences[i] == occurrence && m_scopeNames[i] == base)
        {
            return i;
        }
    }
    m_scopeNames.emplace_back(base);
    m_scopeOccurrences.push_back(occurrence);
    m_scopeLabels.push_back(occurrence == 1 ? std::string(base) : std::format("{}#{}", base, occurrence));
    return static_cast<uint32_t>(m_scopeLabels.size() - 1);
}

bool FrameMeasurement::Open(const std::filesystem::path& path)
{
    m_path = path;
    if (path.has_parent_path())
    {
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
    }
    m_file.open(path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!m_file.is_open())
    {
        Log::Error("Cannot open measurement file: {}", Text::ToUtf8(path.wstring()));
        return false;
    }
    m_rows.reserve(4096);
    m_scopes.reserve(4096 * 8);
    Log::Info("Measuring frame times: warmup {} frames, {} samples per section -> {}", kWarmupFrames, kSampleFrames, Text::ToUtf8(path.wstring()));
    return true;
}

void FrameMeasurement::SetConditions(uint64_t frameIndex, const Conditions& conditions)
{
    if (!m_conditions.empty() && m_conditions.back().first == frameIndex)
    {
        m_conditions.back().second = conditions;
        return;
    }
    if (!m_conditions.empty() && m_conditions.back().second == conditions)
    {
        return;
    }
    m_conditions.emplace_back(frameIndex, conditions);
}

const FrameMeasurement::Conditions& FrameMeasurement::ConditionsFor(uint64_t frameIndex)
{
    static const Conditions kDefault;
    if (m_conditions.empty() || frameIndex < m_conditions.front().first)
    {
        return kDefault;
    }
    while (m_conditionsCursor + 1 < m_conditions.size() && m_conditions[m_conditionsCursor + 1].first <= frameIndex)
    {
        ++m_conditionsCursor;
    }
    return m_conditions[m_conditionsCursor].second;
}

void FrameMeasurement::Add(const FrameTiming& timing)
{
    if (!IsOpen())
    {
        return;
    }

    Row row;
    row.frameIndex = timing.frameIndex;
    row.framesInFlight = timing.framesInFlight;
    row.width = timing.width;
    row.height = timing.height;
    row.flags = timing.flags;
    row.startQpc = timing.startQpc;
    row.inputQpc = timing.inputSampleQpc;
    row.submitQpc = timing.submitQpc;
    row.presentId = timing.presentId;
    row.conditions = ConditionsFor(timing.frameIndex);
    row.latencyWaitMs = Clock::ToMilliseconds(timing.latencyWaitTicks);
    row.fenceWaitMs = Clock::ToMilliseconds(timing.fenceWaitTicks);
    row.presentMs = Clock::ToMilliseconds(timing.presentTicks);
    row.commandEnqueueMs = Clock::ToMilliseconds(timing.commandEnqueueTicks);
    row.commandExecuteMs = Clock::ToMilliseconds(timing.commandExecuteTicks);
    row.commandCount = timing.commandCount;
    row.commandBytes = timing.commandBytes;
    row.renderThread = timing.renderThread;
    row.gameLead = timing.gameLead;
    row.leadWaitBegun = timing.leadWaitBegun;
    row.gameStartQpc = timing.gameStartQpc;
    row.gameWorkMs = Clock::ToMilliseconds(timing.gameWorkTicks);
    row.gameWaitMs = Clock::ToMilliseconds(timing.gameWaitTicks);
    row.renderWorkMs = Clock::ToMilliseconds(timing.renderWorkTicks);
    row.renderIdleMs = Clock::ToMilliseconds(timing.renderIdleTicks);
    row.barrierCalls = timing.barrierCalls;
    row.barriers = timing.barriers;
    row.graphDeclareMs = Clock::ToMilliseconds(timing.graphDeclareTicks);
    row.graphCompileMs = Clock::ToMilliseconds(timing.graphCompileTicks);
    row.graphExecuteMs = Clock::ToMilliseconds(timing.graphExecuteTicks);
    row.transients = timing.transients;
    row.transientHeapBytes = timing.transientHeapBytes;
    row.transientUnaliasedBytes = timing.transientUnaliasedBytes;
    row.transientCacheHits = timing.transientCacheHits;
    row.transientCacheMisses = timing.transientCacheMisses;
    row.aliasingBarriers = timing.aliasingBarriers;
    row.transientDiscards = timing.transientDiscards;
    row.hasInterval = timing.nextStartQpc != 0;
    if (row.hasInterval)
    {
        row.intervalMs = Clock::ToMilliseconds(timing.nextStartQpc - timing.startQpc);
        // CPU 작업 = 간격 - 슬롯과 present 자리 대기 - 게임 쪽 묶음 대기 (결정 0006, M3-2에서 마지막 항을 더했다. 단일 모드는 0).
        // 단일 모드는 한 스레드의 게임 + 렌더 작업, 렌더 스레드 모드는 렌더 스레드의 작업이다 (결정 0023).
        row.workMs = Clock::ToMilliseconds(timing.nextStartQpc - timing.startQpc - timing.latencyWaitTicks - timing.fenceWaitTicks
            - timing.renderIdleTicks);
    }
    row.hasGpu = timing.HasGpu();
    if (row.hasGpu)
    {
        const RHI::GpuTimer::Scope& frame = timing.GpuFrame();
        row.gpuFrameMs = frame.milliseconds;
        row.gpuBeginQpc = frame.qpcBegin;
        row.gpuEndQpc = frame.qpcEnd;
        row.gpuClearMs = ScopeMs(timing, "Clear");
        row.gpuMeshMs = ScopeMs(timing, "Mesh");
        row.gpuUiMs = ScopeMs(timing, "UI");
        row.orderViolation = frame.qpcBegin < timing.submitQpc || frame.qpcEnd > timing.collectQpc;
        row.gpuOutsideMs = timing.GpuOutsideScopesMs();
    }
    // GPU 구간 전부 ("Frame" 포함). 긴 형식 파일과 구간별 로그가 쓴다.
    row.gpuScopes = timing.gpu.scopeCount;
    row.gpuScopesDropped = timing.gpu.droppedScopes;
    row.scopeBegin = m_scopes.size();
    for (uint32_t i = 0; i < timing.gpu.scopeCount; ++i)
    {
        const RHI::GpuTimer::Scope& scope = timing.gpu.scopes[i];
        ScopeSample sample;
        sample.occurrence = timing.GpuScopeOccurrence(i);
        sample.label = LabelFor(scope.name, sample.occurrence);
        sample.index = i;
        sample.ms = scope.milliseconds;
        sample.beginQpc = scope.qpcBegin;
        sample.endQpc = scope.qpcEnd;
        m_scopes.push_back(sample);
    }
    row.hasLatency = timing.HasInputLatency();
    if (row.hasLatency)
    {
        row.inputLatencyMs = Clock::ToMilliseconds(timing.InputLatencyTicks());
        // 입력 샘플링은 그 프레임의 시작 뒤, 제출 앞이다. 렌더 스레드 모드에서 프레임 시작은 게임 스레드의 게임 프레임 시작이다
        // (렌더 스레드의 BeginFrame은 게임 스레드의 입력 샘플링보다 늦을 수도 이를 수도 있다).
        const int64_t frameStart = timing.renderThread ? timing.gameStartQpc : timing.startQpc;
        row.orderViolation = row.orderViolation || timing.inputSampleQpc < frameStart || timing.inputSampleQpc > timing.submitQpc;
    }

    // fif, 크기, 측정 조건이 바뀐 프레임에서 새 구간을 연다. 그 프레임 자체는 바꾸는 비용이 들어가므로 표본에서 뺀다.
    const bool startsSection = m_sections.empty() || timing.flags != 0
        || m_sections.back().framesInFlight != timing.framesInFlight
        || m_sections.back().width != timing.width || m_sections.back().height != timing.height
        || m_sections.back().conditions != row.conditions;
    const bool opensNewSection = startsSection && !m_sections.empty();
    if (startsSection)
    {
        m_sections.push_back({ timing.framesInFlight, timing.width, timing.height, row.conditions, 0, 0 });
    }
    Section& section = m_sections.back();
    row.section = static_cast<uint32_t>(m_sections.size());

    if (timing.flags != 0 || opensNewSection || !row.hasInterval || !row.hasGpu || !row.hasLatency)
    {
        row.phase = Phase::Excluded;
    }
    else if (section.warmup < kWarmupFrames)
    {
        row.phase = Phase::Warmup;
        ++section.warmup;
    }
    else if (section.samples < kSampleFrames)
    {
        row.phase = Phase::Sample;
        if (++section.samples == kSampleFrames)
        {
            ++m_completeSections;
        }
    }
    else
    {
        row.phase = Phase::Extra;
    }
    m_rows.push_back(row);
}

void FrameMeasurement::AddDisplaySamples(const std::vector<DisplaySample>& samples)
{
    if (IsOpen())
    {
        m_displaySamples.insert(m_displaySamples.end(), samples.begin(), samples.end());
    }
}

void FrameMeasurement::Finish()
{
    if (!IsOpen())
    {
        return;
    }

    // present 번호로 표시 시각을 맞춘다. 통계가 잡지 못한 present(vsync 끔에서 대부분)는 비워 둔다.
    std::unordered_map<uint64_t, int64_t> displayByPresent;
    displayByPresent.reserve(m_displaySamples.size());
    for (const DisplaySample& sample : m_displaySamples)
    {
        displayByPresent[sample.presentId] = sample.displayQpc;
    }
    for (Row& row : m_rows)
    {
        if (row.presentId != 0)
        {
            if (const auto it = displayByPresent.find(row.presentId); it != displayByPresent.end())
            {
                row.displayQpc = it->second;
            }
        }
    }

    // 시각 열은 QPC 값 그대로다 (Clock::Frequency()로 나누면 초). ms 열은 소수 넷째 자리(0.1 us)까지.
    // 앞 17열은 결정 0006의 형식 그대로이고, M1-5(결정 0010, 0012)의 열과 M3-1(결정 0021)의 명령 열, M3-2(결정 0023)의
    // 스레드 열은 뒤에 붙였다. cpu_work_ms는 M3-2부터 render_idle_ms(단일 모드 0)도 뺀다. lead_wait_begun(결정 0024)은 M3-3에서 붙였다.
    // render graph 열(barrier_calls, barriers, graph_declare_ms, graph_compile_ms, graph_execute_ms, 결정 0027)은 M4-2에서 붙였다.
    // graph_execute_ms는 배리어와 패스 기록(메시 그리기 기록 포함) 전체다.
    // transient 열(transients, transient_heap_bytes, transient_unaliased_bytes, transient_cache_hits, transient_cache_misses,
    // aliasing_barriers, transient_discards, 결정 0028)은 M4-3에서 붙였다. aliasing_barriers는 barriers에 들어 있다.
    // GPU 구간 열(gpu_scopes, gpu_scopes_dropped, gpu_outside_ms, 결정 0035)은 M5-2에서 붙였다. 패스마다의 시간은 _gpu_scopes.csv에 있다.
    // gpu_clear_ms, gpu_mesh_ms, gpu_ui_ms는 이름이 그대로인 패스가 있을 때만 값이 있다 (M1~M4 측정 스크립트용).
    std::string text;
    text.reserve(m_rows.size() * 260 + 512);
    text += "frame,section,phase,fif,width,height,flags,cpu_interval_ms,cpu_work_ms,latency_wait_ms,fence_wait_ms,present_ms,"
            "gpu_frame_ms,start_qpc,submit_qpc,gpu_begin_qpc,gpu_end_qpc,"
            "input_qpc,input_latency_ms,gpu_clear_ms,gpu_mesh_ms,gpu_ui_ms,present_id,display_qpc,"
            "cpu_load_ms,objects,draw_mode,ps_iterations,ui,cmd_enqueue_ms,cmd_execute_ms,cmd_count,cmd_bytes,"
            "render_thread,game_lead,game_start_qpc,game_work_ms,game_wait_ms,render_work_ms,render_idle_ms,lead_wait_begun,"
            "barrier_calls,barriers,graph_declare_ms,graph_compile_ms,graph_execute_ms,"
            "transients,transient_heap_bytes,transient_unaliased_bytes,transient_cache_hits,transient_cache_misses,aliasing_barriers,"
            "transient_discards,gpu_scopes,gpu_scopes_dropped,gpu_outside_ms\n";
    for (const Row& row : m_rows)
    {
        std::format_to(std::back_inserter(text), "{},{},{},{},{},{},{},", row.frameIndex, row.section,
            PhaseName(static_cast<uint8_t>(row.phase)), row.framesInFlight, row.width, row.height, row.flags);
        if (row.hasInterval)
        {
            std::format_to(std::back_inserter(text), "{:.4f},{:.4f},", row.intervalMs, row.workMs);
        }
        else
        {
            text += ",,";
        }
        std::format_to(std::back_inserter(text), "{:.4f},{:.4f},{:.4f},", row.latencyWaitMs, row.fenceWaitMs, row.presentMs);
        if (row.hasGpu)
        {
            std::format_to(std::back_inserter(text), "{:.4f},{},{},{},{},", row.gpuFrameMs, row.startQpc, row.submitQpc, row.gpuBeginQpc, row.gpuEndQpc);
        }
        else
        {
            std::format_to(std::back_inserter(text), ",{},{},,,", row.startQpc, row.submitQpc);
        }
        if (row.inputQpc != 0)
        {
            std::format_to(std::back_inserter(text), "{},", row.inputQpc);
        }
        else
        {
            text += ',';
        }
        AppendOptionalMs(text, row.hasLatency ? row.inputLatencyMs : -1.0);
        AppendOptionalMs(text, row.gpuClearMs);
        AppendOptionalMs(text, row.gpuMeshMs);
        AppendOptionalMs(text, row.gpuUiMs);
        std::format_to(std::back_inserter(text), "{},", row.presentId);
        if (row.displayQpc != 0)
        {
            std::format_to(std::back_inserter(text), "{},", row.displayQpc);
        }
        else
        {
            text += ',';
        }
        const LoadSettings& load = row.conditions.load;
        std::format_to(std::back_inserter(text), "{:.2f},{},{},{},{},{:.4f},{:.4f},{},{},", load.cpuLoadMs, load.objects,
            DrawModeName(load.drawMode), load.pixelShaderIterations, row.conditions.ui ? 1 : 0, row.commandEnqueueMs, row.commandExecuteMs,
            row.commandCount, row.commandBytes);
        std::format_to(std::back_inserter(text), "{},{},{},{:.4f},{:.4f},{:.4f},{:.4f},{},", row.renderThread ? 1 : 0, row.gameLead,
            row.gameStartQpc, row.gameWorkMs, row.gameWaitMs, row.renderWorkMs, row.renderIdleMs, row.leadWaitBegun ? 1 : 0);
        std::format_to(std::back_inserter(text), "{},{},{:.4f},{:.4f},{:.4f},", row.barrierCalls, row.barriers, row.graphDeclareMs,
            row.graphCompileMs, row.graphExecuteMs);
        std::format_to(std::back_inserter(text), "{},{},{},{},{},{},{},", row.transients, row.transientHeapBytes,
            row.transientUnaliasedBytes, row.transientCacheHits, row.transientCacheMisses, row.aliasingBarriers, row.transientDiscards);
        std::format_to(std::back_inserter(text), "{},{},", row.gpuScopes, row.gpuScopesDropped);
        if (row.gpuOutsideMs > -0.5)
        {
            std::format_to(std::back_inserter(text), "{:.4f}\n", row.gpuOutsideMs);
        }
        else
        {
            text += '\n';
        }
    }
    m_file.write(text.data(), static_cast<std::streamsize>(text.size()));
    m_file.close();
    Log::Info("Measurement: {} frames written to {} (QPC frequency {} Hz, display samples {})", m_rows.size(),
        Text::ToUtf8(m_path.wstring()), Clock::Frequency(), m_displaySamples.size());
    WriteScopes();

    for (uint32_t section = 1; section <= m_sections.size(); ++section)
    {
        LogSection(section);
        LogSectionScopes(section);
    }
}

void FrameMeasurement::WriteScopes() const
{
    // 긴 형식: (프레임, 구간)마다 한 행. 열이 패스 수와 상관없이 고정이라 실행마다 패스가 달라도 같은 스크립트로 읽는다 (결정 0035).
    const std::filesystem::path path = ScopesPathFor(m_path);
    std::ofstream file(path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!file.is_open())
    {
        Log::Error("Cannot open GPU scope file: {}", Text::ToUtf8(path.wstring()));
        return;
    }
    std::string text;
    text.reserve(m_scopes.size() * 72 + 128);
    text += "frame,section,phase,scope,name,occurrence,gpu_ms,gpu_begin_qpc,gpu_end_qpc\n";
    for (const Row& row : m_rows)
    {
        for (size_t i = row.scopeBegin; i < row.scopeBegin + row.gpuScopes; ++i)
        {
            const ScopeSample& sample = m_scopes[i];
            std::format_to(std::back_inserter(text), "{},{},{},{},", row.frameIndex, row.section, PhaseName(static_cast<uint8_t>(row.phase)),
                sample.index);
            AppendCsvField(text, m_scopeNames[sample.label]);
            std::format_to(std::back_inserter(text), ",{},{:.4f},{},{}\n", sample.occurrence, sample.ms, sample.beginQpc, sample.endQpc);
        }
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    Log::Info("Measurement: {} GPU scope rows ({} names) written to {}", m_scopes.size(), m_scopeLabels.size(), Text::ToUtf8(path.wstring()));
}

void FrameMeasurement::LogSectionScopes(uint32_t section) const
{
    // 표본 프레임의 구간별 중앙값 / p95 / 평균 (ms)과 나온 프레임 수. 이름이 처음 나온 순서다.
    // 분해능(약 1 us, 결정 0006)보다 짧은 패스는 중앙값이 분해능 단위로 끊기므로 평균을 함께 남긴다.
    std::vector<std::vector<double>> values(m_scopeLabels.size());
    std::vector<double> outside;
    uint64_t dropped = 0;
    for (const Row& row : m_rows)
    {
        if (row.section != section || row.phase != Phase::Sample)
        {
            continue;
        }
        for (size_t i = row.scopeBegin; i < row.scopeBegin + row.gpuScopes; ++i)
        {
            values[m_scopes[i].label].push_back(m_scopes[i].ms);
        }
        if (row.gpuOutsideMs > -0.5)
        {
            outside.push_back(row.gpuOutsideMs);
        }
        dropped += row.gpuScopesDropped;
    }
    std::string text;
    for (size_t label = 0; label < values.size(); ++label)
    {
        if (values[label].empty())
        {
            continue;
        }
        const size_t count = values[label].size();
        const Percentiles p = ComputePercentiles(values[label]);
        std::format_to(std::back_inserter(text), " | {} {:.4f} / {:.4f} / {:.4f} ({})", m_scopeLabels[label], p.median, p.p95, p.mean, count);
    }
    if (text.empty())
    {
        return;
    }
    if (!outside.empty())
    {
        const size_t count = outside.size();
        const Percentiles p = ComputePercentiles(outside);
        std::format_to(std::back_inserter(text), " | outside passes {:.4f} / {:.4f} / {:.4f} ({})", p.median, p.p95, p.mean, count);
    }
    Log::Info("Measure section {} gpu scopes: median / p95 / mean ms (frames){} | dropped scopes {}", section, text, dropped);
}

void FrameMeasurement::LogSection(uint32_t section) const
{
    const Section& info = m_sections[section - 1];
    const LoadSettings& load = info.conditions.load;
    std::vector<double> interval, work, latencyWait, fenceWait, gpuFrame, gpuMesh, gpuUi, inputLatency, gpuToDisplay, inputToDisplay;
    std::vector<double> commandEnqueue, commandExecute, commandCount, commandBytes;
    std::vector<double> gameWork, gameWait, renderWork, renderIdle, gameInterval;
    std::vector<double> barrierCalls, barriers, graphDeclare, graphCompile, graphExecute;
    bool renderThread = false;
    uint32_t gameLead = 0;
    bool leadWaitBegun = false;
    int64_t previousGameStart = 0;
    uint64_t previousFrame = 0;
    uint64_t firstSample = UINT64_MAX;
    uint64_t lastSample = 0;
    uint32_t excluded = 0;
    uint32_t orderViolations = 0;
    for (const Row& row : m_rows)
    {
        if (row.section != section)
        {
            continue;
        }
        if (row.phase == Phase::Excluded)
        {
            ++excluded;
        }
        if (row.phase != Phase::Sample)
        {
            continue;
        }
        firstSample = std::min(firstSample, row.frameIndex);
        lastSample = std::max(lastSample, row.frameIndex);
        interval.push_back(row.intervalMs);
        work.push_back(row.workMs);
        latencyWait.push_back(row.latencyWaitMs);
        fenceWait.push_back(row.fenceWaitMs);
        gpuFrame.push_back(row.gpuFrameMs);
        if (row.gpuMeshMs >= 0.0)
        {
            gpuMesh.push_back(row.gpuMeshMs);
        }
        if (row.gpuUiMs >= 0.0)
        {
            gpuUi.push_back(row.gpuUiMs);
        }
        inputLatency.push_back(row.inputLatencyMs);
        commandEnqueue.push_back(row.commandEnqueueMs);
        commandExecute.push_back(row.commandExecuteMs);
        commandCount.push_back(static_cast<double>(row.commandCount));
        commandBytes.push_back(static_cast<double>(row.commandBytes));
        gameWork.push_back(row.gameWorkMs);
        gameWait.push_back(row.gameWaitMs);
        renderWork.push_back(row.renderWorkMs);
        renderIdle.push_back(row.renderIdleMs);
        barrierCalls.push_back(static_cast<double>(row.barrierCalls));
        barriers.push_back(static_cast<double>(row.barriers));
        graphDeclare.push_back(row.graphDeclareMs);
        graphCompile.push_back(row.graphCompileMs);
        graphExecute.push_back(row.graphExecuteMs);
        renderThread = row.renderThread;
        gameLead = row.gameLead;
        leadWaitBegun = row.leadWaitBegun;
        // 게임 프레임 간격: 연속한 표본 프레임의 게임 프레임 시작 차이.
        if (previousGameStart != 0 && row.frameIndex == previousFrame + 1 && row.gameStartQpc != 0)
        {
            gameInterval.push_back(Clock::ToMilliseconds(row.gameStartQpc - previousGameStart));
        }
        previousGameStart = row.gameStartQpc;
        previousFrame = row.frameIndex;
        if (row.displayQpc != 0)
        {
            gpuToDisplay.push_back(Clock::ToMilliseconds(row.displayQpc - row.gpuEndQpc));
            inputToDisplay.push_back(Clock::ToMilliseconds(row.displayQpc - row.inputQpc));
        }
        orderViolations += row.orderViolation ? 1 : 0;
    }
    const std::string conditions = std::format("cpu load {:.2f} ms, objects {}, {}, ps iterations {}, ui {}",
        load.cpuLoadMs, load.objects, DrawModeName(load.drawMode), load.pixelShaderIterations, info.conditions.ui ? "on" : "off");
    if (interval.empty())
    {
        Log::Info("Measure section {} (fif {}, {}x{}, {}): no samples (warmup {}/{}, excluded {})",
            section, info.framesInFlight, info.width, info.height, conditions, info.warmup, kWarmupFrames, excluded);
        return;
    }

    const Percentiles intervalP = ComputePercentiles(interval);
    const Percentiles workP = ComputePercentiles(work);
    const Percentiles latencyP = ComputePercentiles(latencyWait);
    const Percentiles fenceP = ComputePercentiles(fenceWait);
    const Percentiles gpuP = ComputePercentiles(gpuFrame);
    const Percentiles meshP = ComputePercentiles(gpuMesh);
    const Percentiles uiP = ComputePercentiles(gpuUi);
    const Percentiles inputP = ComputePercentiles(inputLatency);
    Log::Info("Measure section {} (fif {}, {}x{}, {}, frames {}-{}, samples {}{}, excluded {}): median / p95 ms | "
        "cpu interval {:.4f} / {:.4f} | cpu work {:.4f} / {:.4f} | latency wait {:.4f} / {:.4f} | fence wait {:.4f} / {:.4f} | "
        "gpu frame {:.4f} / {:.4f} | gpu mesh {:.4f} / {:.4f} | gpu ui {:.4f} / {:.4f} ({} frames) | input to gpu done {:.4f} / {:.4f} | "
        "order violations {}",
        section, info.framesInFlight, info.width, info.height, conditions, firstSample, lastSample,
        info.samples, info.samples < kSampleFrames ? " (incomplete)" : "", excluded,
        intervalP.median, intervalP.p95, workP.median, workP.p95, latencyP.median, latencyP.p95,
        fenceP.median, fenceP.p95, gpuP.median, gpuP.p95, meshP.median, meshP.p95, uiP.median, uiP.p95, gpuUi.size(),
        inputP.median, inputP.p95, orderViolations);
    {
        // 렌더 커맨드 큐 비용 (결정 0021, 0022). 위 cpu work 안에 들어 있다.
        const Percentiles enqueueP = ComputePercentiles(commandEnqueue);
        const Percentiles executeP = ComputePercentiles(commandExecute);
        const Percentiles countP = ComputePercentiles(commandCount);
        const Percentiles bytesP = ComputePercentiles(commandBytes);
        Log::Info("Measure section {} commands: median / p95 | enqueue {:.4f} / {:.4f} ms | execute {:.4f} / {:.4f} ms | "
            "commands {:.0f} / {:.0f} | bytes {:.0f} / {:.0f}",
            section, enqueueP.median, enqueueP.p95, executeP.median, executeP.p95, countP.median, countP.p95, bytesP.median, bytesP.p95);
    }
    {
        // 스레드별 CPU 시간 (결정 0023). 단일 모드는 한 스레드의 앞부분(게임)과 뒷부분(렌더)이다.
        const Percentiles gameWorkP = ComputePercentiles(gameWork);
        const Percentiles gameWaitP = ComputePercentiles(gameWait);
        const Percentiles gameIntervalP = ComputePercentiles(gameInterval);
        const Percentiles renderWorkP = ComputePercentiles(renderWork);
        const Percentiles renderIdleP = ComputePercentiles(renderIdle);
        Log::Info("Measure section {} threads (render thread {}, game lead {}, lead wait {}): median / p95 ms | game interval {:.4f} / {:.4f} | "
            "game work {:.4f} / {:.4f} | game wait {:.4f} / {:.4f} | render work {:.4f} / {:.4f} | render idle {:.4f} / {:.4f}",
            section, renderThread ? "on" : "off", gameLead, renderThread ? (leadWaitBegun ? "begun" : "finished") : "none", gameIntervalP.median, gameIntervalP.p95, gameWorkP.median, gameWorkP.p95,
            gameWaitP.median, gameWaitP.p95, renderWorkP.median, renderWorkP.p95, renderIdleP.median, renderIdleP.p95);
    }
    {
        // render graph (결정 0027). 위 render work 안에 들어 있다.
        const Percentiles callsP = ComputePercentiles(barrierCalls);
        const Percentiles barriersP = ComputePercentiles(barriers);
        const Percentiles declareP = ComputePercentiles(graphDeclare);
        const Percentiles compileP = ComputePercentiles(graphCompile);
        const Percentiles executeP = ComputePercentiles(graphExecute);
        Log::Info("Measure section {} render graph: median / p95 | barriers {:.0f} / {:.0f} in {:.0f} / {:.0f} calls | "
            "declare {:.4f} / {:.4f} ms | compile {:.4f} / {:.4f} ms | execute (with pass recording) {:.4f} / {:.4f} ms",
            section, barriersP.median, barriersP.p95, callsP.median, callsP.p95, declareP.median, declareP.p95,
            compileP.median, compileP.p95, executeP.median, executeP.p95);
    }
    if (!gpuToDisplay.empty())
    {
        const size_t matched = gpuToDisplay.size();
        const Percentiles gpuToDisplayP = ComputePercentiles(gpuToDisplay);
        const Percentiles inputToDisplayP = ComputePercentiles(inputToDisplay);
        Log::Info("Measure section {} display (DXGI frame statistics, {} of {} samples matched): median / p95 ms | "
            "gpu done to display {:.4f} / {:.4f} | input to display {:.4f} / {:.4f}",
            section, matched, info.samples, gpuToDisplayP.median, gpuToDisplayP.p95, inputToDisplayP.median, inputToDisplayP.p95);
    }
}
