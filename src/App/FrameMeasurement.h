#pragma once

#include "App/LoadSettings.h"
#include "Renderer/FrameTiming.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

// 측정 규칙(docs/measurements/README.md)대로 프레임 시간을 모아 CSV로 남기고 중앙값과 p95를 로그로 남긴다.
//
// - 구간(section): fif, 크기, 측정 조건(부하 설정, UI 표시)이 같은 연속 프레임. 하나라도 바뀐 프레임에서 새 구간이 시작된다.
//   그 프레임은 excluded로 표시하고, 구간마다 워밍업 kWarmupFrames를 버린 뒤 kSampleFrames를 표본으로 쓴다.
// - 행은 메모리에 모았다가 Finish에서 한 번에 쓴다. 측정 중 파일 쓰기가 프레임 시간에 들어가지 않게 하기 위해서다.
// - GPU 구간(패스)마다의 시간은 긴 형식으로 따로 쓴다: <CSV 이름>_gpu_scopes.csv에 (프레임, 구간 하나)마다 한 행.
//   패스 이름을 미리 알지 않고, 같은 이름이 한 프레임에 여러 번이면 occurrence로 구분한다. 구간별 중앙값·p95·평균은 로그로 (결정 0035).
// CSV 형식과 CPU 시간의 정의: docs/decisions/0006-gpu-timing-and-frame-measurement.md
// 지연 열과 표시 시각: docs/decisions/0010-input-latency-measurement.md
class FrameMeasurement
{
public:
    static constexpr uint32_t kWarmupFrames = 300;
    static constexpr uint32_t kSampleFrames = 1000;

    // 측정 조건. 프레임 기록에는 없고 App이 정한다.
    struct Conditions
    {
        LoadSettings load;
        bool ui = false;

        bool operator==(const Conditions&) const = default;
    };

    // 파일을 만들 수 없으면 false. GPU 구간 파일(ScopesPathFor)은 Finish에서 만든다.
    bool Open(const std::filesystem::path& path);
    // "a/run.csv" → "a/run_gpu_scopes.csv"
    static std::filesystem::path ScopesPathFor(const std::filesystem::path& path);
    bool IsOpen() const { return m_file.is_open(); }

    // frameIndex 프레임부터 conditions로 잰다. 프레임 번호 순서로 부른다. 같은 프레임에 다시 부르면 덮어쓴다.
    void SetConditions(uint64_t frameIndex, const Conditions& conditions);

    // Renderer::TakeCompletedFrames로 받은 기록을 프레임 순서대로 넣는다.
    void Add(const FrameTiming& timing);
    // Renderer::TakeDisplaySamples로 받은 표시 시각. Finish에서 present 번호로 프레임과 맞춘다.
    void AddDisplaySamples(const std::vector<DisplaySample>& samples);

    // 표본을 다 모은 구간이 하나라도 있는지.
    bool HasCompleteSection() const { return m_completeSections > 0; }

    // CSV를 쓰고 구간마다 중앙값과 p95를 로그로 남긴다.
    void Finish();

private:
    enum class Phase : uint8_t
    {
        Warmup,
        Sample,
        // 구간을 연 프레임(fif 변경, 크기 변경, 조건 변경)이나 CPU 간격 또는 GPU 결과가 없는 프레임.
        Excluded,
        // 구간의 표본을 다 모은 뒤의 프레임.
        Extra,
    };

