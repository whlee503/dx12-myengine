#pragma once

#include "Game/Character.h"
#include "Game/CharacterAnim.h"
#include "Game/Level.h"
#include "Game/TickInput.h"
#include "Math/Vector.h"

#include <cstdint>

// 게임 월드 (M9-2 결정 0053, 0054; M9-3 결정 0055~0057; M9-4 결정 0059~0061; M10-4 애니메이션 상태 결정 0077; M11-1 레벨 선택 결정 0081).
// 레벨(그레이박스 또는 Sponza 1층) 위의 3인칭 캐릭터, 카메라 자세, 떠서 도는 큐브, 아이템과 게임 상태 머신.
//
// 결정론 규칙: StepWorld는 (상태, TickInput, dt)와 상태가 가리키는 고정 레벨 표만 읽는다. 벽시계, 프레임 시간, 렌더 쪽 값, 난수를 읽지 않는다.
// 그래서 같은 실행 파일에서 같은 스텝 입력을 넣으면 프레임 페이싱(vsync, fif, 렌더 스레드)과 상관없이 비트 단위로 같은 상태가 된다.
// HashWorld는 그 상태를 비트 그대로 해시한다 (결정론 테스트, 입력 기록).
namespace Game
{
    struct BodyState
    {
        Math::Vec3 position;
        Math::Vec3 velocity;
        // y축 회전 (라디안, -π~π로 감는다). 0이면 +Z를 본다 (왼손 좌표, 결정 0005).
        float yaw = 0.0f;
        // 이번 스텝의 회전 속도 (rad/s). 외삽이 쓴다.
        float yawRate = 0.0f;
        uint32_t grounded = 0;
        // 순간이동(구역 밖으로 떨어져 되돌림) 횟수. 바뀐 스텝 사이는 보간하지 않고, 렌더 쪽은 프록시와 카메라를 cut한다.
        uint32_t teleports = 0;
    };

    // 3인칭 카메라의 자세 (결정 0057). 이동 방향이 카메라 yaw 기준이라 시뮬레이션 상태다.
    struct ViewState
    {
        float yaw = 0.0f;   // 카메라가 보는 수평 방향 (0 = +Z)
        float pitch = 0.0f; // 캐릭터를 내려다보는 각 (라디안, +면 위에서)
        float yawRate = 0.0f;
        float pitchRate = 0.0f;
    };

    // 게임 상태 머신 (결정 0060): Title → Playing → Cleared | Failed → (R) → Playing. Free는 규칙 없는 M9-3의 월드다
    // (아이템, 시간, 실패 없음. 떨어지면 시작 위치로 되돌린다): 캐릭터 테스트와 벤치가 쓴다.
    enum class GamePhase : uint8_t
    {
        Free,
        Title,
        Playing,
        Cleared,
        Failed,
    };

    enum class FailReason : uint8_t
    {
        None,
        Fell,
        TimeUp,
    };

    const char* GamePhaseName(GamePhase phase);
    const char* FailReasonName(FailReason reason);

    struct WorldState
    {
        uint64_t tick = 0;
        // 이 월드의 레벨 (결정 0081). 시작할 때 정하고 바뀌지 않는다 (재시작도 같은 레벨). HashWorld에는 넣지 않는다: 초당 스텝 수처럼
        // 한 실행의 상수이고 입력 기록 머리가 실어 나른다. 그래서 그레이박스 월드의 해시는 레벨 번호가 생기기 전(M10)과 같다.
        LevelId level = LevelId::Greybox;
        BodyState player;
        BodyState orbiter;
        float orbitAngle = 0.0f;
        ViewState view;
        // 규칙 (결정 0060, 0061): 전부 시뮬레이션 상태라 해시에 들어간다. 시간은 스텝 수로 센다.
        GamePhase phase = GamePhase::Free;
        FailReason failReason = FailReason::None;
        // 모은 아이템 (비트 i = GetLevel(level).items[i]).
        uint32_t collected = 0;
        // 제한 시간까지 남은 스텝. Playing에서만 줄고, 0이 되면 실패.
        uint32_t timeLeftSteps = 0;
        // 재시작 횟수.
        uint32_t restarts = 0;
        // 이번 월드의 제한 시간 (초, 레벨 값 또는 --time-limit). 스텝 수로는 start 때 dt로 바꾼다.
        float timeLimitSeconds = 0.0f;
        // 캐릭터 애니메이션 상태 머신 (M10-4, 결정 0077). 캐릭터 이동 뒤에 진행하고 해시에 들어간다.
        AnimState anim;
    };

