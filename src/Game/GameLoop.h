#pragma once

#include "Game/FixedStepClock.h"
#include "Game/GameWorld.h"
#include "Game/InputRecord.h"
#include "Game/TickInput.h"

#include <array>
#include <cstdint>

// 게임 프레임 하나의 시간 처리 (M9-2, 결정 0053): 입력 샘플 → 고정 스텝 0~N회 → 렌더 자세.
// 창, 렌더러, 시계를 모른다. 지난 시간(QPC tick)과 입력 샘플만 받는다. 그래서 myengine_game의 루프, 단위 테스트, 오프라인 측정
// (--loop-bench)이 같은 코드를 돈다.
//
// 게임 프레임 순서 (GameMain.cpp): RenderThread::BeginGameFrame → Window::PumpMessages → 입력 샘플링(AddInputSample)
//   → Advance(고정 스텝 0~N회 → 보간) → 프록시 동기화 → RenderThread::SubmitFrame.
namespace Game
{
    enum class TimeStepMode : uint8_t
    {
        // 고정 길이 스텝 + 렌더 보간 (기본).
        Fixed,
        // 프레임마다 스텝 하나, 길이는 지난 시간 (고정 스텝 "전"의 비교용. 결정론이 없다).
        Variable,
    };

    const char* TimeStepModeName(TimeStepMode mode);

    struct GameLoopSettings
    {
        TimeStepMode mode = TimeStepMode::Fixed;
        // 120 Hz (결정 0058, M9-2의 60 Hz에서 바꿈): 지연이 3~5 ms 짧고 틱 비용은 그레이박스에서 시뮬레이션 1초에 44 µs다.
        uint32_t stepsPerSecond = 120;
        // 한 프레임 최대 스텝 수. 0이면 제한 없음 (측정 비교용). 8 × 1/120 s = 66.7 ms: 60 Hz × 4와 같은 15 fps까지 실시간.
        uint32_t maxSteps = 8;
        RenderBlend blend = RenderBlend::Interpolate;
        MouseSplit mouseSplit = MouseSplit::Even;
        ButtonSampling buttonSampling = ButtonSampling::Latched;
        // Variable 모드의 스텝 길이 상한 (초).
        float maxVariableStepSeconds = 0.25f;
        // 시작 상태 (결정 0060): 게임은 Title(시작 화면), --skip-title은 Playing, 규칙 없는 월드는 Free.
        GamePhase startPhase = GamePhase::Title;
        // 제한 시간 (초). 0이면 레벨 값. 재생은 기록할 때와 같은 값이어야 한다 (해시가 어긋나서 알려 준다).
        float timeLimitSeconds = 0.0f;
        // 레벨 (결정 0081). 여기 기본값(그레이박스)은 테스트·벤치의 기준이다. 게임(GameOptions)의 기본은 Sponza이고(M11-2, 결정 0085)
        // --level로 바꾼다. 재생은 기록 머리의 값으로 덮어쓴다.
        LevelId level = LevelId::Greybox;
    };

    struct FrameResult
    {
        uint32_t steps = 0;
        uint64_t droppedSteps = 0;
        double alpha = 0.0;
        BodyPose player;
        BodyPose orbiter;
        ViewPose view;
        // 캐릭터 애니메이션의 렌더 자세 (결정 0077): 상태 머신 값을 스텝 사이로 보간한 것.
        AnimPose anim;
    };

    // 한 판 동안 일어난 상태 전이 수 (로그와 결정론 통합 테스트가 클리어·실패·재시작이 다 났는지 본다).
    struct RuleStats
    {
        uint32_t starts = 0;
        uint32_t cleared = 0;
        uint32_t fell = 0;
        uint32_t timeUp = 0;
        uint32_t restarts = 0;
    };

    class GameLoop
    {
    public:
        static constexpr uint32_t kStepHistogramSize = 8; // 0..6 스텝, 7 = 7 이상

        GameLoop(const GameLoopSettings& settings, int64_t ticksPerSecond);

        // 기록: 스텝마다 입력과 그 뒤 해시를 쓴다. 재생: 스텝 입력을 기록에서 꺼내고 해시를 비교한다. 둘 다 Fixed 모드에서만.
        void SetRecorder(InputRecordWriter* recorder) { m_recorder = recorder; }
        void SetReplay(const InputRecording* replay) { m_replay = replay; }

        // 입력 샘플링 한 번 (프레임마다). 재생 중이면 받기만 하고 쓰지 않는다.
        void AddInputSample(const Platform::InputSnapshot& snapshot) { m_builder.AddSample(snapshot); }
        void AddInputSample(uint32_t held, uint32_t pressed, int32_t mouseDx, int32_t mouseDy, bool focusLost = false)
        {
            m_builder.AddSample(held, pressed, mouseDx, mouseDy, focusLost);
        }

        // 앞 프레임의 입력 샘플링 뒤 지난 시간(QPC tick)만큼 시뮬레이션을 진행하고 렌더 자세를 낸다.
        FrameResult Advance(int64_t elapsedTicks);

        const GameLoopSettings& Settings() const { return m_settings; }
        float StepSeconds() const { return m_clock.StepSeconds(); }
        const WorldState& Current() const { return m_current; }
        const WorldState& Previous() const { return m_previous; }
        uint64_t Hash() const { return HashWorld(m_current); }
        uint64_t Frames() const { return m_frames; }
        uint64_t Steps() const { return m_current.tick; }
        uint64_t DroppedSteps() const { return m_dropped; }
        const RuleStats& Rules() const { return m_rules; }
        const std::array<uint64_t, kStepHistogramSize>& StepHistogram() const { return m_stepHistogram; }

        bool Replaying() const { return m_replay != nullptr; }
        bool ReplayFinished() const { return m_replay != nullptr && m_replayIndex >= m_replay->entries.size(); }
        uint64_t ReplayMismatches() const { return m_replayMismatches; }
        // 처음 어긋난 스텝 번호 (1부터, 그 스텝 뒤 상태). 어긋나지 않았으면 0.
        uint64_t FirstMismatchStep() const { return m_firstMismatchStep; }

    private:
        TickInput NextStepInput(uint32_t stepIndex, uint32_t stepCount);
        void AfterStep(const TickInput& input);
        void CountRules();

        GameLoopSettings m_settings;
        int64_t m_ticksPerSecond;
        FixedStepClock m_clock;
        TickInputBuilder m_builder;
        WorldState m_previous;
        WorldState m_current;
        uint64_t m_frames = 0;
        uint64_t m_dropped = 0;
        RuleStats m_rules;
        std::array<uint64_t, kStepHistogramSize> m_stepHistogram{};

        InputRecordWriter* m_recorder = nullptr;
        const InputRecording* m_replay = nullptr;
        size_t m_replayIndex = 0;
        uint64_t m_replayMismatches = 0;
        uint64_t m_firstMismatchStep = 0;
    };
}
