#include "Game/Character.h"

#include "Game/GameWorld.h"

#include <algorithm>
#include <cmath>

const char* Game::GroundMethodName(GroundMethod method)
{
    return method == GroundMethod::Probe ? "probe" : "hit-normal";
}

const char* Game::IntegratorName(Integrator integrator)
{
    return integrator == Integrator::Exact ? "exact" : "semi-implicit-euler";
}

Game::CharacterStepInfo Game::StepCharacter(CharacterBody& body, const CharacterMove& move, float dt, std::span<const Aabb> solids,
    const CharacterSettings& settings)
{
    using C = CharacterConstants;
    CharacterStepInfo info;

    // 수평: 입력으로 속도를 바로 정한다 (가속 없음, 공중에서도 같다). 몸은 이동 방향으로 돌린다.
    const float speed = move.sprint ? C::kSprintSpeed : C::kWalkSpeed;
    body.velocity.x = move.moveX * speed;
    body.velocity.z = move.moveZ * speed;
    if (move.moveX != 0.0f || move.moveZ != 0.0f)
    {
        const float target = std::atan2(move.moveX, move.moveZ);
        const float maxTurn = C::kFaceTurnSpeed * dt;
        body.yaw = WrapAngle(body.yaw + std::clamp(WrapAngle(target - body.yaw), -maxTurn, maxTurn));
    }

    // 수직: 접지 중 점프는 이번 스텝에 새로 누른 것만 (누르고 있어도 다시 뛰지 않는다).
    const bool wasGrounded = body.grounded;
    if (wasGrounded && move.jump)
    {
        body.velocity.y = C::kJumpSpeed;
        body.grounded = false;
        info.jumped = true;
    }
    float dy = 0.0f;
    if (settings.groundMethod == GroundMethod::Probe && body.grounded)
    {
        // probe 접지: 바닥을 누르지 않는다. 서 있으면 위치가 그대로다.
        body.velocity.y = 0.0f;
    }
    else
    {
        const float vy0 = body.velocity.y;
        const float vy1 = std::max(vy0 - C::kGravity * dt, -C::kMaxFallSpeed);
        dy = settings.integrator == Integrator::Exact ? 0.5f * (vy0 + vy1) * dt : vy1 * dt;
        body.velocity.y = vy1;
    }

    const Math::Vec3 delta{ body.velocity.x * dt, dy, body.velocity.z * dt };
    info.move = MoveBody(settings.moveMethod, body.position, body.velocity, C::kHalfExtents, delta, solids);

    if (settings.groundMethod == GroundMethod::Probe)
    {
        if (body.velocity.y > 0.0f)
        {
            body.grounded = false;
        }
        else
        {
            const SweepHit floor = SweepAabb(body.position, C::kHalfExtents, Math::Vec3(0.0f, -C::kGroundProbe, 0.0f), solids);
            body.grounded = floor.hit && floor.normal.y > 0.0f;
        }
    }
    else
    {
        body.grounded = info.move.hitGround && body.velocity.y <= 0.0f;
    }
    if (body.grounded)
    {
        body.velocity.y = 0.0f;
    }
    info.landed = !wasGrounded && body.grounded;
    return info;
}
