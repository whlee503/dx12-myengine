#pragma once

#include "Game/Collision.h"

#include <cstdint>
#include <span>

// 캐릭터 한 스텝: 수평 이동, 중력, 점프, 접지 판정 (M9-3, 결정 0056). 충돌은 Collision.h의 MoveBody다.
//
// 순서: (접지면) 점프 → 수직 속도 적분(등가속 정확식) → MoveBody(수평 + 수직을 한 번에 쓸기) → 접지 판정.
// 접지 판정 기본은 아래로 짧게 쓰는 probe다. 접지 중에는 중력을 더하지 않아 서 있는 동안 위치가 비트 단위로 그대로다.
namespace Game
{
    enum class GroundMethod : uint8_t
    {
        // 이동 뒤 아래로 kGroundProbe만큼 쓸어 바닥에 닿으면 접지 (기본, UE FindFloor와 같은 계열).
        Probe,
        // 이번 이동이 위를 향한 면에 닿았으면 접지 (비교용). 늘 중력을 더해 바닥을 눌러야 한다.
        HitNormal,
    };

    enum class Integrator : uint8_t
    {
        // 위치 += (앞 속도 + 뒤 속도)/2 · dt: 등가속에서 정확하다. 점프 높이가 스텝 길이와 상관없다 (기본).
        Exact,
        // 속도 += a·dt 뒤 위치 += 속도·dt (semi-implicit Euler, 비교용). 점프 높이가 스텝 길이에 따라 낮아진다.
        SemiImplicitEuler,
    };

    const char* GroundMethodName(GroundMethod method);
    const char* IntegratorName(Integrator integrator);

    struct CharacterConstants
    {
        // AABB 반크기: 0.6 × 1.26 × 0.6 m 상자 (M11-2, 결정 0083). 높이는 0.7배 Mannequiny(키 1.25 m)에 맞추고, 폭은 M9의 0.6 m 그대로다:
        // 0.7배 몸 관절이 대기 자세에서 몸 yaw 어디서나 0.22 m 안이라 표면까지 덮고, 가장 좁은 통로(팔각 받침과 벽 0.73 m)에 0.13 m 남는다.
        static constexpr Math::Vec3 kHalfExtents{ 0.3f, 0.63f, 0.3f };
        static constexpr float kWalkSpeed = 4.0f;   // m/s
        static constexpr float kSprintSpeed = 8.0f; // m/s
        // 점프 높이 1.1 m, 꼭대기까지 0.38 s: g = 2h/t², v0 = √(2gh).
        static constexpr float kGravity = 15.0f;    // m/s²
        static constexpr float kJumpSpeed = 5.744563f; // √(2 · 15 · 1.1)
        static constexpr float kMaxFallSpeed = 20.0f;  // m/s
        static constexpr float kGroundProbe = 0.01f;   // m (kSkin보다 크게)
        // 이동 방향으로 몸을 돌리는 속도 (rad/s).
        static constexpr float kFaceTurnSpeed = 12.0f;
    };

    struct CharacterBody
    {
        Math::Vec3 position; // AABB 중심
        Math::Vec3 velocity;
        float yaw = 0.0f;
        bool grounded = false;
    };

    struct CharacterMove
    {
        // 수평 이동 방향 (길이 0 또는 1).
        float moveX = 0.0f;
        float moveZ = 0.0f;
        bool sprint = false;
        // 이번 스텝에 새로 누른 점프 (TickInput::pressed).
        bool jump = false;
    };

    struct CharacterSettings
    {
        MoveMethod moveMethod = MoveMethod::Sweep;
        GroundMethod groundMethod = GroundMethod::Probe;
        Integrator integrator = Integrator::Exact;
    };

    struct CharacterStepInfo
    {
        MoveResult move;
        bool jumped = false;
        bool landed = false;
    };

    CharacterStepInfo StepCharacter(CharacterBody& body, const CharacterMove& move, float dt, std::span<const Aabb> solids,
        const CharacterSettings& settings = {});
}