    // 월드의 고정 값. 씬(Sponza)과 상관없이 정한다: 씬 없이 재생해도 같은 결과여야 한다. 캐릭터 값은 CharacterConstants.
    struct WorldConstants
    {
        static constexpr float kWalkSpeed = CharacterConstants::kWalkSpeed;
        static constexpr float kTurnSpeed = 2.5f;            // Q/E 카메라 회전, rad/s
        static constexpr float kMouseYawPerCount = 0.00175f; // rad / raw count (손 플레이로 0.0025의 70 %, 0057)
        static constexpr float kMousePitchPerCount = 0.00175f;
        static constexpr float kMinPitch = -0.35f;           // 아래에서 올려다보기 한계
        static constexpr float kMaxPitch = 1.2f;             // 위에서 내려다보기 한계
        static constexpr float kStartPitch = 0.35f;
        // 떠서 도는 큐브 (모션 벡터 확인용, 충돌하지 않는다). 벽(2.75 m) 위를 돈다.
        static constexpr Math::Vec3 kOrbitCenter{ 3.0f, 3.3f, 0.32f };
        static constexpr float kOrbitRadius = 1.2f;
        static constexpr float kOrbitSpeed = 1.2f;           // rad/s
        static constexpr float kOrbiterSize = 0.4f;
    };

    // timeLimitSeconds <= 0이면 레벨 값. phase는 Free(기본, 규칙 없음), Title(게임), Playing(--skip-title, 재시작).
    // Playing으로 시작하면 stepSeconds(스텝 길이)로 제한 시간을 스텝 수로 바꿔 둔다. level의 기본은 그레이박스다 (테스트·벤치의 기준 레벨).
    WorldState InitialWorld(GamePhase phase = GamePhase::Free, float timeLimitSeconds = 0.0f, float stepSeconds = 0.0f,
        LevelId level = LevelId::Greybox);
    // 아이템 수와 모은 수.
    uint32_t ItemCount(const WorldState& state);
    uint32_t CollectedCount(const WorldState& state);
    void StepWorld(WorldState& state, const TickInput& input, float dt);
    uint64_t HashWorld(const WorldState& state);

    // 렌더할 자세 (스텝 사이의 보간 또는 외삽 결과).
    struct BodyPose
    {
        Math::Vec3 position;
        float yaw = 0.0f;
        // 지금 스텝의 순간이동 횟수 (렌더 쪽 cut 판단).
        uint32_t teleports = 0;
    };

    struct ViewPose
    {
        float yaw = 0.0f;
        float pitch = 0.0f;
    };

    // 스텝 상태를 렌더 자세로 (결정 0053).
    enum class RenderBlend : uint8_t
    {
        // 앞 스텝과 지금 스텝 사이를 alpha로 섞는다. 화면은 지금 스텝보다 (1-alpha) 스텝, 벽시계보다 한 스텝 늦다 (기본).
        Interpolate,
        // 지금 스텝에서 속도로 alpha 스텝 앞을 내다본다. 늦지 않지만 입력이나 충돌로 속도가 바뀌면 지나쳤다 돌아온다.
        Extrapolate,
        // 지금 스텝 그대로 (비교용). 스텝이 없는 프레임은 멈추고 있는 프레임은 한꺼번에 움직인다.
        Current,
    };

    const char* RenderBlendName(RenderBlend blend);
    // 두 스텝 사이에 순간이동이 있으면 섞지 않고 지금 스텝을 낸다.
    BodyPose BlendBody(const BodyState& previous, const BodyState& current, double alpha, float stepSeconds, RenderBlend blend);
    ViewPose BlendView(const ViewState& previous, const ViewState& current, double alpha, float stepSeconds, RenderBlend blend);

    // -π~π로 감는다.
    float WrapAngle(float angle);
}
