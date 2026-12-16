#include "Game/GameWorld.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace
{
    constexpr float kPi = 3.14159265358979f;
    constexpr float kTwoPi = 2.0f * kPi;

    constexpr uint64_t kFnvOffset = 14695981039346656037ull;
    constexpr uint64_t kFnvPrime = 1099511628211ull;

    void HashBytes(uint64_t& hash, uint64_t value, int bytes)
    {
        for (int i = 0; i < bytes; ++i)
        {
            hash ^= (value >> (i * 8)) & 0xffu;
            hash *= kFnvPrime;
        }
    }

    void HashFloat(uint64_t& hash, float value)
    {
        HashBytes(hash, std::bit_cast<uint32_t>(value), 4);
    }

    void HashVec3(uint64_t& hash, const Math::Vec3& v)
    {
        HashFloat(hash, v.x);
        HashFloat(hash, v.y);
        HashFloat(hash, v.z);
    }

    void HashBody(uint64_t& hash, const Game::BodyState& body)
    {
        HashVec3(hash, body.position);
        HashVec3(hash, body.velocity);
        HashFloat(hash, body.yaw);
        HashFloat(hash, body.yawRate);
        HashBytes(hash, body.grounded, 4);
        HashBytes(hash, body.teleports, 4);
    }

    void HashRules(uint64_t& hash, const Game::WorldState& state)
    {
        HashBytes(hash, static_cast<uint64_t>(state.phase), 1);
        HashBytes(hash, static_cast<uint64_t>(state.failReason), 1);
        HashBytes(hash, state.collected, 4);
        HashBytes(hash, state.timeLeftSteps, 4);
        HashBytes(hash, state.restarts, 4);
        HashFloat(hash, state.timeLimitSeconds);
    }

    void HashAnim(uint64_t& hash, const Game::AnimState& anim)
    {
        HashFloat(hash, anim.speed);
        HashFloat(hash, anim.phase);
        HashFloat(hash, anim.air);
        HashFloat(hash, anim.land);
        HashBytes(hash, anim.airSteps, 4);
        HashBytes(hash, anim.landSteps, 4);
        HashBytes(hash, anim.jumped, 4);
        HashBytes(hash, anim.landing, 4);
    }

    void HashView(uint64_t& hash, const Game::ViewState& view)
    {
        HashFloat(hash, view.yaw);
        HashFloat(hash, view.pitch);
        HashFloat(hash, view.yawRate);
        HashFloat(hash, view.pitchRate);
    }

    // 시작(또는 되돌림) 위치: 바닥 위 kSkin. 접지는 첫 스텝의 probe가 정한다.
    void PlaceAtSpawn(Game::BodyState& player, const Game::LevelData& level)
    {
        player.position = level.spawn + Math::Vec3(0.0f, Game::CharacterConstants::kHalfExtents.y + Game::CollisionConstants::kSkin, 0.0f);
        player.velocity = Math::Vec3::Zero();
        player.yaw = level.spawnYaw;
        player.yawRate = 0.0f;
        player.grounded = 0;
    }

    uint32_t LimitSteps(float seconds, float dt)
    {
        return std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(seconds / dt)));
    }

    // 아이템 겹침 (결정 0059): Collision의 Overlaps로 캐릭터 AABB와 아이템 상자를 본다. 아이템 번호 순서로 본다 (결정론).
    void CollectItems(Game::WorldState& state, const Game::LevelData& level)
    {
        for (uint32_t i = 0; i < level.items.size(); ++i)
        {
            const uint32_t bit = 1u << i;
            if ((state.collected & bit) == 0 && Game::Overlaps(state.player.position, Game::CharacterConstants::kHalfExtents, Game::ItemBounds(level, i)))
            {
                state.collected |= bit;
            }
        }
    }

    void Fail(Game::WorldState& state, Game::FailReason reason)
    {
        state.phase = Game::GamePhase::Failed;
        state.failReason = reason;
    }

    // 재시작: 월드를 처음 상태로 되돌린다. 순간이동 횟수는 올려 렌더 쪽이 보간을 끊고 프록시와 카메라를 cut하게 한다 (결정 0061).
    // tick은 이어서 센다 (기록의 스텝 번호, 해시 비교). 레벨은 그대로다.
    void Restart(Game::WorldState& state, float dt)
    {
        Game::WorldState fresh = Game::InitialWorld(Game::GamePhase::Playing, state.timeLimitSeconds, dt, state.level);
        fresh.tick = state.tick;
        fresh.player.teleports = state.player.teleports + 1;
        fresh.orbiter.teleports = state.orbiter.teleports + 1;
        fresh.restarts = state.restarts + 1;
        state = fresh;
    }

    float Axis(uint32_t buttons, uint32_t positive, uint32_t negative)
    {
        return ((buttons & positive) != 0 ? 1.0f : 0.0f) - ((buttons & negative) != 0 ? 1.0f : 0.0f);
    }

    Math::Vec3 Lerp(const Math::Vec3& a, const Math::Vec3& b, float t)
    {
        return a + (b - a) * t;
    }
}

