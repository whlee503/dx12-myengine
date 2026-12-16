#include "Game/Route.h"

#include "Game/GameWorld.h"

#include <algorithm>
#include <cmath>

void Game::RouteFollower::Reset(std::span<const RouteWaypoint> route)
{
    *this = RouteFollower();
    m_route = route;
}

Game::RouteSteer Game::RouteFollower::Update(const Math::Vec3& position, float viewYaw, bool grounded, float dtSeconds)
{
    using C = RouteConstants;
    if (!m_started)
    {
        m_started = true;
        m_fromX = position.x;
        m_fromZ = position.z;
        m_anchor = position;
    }
    // 지난 웨이포인트를 넘긴다 (한 번에 여럿을 지날 수 있다).
    while (m_next < m_route.size())
    {
        const RouteWaypoint& point = m_route[m_next];
        const float dx = point.x - position.x;
        const float dz = point.z - position.z;
        const float distance = std::sqrt(dx * dx + dz * dz);
        bool reached = distance < C::kReachRadius;
        if (!reached && (point.flags & kRouteJump) != 0 && distance < C::kPassRadius)
        {
            const float sx = point.x - m_fromX;
            const float sz = point.z - m_fromZ;
            // 앞 점 → 이 점 방향으로 이 점을 넘었나.
            reached = (position.x - point.x) * sx + (position.z - point.z) * sz >= 0.0f;
        }
        if (!reached)
        {
            break;
        }
        if ((point.flags & kRouteJump) != 0)
        {
            m_pendingJump = true;
        }
        m_fromX = point.x;
        m_fromZ = point.z;
        m_fromFlags = point.flags;
        ++m_next;
    }

    RouteSteer steer;
    if (m_pendingJump && grounded)
    {
        steer.jump = true;
        m_pendingJump = false;
        ++m_waypointJumps;
    }
    if (m_next >= m_route.size())
    {
        steer.finished = true;
        return steer;
    }
    const RouteWaypoint& target = m_route[m_next];
    const float dx = target.x - position.x;
    const float dz = target.z - position.z;
    const float distance = std::sqrt(dx * dx + dz * dz);
    // yaw 0 = +Z, forward = (sin yaw, cos yaw) (GameWorld.cpp의 이동 방향과 같다).
    const float error = WrapAngle(std::atan2(dx, dz) - viewYaw);
    steer.turn = error;
    steer.forward = std::abs(error) < C::kWalkAngle || !grounded;
    const bool climbing = (target.flags & kRouteJump) != 0 || (m_fromFlags & kRouteJump) != 0;
    steer.sprint = steer.forward && grounded && !climbing && std::abs(error) < C::kSprintAngle && distance > C::kSprintDistance;

    // 막힘: 땅에서 앞으로 누르는데 거의 못 간다 → 점프.
    if (steer.forward && grounded && !steer.jump)
    {
        const Math::Vec3 moved = position - m_anchor;
        if (moved.x * moved.x + moved.z * moved.z > C::kStuckDistance * C::kStuckDistance)
        {
            m_anchor = position;
            m_stuckSeconds = 0.0f;
        }
        else
        {
            m_stuckSeconds += dtSeconds;
            if (m_stuckSeconds >= C::kStuckSeconds)
            {
                steer.jump = true;
                m_stuckSeconds = 0.0f;
                ++m_stuckJumps;
            }
        }
    }
    else
    {
        m_anchor = position;
        m_stuckSeconds = 0.0f;
    }
    return steer;
}

Game::TickInput Game::RouteTickInput(const RouteSteer& steer)
{
    TickInput input;
    input.buttons = (steer.forward ? kButtonForward : 0u) | (steer.sprint ? kButtonSprint : 0u) | (steer.jump ? kButtonJump : 0u);
    input.pressed = steer.jump ? kButtonJump : 0u;
    input.mouseDx = RouteMouseCounts(steer.turn, 1.0f, 0.3f);
    return input;
}

int32_t Game::RouteMouseCounts(float turn, float gain, float maxRadians)
{
    const float radians = std::clamp(turn * gain, -maxRadians, maxRadians);
    return static_cast<int32_t>(std::lround(radians / WorldConstants::kMouseYawPerCount));
}
