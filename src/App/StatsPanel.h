#pragma once

#include "App/LoadSettings.h"
#include "App/Percentiles.h"
#include "Renderer/FrameTiming.h"
#include "Renderer/Renderer.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// ImGui 통계 패널. 결정 0011.
//
// - Renderer::TakeCompletedFrames의 기록(CSV와 같은 값)을 최근 kHistoryFrames개 모아 중앙값과 p95를 보여 준다.
//   fif 변경이나 크기 변경 프레임(FrameTiming::flags)은 --measure와 같이 뺀다.
// - GPU 구간은 이름을 미리 알지 않는다. 프레임에 나온 구간(render graph 패스)마다 줄을 만들고, 실행 순서대로 GPU Frame 아래에 둔다.
//   최근 kHistoryFrames 안에 한 번도 나오지 않은 구간의 줄은 지운다. "outside passes"는 Frame에서 패스 구간의 합을 뺀 값이다 (결정 0035).
// - 중앙값과 p95는 kRefreshMs마다 다시 계산한다. 매 프레임 정렬하는 비용이 측정에 들어가지 않게 하기 위해서다.
// - 패널에서 fif, 부하 설정, 강조 색을 바꿀 수 있다. 바꾼 값은 Controls로 돌려주고 메인 루프가 다음 프레임에 적용한다.
class StatsPanel
{
public:
    static constexpr uint32_t kHistoryFrames = 1000;
    static constexpr double kRefreshMs = 250.0;

    // 패널이 보여 주는 실행 상태.
    struct Status
    {
        const char* build = "";
        uint32_t framesInFlight = 0;
        bool vsync = false;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t frameIndex = 0;
        bool renderThread = false;
        uint32_t gameLead = 0;
        UploadRingStatus uploadRing;
        RHI::DescriptorHeap::Stats descriptors;
    };

    // 패널이 바꾸는 값. 메인 루프가 지금 값을 넣어 주고, 패널이 고친 뒤 메인 루프가 적용한다.
    struct Controls
    {
        uint32_t requestedFif = 0;
        LoadSettings load;
        bool highlight = false;
        // 렌더링 기능 (M5-5, 결정 0041). 패널이 고친 값이고, 메인 루프가 NormalizeRenderFeatures로 맞춘 값이 앞 값과 다르면
        // 렌더 커맨드로 넘긴다. 맞추기 전 값을 두므로 디버그 보기를 끄면 TAA 같은 원래 선택이 돌아온다.
        RenderFeatures features;
        // 지금 렌더 쪽에 넘긴 값 (맞춘 값). 패널은 이것으로 쓰이지 않는 항목을 흐리게 보인다.
        RenderFeatures applied;
        bool sceneLoaded = false;
    };

    StatsPanel();

    void Add(const FrameTiming& timing);

    // ImGui::NewFrame과 ImGui::Render 사이에서 부른다.
    void Draw(const Status& status, Controls& controls);

private:
    enum Metric : uint32_t
    {
        kCpuInterval,
        kCpuWork,
        kLatencyWait,
        kFenceWait,
        kPresent,
        // 스레드별 CPU 시간 (M3 넘김, M5-5). 정의는 FrameTiming과 결정 0023.
        kGameWork,
        kGameWait,
        kRenderWork,
        kRenderIdle,
        kGpuFrame,
        kGpuOutside,
        kInputLatency,
        kMetricCount,
    };

    struct Summary
    {
        uint32_t samples = 0;
        Percentiles percentiles;
    };

    // 이름으로 찾는 GPU 구간 하나의 기록.
    struct ScopeTrack
    {
        std::string label;
        std::array<float, kHistoryFrames> history{};
        float last = -1.0f;
        Summary summary;
    };

    void Refresh();
    // label의 기록을 찾고, 없으면 after 뒤(없으면 맨 앞)에 새로 만든다. 돌려주는 값은 m_scopes 안의 위치.
    size_t FindOrInsertScope(const std::string& label, size_t after);
    void DrawRow(const char* label, float last, const Summary& summary);
    void DrawLoad(Controls& controls);
    void DrawFeatures(Controls& controls);

    // 지표마다 최근 kHistoryFrames개. 값이 없는 프레임은 음수.
    std::array<std::array<float, kHistoryFrames>, kMetricCount> m_history{};
    std::array<float, kMetricCount> m_last{};
    std::array<Summary, kMetricCount> m_summary{};
    // 실행 순서대로. 새 패스가 나오면 그 프레임에서 바로 앞 구간의 뒤에 끼운다.
    std::vector<std::unique_ptr<ScopeTrack>> m_scopes;
    std::string m_labelScratch;
    uint64_t m_droppedScopes = 0;
    uint32_t m_count = 0;
    uint32_t m_next = 0;
    uint64_t m_excluded = 0;
    int64_t m_lastRefreshQpc = 0;
    std::vector<float> m_scratch;
    // 그래프용으로 시간 순서대로 편 값.
    std::array<float, kHistoryFrames> m_plotInterval{};
    std::array<float, kHistoryFrames> m_plotLatency{};
};