float Game::WrapAngle(float angle)
{
    angle = std::fmod(angle + kPi, kTwoPi);
    if (angle < 0.0f)
    {
        angle += kTwoPi;
    }
    return angle - kPi;
}

const char* Game::RenderBlendName(RenderBlend blend)
{
    switch (blend)
    {
    case RenderBlend::Interpolate: return "interpolate";
    case RenderBlend::Extrapolate: return "extrapolate";
    default: return "current";
    }
}

const char* Game::GamePhaseName(GamePhase phase)
{
    switch (phase)
    {
    case GamePhase::Title: return "title";
    case GamePhase::Playing: return "playing";
    case GamePhase::Cleared: return "cleared";
    case GamePhase::Failed: return "failed";
    default: return "free";
    }
}

const char* Game::FailReasonName(FailReason reason)
{
    switch (reason)
    {
    case FailReason::Fell: return "fell";
    case FailReason::TimeUp: return "time up";
    default: return "none";
    }
}

uint32_t Game::ItemCount(const WorldState& state)
{
    return static_cast<uint32_t>(GetLevel(state.level).items.size());
}

uint32_t Game::CollectedCount(const WorldState& state)
{
    return static_cast<uint32_t>(std::popcount(state.collected));
}

Game::WorldState Game::InitialWorld(GamePhase phase, float timeLimitSeconds, float stepSeconds, LevelId level)
{
    const LevelData& data = GetLevel(level);
    WorldState state;
    state.level = level;
    state.phase = phase;
    state.timeLimitSeconds = timeLimitSeconds > 0.0f ? timeLimitSeconds : data.timeLimitSeconds;
    if (phase == GamePhase::Playing && stepSeconds > 0.0f)
    {
        state.timeLeftSteps = LimitSteps(state.timeLimitSeconds, stepSeconds);
    }
    PlaceAtSpawn(state.player, data);
    state.view.yaw = data.spawnYaw;
    state.view.pitch = WorldConstants::kStartPitch;
    state.orbiter.position = WorldConstants::kOrbitCenter + Math::Vec3(WorldConstants::kOrbitRadius, 0.0f, 0.0f);
    return state;
}

