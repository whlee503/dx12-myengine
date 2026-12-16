#include "Game/CharacterAnim.h"

#include <algorithm>
#include <cmath>

namespace
{
    using C = Game::AnimConstants;
    // 스텝 수의 상한 (넘치지 않게, 120 Hz에서 약 100일).
    constexpr uint32_t kMaxSteps = 1u << 30;

    float Approach(float value, float target, float maxDelta)
    {
        return value < target ? std::min(value + maxDelta, target) : std::max(value - maxDelta, target);
    }

    float Lerp(float a, float b, float t)
    {
        return a + (b - a) * t;
    }
}

const char* Game::AnimStateName(AnimStateKind kind)
{
    switch (kind)
    {
    case AnimStateKind::Walk: return "walk";
    case AnimStateKind::Sprint: return "sprint";
    case AnimStateKind::Takeoff: return "takeoff";
    case AnimStateKind::Air: return "air";
    case AnimStateKind::Land: return "land";
    default: return "idle";
    }
}

void Game::StepAnim(AnimState& anim, const Math::Vec3& before, const Math::Vec3& after, bool grounded, bool jumped, float dt)
{
    if (dt <= 0.0f)
    {
        return;
    }
    // 실제 수평 이동 (벽에 막히면 입력 속도보다 작다: 벽을 밀면 제자리 대기).
    const float dx = after.x - before.x;
    const float dz = after.z - before.z;
    const float distance = std::sqrt(dx * dx + dz * dz);
    const float speed = distance / dt;
    anim.speed = Approach(anim.speed, speed, C::kSpeedRate * dt);
    // 위상은 실제로 간 거리로 진행한다 (공중에서도: 착지 때 다리 위상이 이어진다).
    anim.phase += distance / C::kRunStride;
    anim.phase -= std::floor(anim.phase);

    if (jumped)
    {
        anim.jumped = 1;
        anim.airSteps = 0;
    }
    if (grounded)
    {
        // 착지: kMinAirForLand 넘게 떠 있다가 접지한 스텝. 착지 클립을 처음부터 재생한다 (probe가 한 스텝 놓친 깜박임은 착지가 아니다).
        if (static_cast<float>(anim.airSteps) * dt >= C::kMinAirForLand)
        {
            anim.landSteps = 0;
            anim.landing = 1;
        }
        anim.airSteps = 0;
        anim.jumped = 0;
        anim.landSteps = std::min(anim.landSteps + 1, kMaxSteps);
        anim.air = Approach(anim.air, 0.0f, dt / C::kAirFadeOut);
        // 착지 클립을 유지하는 시간: 서 있으면 길게, 움직이면 짧게. 지나면 끝내고(다시 켜지 않음) 가중치를 내린다.
        const float hold = anim.speed > C::kMovingSpeed ? C::kLandHoldMoving : C::kLandHoldStanding;
        if (anim.landing != 0 && static_cast<float>(anim.landSteps) * dt < hold)
        {
            anim.land = Approach(anim.land, 1.0f, dt / C::kLandFadeIn);
        }
        else
        {
            anim.landing = 0;
            anim.land = Approach(anim.land, 0.0f, dt / C::kLandFadeOut);
        }
    }
    else
    {
        anim.airSteps = std::min(anim.airSteps + 1, kMaxSteps);
        anim.landing = 0;
        anim.air = Approach(anim.air, 1.0f, dt / C::kAirFadeIn);
        anim.land = Approach(anim.land, 0.0f, dt / C::kAirFadeIn);
    }
}

Game::AnimStateKind Game::ClassifyAnim(const AnimPose& pose)
{
    if (!pose.grounded || pose.air > 0.5f)
    {
        return pose.jumped && pose.airSeconds < AnimConstants::kTakeoffSeconds ? AnimStateKind::Takeoff : AnimStateKind::Air;
    }
    if (pose.land > 0.5f)
    {
        return AnimStateKind::Land;
    }
    if (pose.speed < AnimConstants::kMovingSpeed)
    {
        return AnimStateKind::Idle;
    }
    return pose.speed < AnimConstants::kSprintSpeed ? AnimStateKind::Walk : AnimStateKind::Sprint;
}

Game::AnimPose Game::BlendAnim(const AnimState& previous, const AnimState& current, uint64_t previousTick, uint64_t currentTick, bool grounded,
                               double alpha, float stepSeconds, bool interpolate, bool cut)
{
    const AnimState& a = cut || !interpolate ? current : previous;
    const float t = cut || !interpolate ? 1.0f : static_cast<float>(alpha);
    AnimPose pose;
    pose.speed = Lerp(a.speed, current.speed, t);
    float dphase = current.phase - a.phase;
    dphase -= std::round(dphase);
    pose.phase = a.phase + dphase * t;
    pose.phase -= std::floor(pose.phase);
    pose.air = Lerp(a.air, current.air, t);
    pose.land = Lerp(a.land, current.land, t);
    // 클립 시간: 스텝 수가 이어지면 보간, 새로 시작했으면 current.
    const auto clipSeconds = [&](uint32_t before, uint32_t now) {
        const float steps = now >= before ? Lerp(static_cast<float>(before), static_cast<float>(now), t) : static_cast<float>(now);
        return steps * stepSeconds;
    };
    pose.airSeconds = clipSeconds(a.airSteps, current.airSteps);
    pose.landSeconds = clipSeconds(a.landSteps, current.landSteps);
    const uint64_t tick0 = cut || !interpolate ? currentTick : previousTick;
    pose.idleSeconds = static_cast<float>((static_cast<double>(tick0) + (static_cast<double>(currentTick) - static_cast<double>(tick0)) * t)
                                          * static_cast<double>(stepSeconds));
    pose.jumped = current.jumped != 0;
    pose.grounded = grounded;
    pose.kind = ClassifyAnim(pose);
    return pose;
}
