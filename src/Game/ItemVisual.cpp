#include "Game/ItemVisual.h"

#include <cmath>

namespace
{
    constexpr double kTwoPi = 6.283185307179586;

    // seconds를 period로 나눈 나머지의 위상 (0..2π). period가 0 이하면 0.
    double Phase(double seconds, float period)
    {
        if (period <= 0.0f)
        {
            return 0.0;
        }
        const double p = static_cast<double>(period);
        return std::fmod(seconds, p) / p * kTwoPi;
    }
}

double Game::RenderSimSeconds(uint64_t previousTick, uint64_t currentTick, double alpha, double stepSeconds)
{
    const double previous = static_cast<double>(previousTick);
    const double current = static_cast<double>(currentTick);
    return (previous + (current - previous) * alpha) * stepSeconds;
}

Game::ItemVisualPose Game::EvaluateItemVisual(const ItemVisualSettings& settings, double simSeconds, uint32_t index)
{
    const double offset = static_cast<double>(settings.phasePerItem) * static_cast<double>(index);
    ItemVisualPose pose;
    pose.yaw = static_cast<float>(std::fmod(Phase(simSeconds, settings.spinPeriodSeconds) + offset, kTwoPi));
    if (settings.hoverBase > 0.0f)
    {
        const double bob = std::sin(Phase(simSeconds, settings.bobPeriodSeconds) + offset);
        pose.lift = settings.hoverBase + settings.bobAmplitude * static_cast<float>(bob);
    }
    return pose;
}
