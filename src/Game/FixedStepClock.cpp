#include "Game/FixedStepClock.h"

#include <algorithm>

Game::FixedStepClock::FixedStepClock(uint32_t stepsPerSecond, uint32_t maxSteps, int64_t ticksPerSecond)
    : m_stepsPerSecond(std::max(stepsPerSecond, 1u)), m_maxSteps(maxSteps), m_ticksPerSecond(std::max<int64_t>(ticksPerSecond, 1))
{
}

Game::StepPlan Game::FixedStepClock::Advance(int64_t elapsedTicks)
{
    // 창이 오래 멈춘 뒤(최소화, 디버거)에도 곱셈이 넘치지 않게 한 번에 1시간까지만 더한다. 그만큼은 어차피 maxSteps가 버린다.
    const int64_t elapsed = std::clamp<int64_t>(elapsedTicks, 0, m_ticksPerSecond * 3600);
    m_accumulator += elapsed * static_cast<int64_t>(m_stepsPerSecond);

    StepPlan plan;
    const uint64_t available = static_cast<uint64_t>(m_accumulator / m_ticksPerSecond);
    uint64_t steps = available;
    if (m_maxSteps != 0 && steps > m_maxSteps)
    {
        plan.droppedSteps = steps - m_maxSteps;
        steps = m_maxSteps;
    }
    m_accumulator -= static_cast<int64_t>(available) * m_ticksPerSecond;
    plan.steps = static_cast<uint32_t>(steps);
    plan.alpha = Alpha();
    m_totalSteps += steps;
    m_totalDropped += plan.droppedSteps;
    return plan;
}

double Game::FixedStepClock::Alpha() const
{
    return static_cast<double>(m_accumulator) / static_cast<double>(m_ticksPerSecond);
}
