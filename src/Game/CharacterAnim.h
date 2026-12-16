#pragma once

#include "Math/Vector.h"

#include <cstdint>

// 캐릭터 애니메이션 상태 머신의 시뮬레이션 쪽 (M10-4, 결정 0077·0078).
//
// 상태 머신의 값(속도 파라미터, 달리기 주기 위상, 공중·착지 가중치, 클립 시간)은 시뮬레이션 상태(WorldState::anim)다. 120 Hz 스텝에서
// 캐릭터 이동 결과만 보고 진행하고, 해시에 들어간다. 에셋(Mannequiny)을 읽지 않는다: 클립 길이와 보폭은 아래 상수이고,
// 렌더 쪽(CharacterAnimator)이 이 값으로 포즈를 샘플링·블렌딩한다. 그래서 씬·에셋 없이 재생해도 같은 해시가 나온다.
//
// 상태 (표시 이름은 AnimStateName):
//   대기(idle) ↔ 걷기(4 m/s) ↔ 질주(8 m/s): 수평 속도. 걷기·질주는 같은 run 클립을 재생 속도만 바꿔 쓴다 (walk 클립이 없다).
//     위상은 실제로 간 수평 거리 / 한 주기 보폭이라, 발이 미끄러지지 않는 재생 속도가 속도마다 자동으로 나온다.
//     대기 ↔ 이동은 속도 파라미터(speed, 가속 제한으로 부드럽게)로 idle과 run을 섞는다.
//   도약(takeoff) → 공중(air): 점프한 스텝부터 air 가중치가 오르고, 공중 시간으로 도약 클립 → 공중 클립을 고른다.
//   착지(land): 접지한 스텝부터 land 가중치가 오르고 착지 클립을 처음부터 재생한다. 움직이면 짧게 끊는다.
namespace Game
{
    struct AnimConstants
    {
        // 메시 배율: Mannequiny(키 1.79 m)를 0.7배(키 1.25 m)로 줄여 충돌 상자 높이 1.26 m에 맞춘다 (M11-2 결정 0083, 0079를 대체). 렌더 쪽 world 행렬이 쓰고,
        // 보폭이 이 배율을 따르므로 시뮬레이션 상수다.
        static constexpr float kMeshScale = 0.7f;
        // Mannequiny run 클립 한 주기(0.6 s, 두 걸음)에 모델 공간에서 가는 거리. 접지한 발 관절(ball.l/r, 최저점 + 2 cm 안)이 뒤로 가는
        // 평균 속도 6.963 m/s × 0.6 s (myengine_asset_info --anim-stats, 결정 0078). tests/AnimBlendTests.cpp가 에셋으로 다시 잰다.
        static constexpr float kRunStrideModel = 4.178f;
        // 게임 world의 보폭 (2.925 m): 위상 = 간 거리 / 이 값. 걷기 재생 0.82배, 질주 1.64배.
        static constexpr float kRunStride = kRunStrideModel * kMeshScale;
        // 속도 파라미터의 가속 한계 (m/s²): 0 → 4 m/s가 0.1 s. 입력은 속도를 바로 정하므로(결정 0056) 애니메이션만 부드럽게 한다.
        static constexpr float kSpeedRate = 40.0f;
        // idle ↔ run 가중치가 1이 되는 속도 (걷기 속도).
        static constexpr float kFullRunSpeed = 4.0f;
        // 공중 가중치: 떠오르는 데 0.1 s, 착지에서 내려가는 데 0.08 s.
        static constexpr float kAirFadeIn = 0.1f;
        static constexpr float kAirFadeOut = 0.08f;
        // 착지 가중치: 오르는 데 0.06 s, 내려가는 데 0.25 s. 서 있으면 착지 클립을 kLandHoldStanding 동안, 움직이면 kLandHoldMoving 동안 유지한다.
        static constexpr float kLandFadeIn = 0.06f;
        static constexpr float kLandFadeOut = 0.25f;
        static constexpr float kLandHoldStanding = 0.55f;
        static constexpr float kLandHoldMoving = 0.12f;
        // 움직임으로 보는 속도 파라미터 (m/s).
        static constexpr float kMovingSpeed = 0.5f;
        // 이만큼 넘게 떠 있다가 접지해야 착지 클립을 켠다 (낮은 단 0.45 m에서 걸어 떨어지면 0.24 s).
        static constexpr float kMinAirForLand = 0.1f;
        // 도약 클립(air_jump_anticipation) 길이. 이 시간이 지나면 공중 클립으로 넘어간다.
        static constexpr float kTakeoffSeconds = 0.2333f;
        // 질주로 보는 속도 파라미터 (걷기와 질주 사이).
        static constexpr float kSprintSpeed = 6.0f;
    };

    struct AnimState
    {
        float speed = 0.0f;     // 속도 파라미터 (m/s): 실제 수평 속도를 kSpeedRate로 따라간다
        float phase = 0.0f;     // run 주기 위상 [0, 1): 실제로 간 수평 거리 / kRunStride
        float air = 0.0f;       // 공중 포즈 가중치 [0, 1]
        float land = 0.0f;      // 착지 클립 가중치 [0, 1]
        uint32_t airSteps = 0;  // 땅을 떠난 뒤 스텝 수 (접지 중 0)
        uint32_t landSteps = 0; // 접지한 뒤 스텝 수 (착지 클립 재생 시간)
        uint32_t jumped = 0;    // 이번 공중이 점프로 시작했나 (1) 떨어져 시작했나 (0)
        uint32_t landing = 0;   // 착지 클립을 유지하는 중 (1)
    };

    // 표시용 상태 이름 (HUD, 로그). 상태 머신의 값에서 정한다.
    enum class AnimStateKind : uint8_t
    {
        Idle,
        Walk,
        Sprint,
        Takeoff,
        Air,
        Land,
    };

    const char* AnimStateName(AnimStateKind kind);

    // 한 스텝 진행. before/after는 이 스텝의 캐릭터 이동 전후 위치, grounded는 이동 뒤 접지, jumped는 이 스텝에 점프했나.
    void StepAnim(AnimState& anim, const Math::Vec3& before, const Math::Vec3& after, bool grounded, bool jumped, float dt);

    // 렌더 자세: 스텝 사이를 보간한 값과 클립 시간(초).
    struct AnimPose
    {
        float speed = 0.0f;
        float phase = 0.0f;
        float air = 0.0f;
        float land = 0.0f;
        float airSeconds = 0.0f;
        float landSeconds = 0.0f;
        float idleSeconds = 0.0f; // idle 클립 재생 시간 (월드 tick)
        bool jumped = false;
        bool grounded = true;
        AnimStateKind kind = AnimStateKind::Idle;
    };

    AnimStateKind ClassifyAnim(const AnimPose& pose);

    // previous ↔ current를 alpha로 섞는다. cut이면(순간이동, 재시작) current만 쓴다. 위상은 짧은 쪽으로 감는다.
    // 클립 시간은 스텝 수가 줄었으면(새로 시작) current 그대로다.
    AnimPose BlendAnim(const AnimState& previous, const AnimState& current, uint64_t previousTick, uint64_t currentTick, bool grounded,
                       double alpha, float stepSeconds, bool interpolate, bool cut);
}