    struct Row
    {
        uint64_t frameIndex = 0;
        uint32_t section = 0;
        Phase phase = Phase::Excluded;
        uint32_t framesInFlight = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t flags = 0;
        bool hasInterval = false;
        bool hasGpu = false;
        bool hasLatency = false;
        double intervalMs = 0.0;
        double workMs = 0.0;
        double latencyWaitMs = 0.0;
        double fenceWaitMs = 0.0;
        double presentMs = 0.0;
        double gpuFrameMs = 0.0;
        // 없으면 음수.
        double gpuClearMs = -1.0;
        double gpuMeshMs = -1.0;
        double gpuUiMs = -1.0;
        // 입력 샘플링 → GPU "Frame" 끝.
        double inputLatencyMs = 0.0;
        // 렌더 커맨드 큐 (M3-1, 결정 0021, 0022): 게임 쪽 enqueue, 렌더 쪽 실행(프레임 명령 앞까지), 명령 수, 아레나 바이트.
        double commandEnqueueMs = 0.0;
        double commandExecuteMs = 0.0;
        uint32_t commandCount = 0;
        uint64_t commandBytes = 0;
        // 스레드별 CPU 시간 (M3-2, 결정 0023). 렌더 스레드 켬(1)/끔(0), 앞섬, 게임 쪽 작업과 대기, 렌더 쪽 작업과 게임 묶음 대기.
        bool renderThread = false;
        uint32_t gameLead = 0;
        // 앞섬 대기 방식 (M3-3, 결정 0024): 1 begun, 0 finished 또는 단일.
        bool leadWaitBegun = false;
        int64_t gameStartQpc = 0;
        double gameWorkMs = 0.0;
        double gameWaitMs = 0.0;
        double renderWorkMs = 0.0;
        double renderIdleMs = 0.0;
        // render graph (M4-2, 결정 0027): ResourceBarrier 호출 수, 배리어 개수, 선언·컴파일·실행(패스 기록 포함) 시간.
        uint32_t barrierCalls = 0;
        uint32_t barriers = 0;
        double graphDeclareMs = 0.0;
        double graphCompileMs = 0.0;
        double graphExecuteMs = 0.0;
        // transient 메모리 (M4-3, 결정 0028).
        uint32_t transients = 0;
        uint64_t transientHeapBytes = 0;
        uint64_t transientUnaliasedBytes = 0;
        uint32_t transientCacheHits = 0;
        uint32_t transientCacheMisses = 0;
        uint32_t aliasingBarriers = 0;
        uint32_t transientDiscards = 0;
        // GPU 구간 (M5-2, 결정 0035): "Frame"을 포함한 구간 수, 상한을 넘어 버린 구간 수, Frame에서 패스 구간 합을 뺀 값(없으면 음수).
        // 구간마다의 값은 m_scopes의 [scopeBegin, scopeBegin + gpuScopes).
        uint32_t gpuScopes = 0;
        uint32_t gpuScopesDropped = 0;
        double gpuOutsideMs = -1.0;
        size_t scopeBegin = 0;
        int64_t startQpc = 0;
        int64_t inputQpc = 0;
        int64_t submitQpc = 0;
        int64_t gpuBeginQpc = 0;
        int64_t gpuEndQpc = 0;
        uint64_t presentId = 0;
        // Finish에서 채운다. 0이면 표시 시각을 모른다.
        int64_t displayQpc = 0;
        Conditions conditions;
        // GPU 구간이 제출 전에 시작했거나 결과를 읽은 뒤에 끝났다고 나오면 QPC 환산이 틀린 것이다.
        // 입력 샘플링이 프레임 시작 전이거나 제출 뒤로 나와도 순서가 틀린 것이다.
        bool orderViolation = false;
    };

    // GPU 구간 하나 (긴 형식의 한 행). label은 m_scopeLabels 안의 번호다 ("이름" 또는 "이름#2").
    struct ScopeSample
    {
        uint32_t label = 0;
        uint32_t index = 0;
        uint32_t occurrence = 1;
        double ms = 0.0;
        int64_t beginQpc = 0;
        int64_t endQpc = 0;
    };

    struct Section
    {
        uint32_t framesInFlight = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        Conditions conditions;
        uint32_t warmup = 0;
        uint32_t samples = 0;
    };

    const Conditions& ConditionsFor(uint64_t frameIndex);
    uint32_t LabelFor(const char* name, uint32_t occurrence);
    void LogSection(uint32_t section) const;
    void LogSectionScopes(uint32_t section) const;
    void WriteScopes() const;

    std::filesystem::path m_path;
    std::ofstream m_file;
    std::vector<Row> m_rows;
    std::vector<ScopeSample> m_scopes;
    // 구간 이름 (같은 이름의 두 번째부터는 "이름#2"). 처음 나온 순서다. 이름 포인터는 프로그램 수명이라 그대로 비교하지 않고 문자열로 모은다.
    std::vector<std::string> m_scopeLabels;
    std::vector<std::string> m_scopeNames;
    std::vector<uint32_t> m_scopeOccurrences;
    std::vector<Section> m_sections;
    std::vector<std::pair<uint64_t, Conditions>> m_conditions;
    size_t m_conditionsCursor = 0;
    std::vector<DisplaySample> m_displaySamples;
    uint32_t m_completeSections = 0;
};