void Game::StepWorld(WorldState& state, const TickInput& input, float dt)
{
    // 상태 전이 (결정 0060): Title에서 Enter → 시작(월드는 그대로, 시간만 돈다). Playing에서 R, Cleared·Failed에서 R 또는 Enter → 재시작.
    if (state.phase != GamePhase::Free)
    {
        const bool restart = (input.pressed & kButtonRestart) != 0;
        const bool start = (input.pressed & kButtonStart) != 0;
        if (state.phase == GamePhase::Title && (start || restart))
        {
            // 전이한 스텝은 거기까지다 (재시작과 같다): 시간은 다음 스텝부터 센다.
            state.phase = GamePhase::Playing;
            state.timeLeftSteps = LimitSteps(state.timeLimitSeconds, dt);
            ++state.tick;
            return;
        }
        else if ((state.phase == GamePhase::Playing && restart) || ((state.phase == GamePhase::Cleared || state.phase == GamePhase::Failed) && (restart || start)))
        {
            Restart(state, dt);
            ++state.tick;
            return;
        }
    }
    const bool live = state.phase == GamePhase::Free || state.phase == GamePhase::Playing;
    const LevelData& level = GetLevel(state.level);

    // 카메라: 마우스 X와 Q/E로 yaw, 마우스 Y로 pitch (결정 0057). 이동 방향은 카메라 yaw 기준이다.
    ViewState& view = state.view;
    const float turn = static_cast<float>(input.mouseDx) * WorldConstants::kMouseYawPerCount
        + Axis(input.buttons, kButtonTurnRight, kButtonTurnLeft) * WorldConstants::kTurnSpeed * dt;
    view.yaw = WrapAngle(view.yaw + turn);
    view.yawRate = dt > 0.0f ? turn / dt : 0.0f;
    const float pitch = std::clamp(view.pitch + static_cast<float>(input.mouseDy) * WorldConstants::kMousePitchPerCount,
        WorldConstants::kMinPitch, WorldConstants::kMaxPitch);
    view.pitchRate = dt > 0.0f ? (pitch - view.pitch) / dt : 0.0f;
    view.pitch = pitch;

    // 캐릭터: W/S/A/D를 카메라 기준 방향으로, Space(새로 누름)로 점프 (결정 0056).
    BodyState& player = state.player;
    // 시작 화면과 끝난 뒤에는 캐릭터가 입력을 받지 않는다 (카메라는 돌릴 수 있다).
    const uint32_t moveButtons = live ? input.buttons : 0;
    const float forwardAxis = Axis(moveButtons, kButtonForward, kButtonBack);
    const float rightAxis = Axis(moveButtons, kButtonRight, kButtonLeft);
    const Math::Vec3 forward{ std::sin(view.yaw), 0.0f, std::cos(view.yaw) };
    const Math::Vec3 right{ std::cos(view.yaw), 0.0f, -std::sin(view.yaw) };
    Math::Vec3 move = forward * forwardAxis + right * rightAxis;
    const float moveLength = Math::Length(move);
    if (moveLength > 0.0f)
    {
        move = move / moveLength;
    }
    CharacterBody body{ player.position, player.velocity, player.yaw, player.grounded != 0 };
    const CharacterMove characterMove{ move.x, move.z, (moveButtons & kButtonSprint) != 0, live && (input.pressed & kButtonJump) != 0 };
    const Math::Vec3 before = player.position;
    const CharacterStepInfo step = StepCharacter(body, characterMove, dt, level.solids);
    // 애니메이션 상태 머신 (결정 0077): 이동 결과(간 거리, 접지, 점프)만 본다.
    StepAnim(state.anim, before, body.position, body.grounded, step.jumped, dt);
    player.position = body.position;
    player.velocity = body.velocity;
    player.yawRate = dt > 0.0f ? WrapAngle(body.yaw - player.yaw) / dt : 0.0f;
    player.yaw = body.yaw;
    player.grounded = body.grounded ? 1u : 0u;
    // 아이템 수집과 클리어 (결정 0059, 0060). 같은 스텝에 클리어와 낙하가 겹치면 클리어가 이긴다.
    if (state.phase == GamePhase::Playing)
    {
        CollectItems(state, level);
        if (CollectedCount(state) == level.items.size())
        {
            state.phase = GamePhase::Cleared;
        }
    }
    // 구역 밖으로 떨어졌다: 시작 위치로 되돌리고(순간이동: 렌더 쪽 cut), 플레이 중이면 실패.
    if (player.position.y < level.killY)
    {
        PlaceAtSpawn(player, level);
        ++player.teleports;
        // 순간이동: 애니메이션도 처음 상태로 (렌더 쪽은 cut으로 보간하지 않는다).
        state.anim = AnimState{};
        if (state.phase == GamePhase::Playing)
        {
            Fail(state, FailReason::Fell);
        }
    }
    // 제한 시간 (스텝 수). 이 스텝에서 끝나지 않았을 때만 센다.
    if (state.phase == GamePhase::Playing && state.timeLeftSteps > 0 && --state.timeLeftSteps == 0)
    {
        Fail(state, FailReason::TimeUp);
    }

    // 도는 큐브: 스텝마다 각을 더한다 (스텝 수에만 매인다).
    BodyState& orbiter = state.orbiter;
    state.orbitAngle = WrapAngle(state.orbitAngle + WorldConstants::kOrbitSpeed * dt);
    const float c = std::cos(state.orbitAngle);
    const float s = std::sin(state.orbitAngle);
    orbiter.position = WorldConstants::kOrbitCenter + Math::Vec3(WorldConstants::kOrbitRadius * c, 0.0f, WorldConstants::kOrbitRadius * s);
    orbiter.velocity = { -WorldConstants::kOrbitRadius * WorldConstants::kOrbitSpeed * s, 0.0f, WorldConstants::kOrbitRadius * WorldConstants::kOrbitSpeed * c };
    orbiter.yawRate = WorldConstants::kOrbitSpeed * 1.5f;
    orbiter.yaw = WrapAngle(orbiter.yaw + orbiter.yawRate * dt);

    ++state.tick;
}

uint64_t Game::HashWorld(const WorldState& state)
{
    uint64_t hash = kFnvOffset;
    // state.level은 넣지 않는다 (한 실행의 상수, 기록 머리에 있다. 결정 0081).
    HashBytes(hash, state.tick, 8);
    HashBody(hash, state.player);
    HashBody(hash, state.orbiter);
    HashFloat(hash, state.orbitAngle);
    HashView(hash, state.view);
    HashRules(hash, state);
    HashAnim(hash, state.anim);
    return hash;
}

Game::BodyPose Game::BlendBody(const BodyState& previous, const BodyState& current, double alpha, float stepSeconds, RenderBlend blend)
{
    const float t = static_cast<float>(alpha);
    if (previous.teleports != current.teleports)
    {
        blend = RenderBlend::Current;
    }
    switch (blend)
    {
    case RenderBlend::Interpolate:
        return { Lerp(previous.position, current.position, t), WrapAngle(previous.yaw + WrapAngle(current.yaw - previous.yaw) * t), current.teleports };
    case RenderBlend::Extrapolate:
        return { current.position + current.velocity * (t * stepSeconds), WrapAngle(current.yaw + current.yawRate * t * stepSeconds), current.teleports };
    default:
        return { current.position, current.yaw, current.teleports };
    }
}

Game::ViewPose Game::BlendView(const ViewState& previous, const ViewState& current, double alpha, float stepSeconds, RenderBlend blend)
{
    const float t = static_cast<float>(alpha);
    switch (blend)
    {
    case RenderBlend::Interpolate:
        return { WrapAngle(previous.yaw + WrapAngle(current.yaw - previous.yaw) * t), previous.pitch + (current.pitch - previous.pitch) * t };
    case RenderBlend::Extrapolate:
        return { WrapAngle(current.yaw + current.yawRate * t * stepSeconds),
            std::clamp(current.pitch + current.pitchRate * t * stepSeconds, WorldConstants::kMinPitch, WorldConstants::kMaxPitch) };
    default:
        return { current.yaw, current.pitch };
    }
}
