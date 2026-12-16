#include "Game/GameLoop.h"

#include "Core/Profiler.h"

#include <algorithm>

const char* Game::TimeStepModeName(TimeStepMode mode)
{
    return mode == TimeStepMode::Fixed ? "fixed" : "variable";
}

Game::GameLoop::GameLoop(const GameLoopSettings& settings, int64_t ticksPerSecond)
    : m_settings(settings),
      m_ticksPerSecond(ticksPerSecond),
      m_clock(settings.stepsPerSecond, settings.maxSteps, ticksPerSecond),
      m_builder(settings.mouseSplit, settings.buttonSampling),
      m_previous(InitialWorld(settings.startPhase, settings.timeLimitSeconds, 1.0f / static_cast<float>(settings.stepsPerSecond), settings.level)),
      m_current(m_previous)
{
}

Game::TickInput Game::GameLoop::NextStepInput(uint32_t stepIndex, uint32_t stepCount)
{
    // 살아 있는 입력도 늘 Take해 둔다: 재생 중에 쌓인 입력이 재생이 끝난 뒤 한꺼번에 들어오지 않게.
    const TickInput live = m_builder.Take(stepIndex, stepCount);
    if (m_replay != nullptr && m_replayIndex < m_replay->entries.size())
    {
        return m_replay->entries[m_replayIndex].input;
    }
    return live;
}

void Game::GameLoop::CountRules()
{
    const WorldState& before = m_previous;
    const WorldState& after = m_current;
    m_rules.restarts += after.restarts - before.restarts;
    if (before.phase == GamePhase::Title && after.phase == GamePhase::Playing)
    {
        ++m_rules.starts;
    }
    if (before.phase == GamePhase::Playing && after.phase == GamePhase::Cleared)
    {
        ++m_rules.cleared;
    }
    if (before.phase == GamePhase::Playing && after.phase == GamePhase::Failed)
    {
        ++(after.failReason == FailReason::Fell ? m_rules.fell : m_rules.timeUp);
    }
}

void Game::GameLoop::AfterStep(const TickInput& input)
{
    CountRules();
    if (m_recorder != nullptr)
    {
        m_recorder->Append(input, HashWorld(m_current));
    }
    if (m_replay != nullptr && m_replayIndex < m_replay->entries.size())
    {
        if (HashWorld(m_current) != m_replay->entries[m_replayIndex].stateHash)
        {
            ++m_replayMismatches;
            if (m_firstMismatchStep == 0)
            {
                m_firstMismatchStep = m_current.tick;
            }
        }
        ++m_replayIndex;
    }
}

Game::FrameResult Game::GameLoop::Advance(int64_t elapsedTicks)
{
    FrameResult result;
    if (m_settings.mode == TimeStepMode::Variable)
    {
        const double seconds = static_cast<double>(std::max<int64_t>(elapsedTicks, 0)) / static_cast<double>(m_ticksPerSecond);
        const float dt = static_cast<float>(std::min(seconds, static_cast<double>(m_settings.maxVariableStepSeconds)));
        const TickInput input = m_builder.Take(0, 1);
        m_previous = m_current;
        {
            PROFILE_SCOPE("Game tick");
            StepWorld(m_current, input, dt);
        }
        CountRules();
        result.steps = 1;
        result.player = BlendBody(m_previous.player, m_current.player, 0.0, dt, RenderBlend::Current);
        result.orbiter = BlendBody(m_previous.orbiter, m_current.orbiter, 0.0, dt, RenderBlend::Current);
        result.view = BlendView(m_previous.view, m_current.view, 0.0, dt, RenderBlend::Current);
        result.anim = BlendAnim(m_previous.anim, m_current.anim, m_previous.tick, m_current.tick, m_current.player.grounded != 0, 0.0, dt, false,
            true);
    }
    else
    {
        const StepPlan plan = m_clock.Advance(elapsedTicks);
        uint32_t steps = plan.steps;
        if (m_replay != nullptr)
        {
            // 기록이 끝나면 더 돌지 않는다 (마지막 상태를 비교한다).
            steps = static_cast<uint32_t>(std::min<uint64_t>(steps, m_replay->entries.size() - std::min(m_replayIndex, m_replay->entries.size())));
        }
        const float dt = m_clock.StepSeconds();
        for (uint32_t i = 0; i < steps; ++i)
        {
            PROFILE_SCOPE("Game tick");
            const TickInput input = NextStepInput(i, steps);
            m_previous = m_current;
            StepWorld(m_current, input, dt);
            AfterStep(input);
        }
        result.steps = steps;
        result.droppedSteps = plan.droppedSteps;
        result.alpha = plan.alpha;
        m_dropped += plan.droppedSteps;
        result.player = BlendBody(m_previous.player, m_current.player, plan.alpha, dt, m_settings.blend);
        result.orbiter = BlendBody(m_previous.orbiter, m_current.orbiter, plan.alpha, dt, m_settings.blend);
        result.view = BlendView(m_previous.view, m_current.view, plan.alpha, dt, m_settings.blend);
        // 애니메이션은 보간(기본)이나 지금 스텝이다. 외삽은 지금 스텝으로 둔다 (클립 시간을 앞질러 샘플링할 근거가 없다).
        result.anim = BlendAnim(m_previous.anim, m_current.anim, m_previous.tick, m_current.tick, m_current.player.grounded != 0, plan.alpha, dt,
            m_settings.blend == RenderBlend::Interpolate, m_previous.player.teleports != m_current.player.teleports);
    }
    ++m_frames;
    ++m_stepHistogram[std::min<uint32_t>(result.steps, kStepHistogramSize - 1)];
    return result;
}
