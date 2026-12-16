#pragma once

#include <cstdint>

// 고정 스텝 누적기 (M9-2, 결정 0053). 프레임마다 지난 시간을 더하고, 쌓인 만큼 고정 길이 스텝을 돌린다.
//
// - 누적은 (QPC tick × 초당 스텝 수) 단위의 정수다. 스텝 하나는 QPC 주파수만큼이다. 1/60 s가 QPC tick의 정수배가 아니어도
//   반올림 오차가 쌓이지 않는다 (10 MHz QPC에서 1/60 s = 166,666.67 tick).
// - 한 프레임의 스텝이 maxSteps를 넘으면 maxSteps만 돌리고 넘친 스텝은 버린다 (죽음의 나선 방지). 남은 한 스텝 안의 몫은 둔다.
//   버리면 시뮬레이션 시간이 벽시계보다 늦어진다 (느려 보인다). maxSteps가 0이면 제한하지 않는다 (측정 비교용).
// - alpha는 마지막 스텝 뒤 남은 몫 / 스텝 길이 (0 이상 1 미만). 렌더 보간이 쓴다.
namespace Game
{
    struct StepPlan
    {
        uint32_t steps = 0;
        // maxSteps 때문에 버린 스텝 수.
        uint64_t droppedSteps = 0;
        double alpha = 0.0;
    };

    class FixedStepClock
    {
    public:
        FixedStepClock(uint32_t stepsPerSecond, uint32_t maxSteps, int64_t ticksPerSecond);

        // 앞 프레임 뒤 지난 시간(QPC tick)을 더하고 이번 프레임의 스텝 수를 정한다.
        StepPlan Advance(int64_t elapsedTicks);

        uint32_t StepsPerSecond() const { return m_stepsPerSecond; }
        uint32_t MaxSteps() const { return m_maxSteps; }
        float StepSeconds() const { return 1.0f / static_cast<float>(m_stepsPerSecond); }
        double Alpha() const;
        uint64_t TotalSteps() const { return m_totalSteps; }
        uint64_t TotalDropped() const { return m_totalDropped; }

    private:
        uint32_t m_stepsPerSecond;
        uint32_t m_maxSteps;
        int64_t m_ticksPerSecond;
        int64_t m_accumulator = 0;
        uint64_t m_totalSteps = 0;
        uint64_t m_totalDropped = 0;
    };
}
