#pragma once

#include "Game/Level.h"
#include "Game/TickInput.h"
#include "Math/Vector.h"

#include <cstdint>
#include <span>

// 규칙 경로 따라가기 (M11-2, 결정 0084: 0063의 직선 경로를 넓힘). 레벨 표의 웨이포인트(LevelData::route)를 차례로 따라가며
// 이동 키(W, 질주 Shift), 점프, 카메라를 돌릴 각을 정한다. 이동 방향은 카메라 yaw 기준이라(결정 0056) 방향은 카메라를 돌려서 맞춘다.
//
// 상태를 보고 입력을 정하는 닫힌 고리다. 두 곳이 같은 코드를 쓴다:
// - 자동 입력 demo (AutoInput.cpp): 게임이 프레임마다 알려 주는 상태(PublishState)로 부르고, 돌릴 각을 마우스 X 메시지로 보낸다.
//   상태가 한두 프레임 늦으므로 각의 일부(이득 0.5)만 보낸다.
// - 테스트의 월드 안 경로 (tests/GameRulesTests.cpp, tests/LevelTests.cpp): 스텝마다 월드 상태로 부르고, 각을 그 스텝의 mouseDx로 넣는다.
//
// 규칙:
// - 웨이포인트에 kReachRadius 안으로 들어가면 다음으로 넘어간다. 점프 점(kRouteJump)은 그 점을 지나는 평면(앞 점 → 이 점 방향에 수직)을
//   kPassRadius 안에서 넘어도 지난 것으로 본다 (그레이박스의 "x ≥ −1.9에서 점프"와 같다). 점프 점을 지나면 땅에 있을 때 한 번 뛴다.
// - 방향 오차가 kWalkAngle보다 크면 서서 카메라만 돌린다 (공중에서는 앞으로 계속). 곧게 향하고 남은 거리가 kSprintDistance보다 길면 질주.
//   점프 점으로 가는 길과 점프 점 다음(오른 물체 위)은 걷는다 (도약 거리를 걷기 기준으로).
// - 앞으로 누르는데 땅에서 kStuckSeconds 동안 kStuckDistance도 못 가면 점프한다 (점프 키를 잃었거나 물체 옆면에 막힘: 누른 채 뛰면 옆면을
//   따라 올라가 위에 선다).
namespace Game
{
    struct RouteConstants
    {
        // 아이템 판정 거리(캐릭터 반폭 0.3 + 아이템 반변 0.18 = 0.48 m)보다 작게: 아이템 자리의 웨이포인트를 지나면 반드시 모은다.
        static constexpr float kReachRadius = 0.4f;
        static constexpr float kPassRadius = 1.0f;
        static constexpr float kWalkAngle = 0.5f;    // rad
        static constexpr float kSprintAngle = 0.15f; // rad
        static constexpr float kSprintDistance = 2.5f;
        static constexpr float kStuckSeconds = 0.4f;
        static constexpr float kStuckDistance = 0.05f;
    };

    struct RouteSteer
    {
        bool forward = false;
        bool sprint = false;
        // 이번에 새로 누를 점프.
        bool jump = false;
        // 카메라 yaw를 돌릴 각 (rad, 다음 웨이포인트 방향과의 오차). 부르는 쪽이 이득과 한계를 정해 마우스 X로 바꾼다 (RouteMouseCounts).
        float turn = 0.0f;
        // 웨이포인트를 다 지났다.
        bool finished = false;
    };

    class RouteFollower
    {
    public:
        RouteFollower() = default;
        explicit RouteFollower(std::span<const RouteWaypoint> route) { Reset(route); }

        void Reset(std::span<const RouteWaypoint> route);
        // position: 캐릭터 중심, viewYaw: 카메라 yaw, dtSeconds: 앞 호출 뒤 지난 시간 (막힘 판정).
        RouteSteer Update(const Math::Vec3& position, float viewYaw, bool grounded, float dtSeconds);

        uint32_t Next() const { return m_next; }
        uint32_t WaypointJumps() const { return m_waypointJumps; }
        uint32_t StuckJumps() const { return m_stuckJumps; }

    private:
        std::span<const RouteWaypoint> m_route;
        uint32_t m_next = 0;
        bool m_started = false;
        // 지금 구간의 시작 (앞 웨이포인트, 처음에는 시작 위치)과 그 점의 플래그.
        float m_fromX = 0.0f;
        float m_fromZ = 0.0f;
        uint8_t m_fromFlags = 0;
        bool m_pendingJump = false;
        Math::Vec3 m_anchor;
        float m_stuckSeconds = 0.0f;
        uint32_t m_waypointJumps = 0;
        uint32_t m_stuckJumps = 0;
    };

    // 돌릴 각을 마우스 X 카운트로: turn × gain을 ±maxRadians로 자르고 카운트당 yaw(WorldConstants::kMouseYawPerCount)로 나눠 반올림.
    int32_t RouteMouseCounts(float turn, float gain, float maxRadians);

    // 월드 안 경로 (테스트): 한 스텝의 입력으로. 상태를 스텝마다 보므로 돌릴 각을 다 보낸다 (이득 1, 한 스텝 0.3 rad까지).
    TickInput RouteTickInput(const RouteSteer& steer);
}
