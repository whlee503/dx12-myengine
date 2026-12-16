// 캐릭터 애니메이션 상태 머신 (src/Game/CharacterAnim, M10-4, 결정 0077·0078): 속도 파라미터, 거리 기반 위상, 점프·착지 가중치,
// 순간이동·재시작에서 되돌림, 해시 포함, 렌더 보간. 에셋 없이 돈다 (에셋으로 보폭을 다시 재는 것은 AnimBlendTests).
#include "Game/CharacterAnim.h"
#include "Game/GameWorld.h"
#include "Game/Level.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>

namespace
{
    using Game::AnimConstants;
    using Game::AnimStateKind;

    constexpr float kDt = 1.0f / 120.0f;

    Game::TickInput Held(uint32_t buttons)
    {
        Game::TickInput input;
        input.buttons = buttons;
        return input;
    }

    Game::TickInput Press(uint32_t button, uint32_t held = 0)
    {
        Game::TickInput input;
        input.buttons = button | held;
        input.pressed = button;
        return input;
    }

    void StepN(Game::WorldState& state, uint32_t count, const Game::TickInput& input = {})
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            Game::StepWorld(state, input, kDt);
        }
    }

    AnimStateKind Kind(const Game::WorldState& state)
    {
        return Game::BlendAnim(state.anim, state.anim, state.tick, state.tick, state.player.grounded != 0, 1.0, kDt, false, true).kind;
    }
}

TEST_CASE("anim: standing at spawn stays idle without a landing")
{
    Game::WorldState state = Game::InitialWorld();
    StepN(state, 240);
    CHECK(state.player.grounded == 1);
    CHECK(state.anim.speed == 0.0f);
    CHECK(state.anim.phase == 0.0f);
    CHECK(state.anim.air == 0.0f);
    // 시작 위치는 바닥 위 kSkin이라 첫 스텝에 접지한다: 떠 있던 시간이 없으니 착지가 아니다.
    CHECK(state.anim.land == 0.0f);
    CHECK(Kind(state) == AnimStateKind::Idle);
}

TEST_CASE("anim: walking reaches 4 m/s in 0.1 s and the phase follows the distance")
{
    Game::WorldState state = Game::InitialWorld();
    StepN(state, 2);
    const float x0 = state.player.position.x;
    // 12 스텝 = 0.1 s: 가속 한계 40 m/s²로 0 → 4 m/s.
    StepN(state, 12, Held(Game::kButtonForward));
    CHECK(state.anim.speed == doctest::Approx(4.0f).epsilon(1e-5));
    CHECK(Kind(state) == AnimStateKind::Walk);
    StepN(state, 48, Held(Game::kButtonForward));
    const float distance = state.player.position.x - x0;
    CHECK(distance == doctest::Approx(4.0f * 60.0f * kDt).epsilon(1e-4));
    // 위상 = 간 거리 / 보폭 (한 주기 안).
    const float cycles = distance / AnimConstants::kRunStride;
    CHECK(state.anim.phase == doctest::Approx(cycles - std::floor(cycles)).epsilon(1e-3));
}

TEST_CASE("anim: sprint is the sprint state, and running into a wall returns to idle")
{
    Game::WorldState state = Game::InitialWorld();
    StepN(state, 2);
    StepN(state, 24, Held(Game::kButtonForward | Game::kButtonSprint));
    CHECK(state.anim.speed == doctest::Approx(8.0f).epsilon(1e-5));
    CHECK(Kind(state) == AnimStateKind::Sprint);

    // 뒤(-X)로 걸으면 끝 벽(난간)에 막힌다: 입력은 4 m/s지만 실제 이동이 0이라 대기로 돌아간다.
    Game::WorldState back = Game::InitialWorld();
    StepN(back, 120, Held(Game::kButtonBack));
    const float x = back.player.position.x;
    StepN(back, 24, Held(Game::kButtonBack));
    CHECK(back.player.position.x == x);
    CHECK(back.anim.speed == 0.0f);
    CHECK(Kind(back) == AnimStateKind::Idle);
}

TEST_CASE("anim: jump goes takeoff -> air -> land, and the land clip is held longer when standing")
{
    Game::WorldState state = Game::InitialWorld();
    StepN(state, 2);
    StepN(state, 1, Press(Game::kButtonJump));
    CHECK(state.player.grounded == 0);
    CHECK(state.anim.jumped == 1);
    CHECK(state.anim.airSteps == 1);
    CHECK(Kind(state) == AnimStateKind::Takeoff);
    // 공중 가중치는 0.1 s에 1.
    StepN(state, 11);
    CHECK(state.anim.air == doctest::Approx(1.0f));
    StepN(state, 30);
    CHECK(Kind(state) == AnimStateKind::Air);
    // 체공 0.77 s (결정 0056): 착지까지 돌린다.
    uint32_t steps = 0;
    while (state.player.grounded == 0 && steps < 240)
    {
        StepN(state, 1);
        ++steps;
    }
    REQUIRE(state.player.grounded == 1);
    CHECK(state.anim.landSteps == 1);
    CHECK(state.anim.landing == 1);
    CHECK(state.anim.jumped == 0);
    StepN(state, 12);
    CHECK(state.anim.land == doctest::Approx(1.0f));
    CHECK(state.anim.air == doctest::Approx(0.0f));
    CHECK(Kind(state) == AnimStateKind::Land);
    // 서 있으면 0.55 s 동안 유지, 그 뒤 0.25 s에 걸쳐 내려간다.
    // landSteps 13 → 65 (0.54 s).
    StepN(state, static_cast<uint32_t>(std::lround(AnimConstants::kLandHoldStanding / kDt)) - 14);
    CHECK(state.anim.land == doctest::Approx(1.0f));
    StepN(state, 2);
    CHECK(state.anim.landing == 0);
    CHECK(state.anim.land < 1.0f);
    StepN(state, 31);
    CHECK(state.anim.land == 0.0f);
    CHECK(Kind(state) == AnimStateKind::Idle);

    // 걸으면서 착지하면 0.12 s만 유지한다. 구멍(x -1.0)에 닿기 전에 끝나도록 끝 벽 가까이에서 뛴다.
    Game::WorldState moving = Game::InitialWorld();
    moving.player.position.x = -5.6f;
    StepN(moving, 2);
    StepN(moving, 1, Press(Game::kButtonJump, Game::kButtonForward));
    while (moving.player.grounded == 0)
    {
        StepN(moving, 1, Held(Game::kButtonForward));
    }
    StepN(moving, static_cast<uint32_t>(std::lround(AnimConstants::kLandHoldMoving / kDt)) + 1, Held(Game::kButtonForward));
    CHECK(moving.anim.landing == 0);
    StepN(moving, 20, Held(Game::kButtonForward));
    CHECK(moving.player.grounded == 1);
    CHECK(moving.anim.land < 0.5f);
    CHECK(Kind(moving) == AnimStateKind::Walk);
}

TEST_CASE("anim: walking off a ledge is air without takeoff")
{
    // 시작에서 +X로 걸으면 구멍(x -1.0)에 떨어진다.
    Game::WorldState state = Game::InitialWorld();
    StepN(state, 2);
    uint32_t steps = 0;
    while (state.player.grounded == 1 && steps < 600)
    {
        StepN(state, 1, Held(Game::kButtonForward));
        ++steps;
    }
    REQUIRE(state.player.grounded == 0);
    CHECK(state.anim.jumped == 0);
    StepN(state, 12, Held(Game::kButtonForward));
    CHECK(Kind(state) == AnimStateKind::Air);
}

TEST_CASE("anim: falling out resets the anim state, restart starts from the initial anim state, and the hash includes it")
{
    Game::WorldState state = Game::InitialWorld();
    StepN(state, 2);
    // 구멍에 떨어져 시작 위치로 되돌아오는 스텝까지.
    const uint32_t teleports = state.player.teleports;
    uint32_t steps = 0;
    while (state.player.teleports == teleports && steps < 1200)
    {
        StepN(state, 1, Held(Game::kButtonForward));
        ++steps;
    }
    REQUIRE(state.player.teleports == teleports + 1);
    CHECK(state.anim.speed == 0.0f);
    CHECK(state.anim.phase == 0.0f);
    CHECK(state.anim.air == 0.0f);
    CHECK(state.anim.airSteps == 0);

    // 해시에 들어간다: 애니메이션 값만 다른 두 상태의 해시가 다르다.
    Game::WorldState a = Game::InitialWorld();
    Game::WorldState b = a;
    b.anim.phase = 0.25f;
    CHECK(Game::HashWorld(a) != Game::HashWorld(b));
    b = a;
    b.anim.landing = 1;
    CHECK(Game::HashWorld(a) != Game::HashWorld(b));

    // 재시작: 애니메이션도 처음 상태.
    Game::WorldState play = Game::InitialWorld(Game::GamePhase::Playing, 0.0f, kDt);
    StepN(play, 30, Held(Game::kButtonForward | Game::kButtonSprint));
    CHECK(play.anim.speed > 0.0f);
    StepN(play, 1, Press(Game::kButtonRestart));
    Game::WorldState fresh = Game::InitialWorld(Game::GamePhase::Playing, 0.0f, kDt);
    CHECK(play.anim.speed == fresh.anim.speed);
    CHECK(play.anim.phase == fresh.anim.phase);
    CHECK(play.anim.landSteps == fresh.anim.landSteps);
}

TEST_CASE("anim: render blend wraps the phase, restarts clip times and ignores cut frames")
{
    Game::AnimState previous;
    Game::AnimState current;
    previous.phase = 0.95f;
    current.phase = 0.05f;
    previous.speed = 4.0f;
    current.speed = 8.0f;
    previous.airSteps = 10;
    current.airSteps = 11;
    previous.landSteps = 40;
    current.landSteps = 1;
    const Game::AnimPose half = Game::BlendAnim(previous, current, 100, 101, false, 0.5, kDt, true, false);
    CHECK(std::fmin(half.phase, 1.0f - half.phase) < 1e-5f);
    CHECK(half.speed == doctest::Approx(6.0f));
    CHECK(half.airSeconds == doctest::Approx(10.5f * kDt));
    // 착지 클립이 새로 시작했다: 보간하지 않고 current.
    CHECK(half.landSeconds == doctest::Approx(1.0f * kDt));
    CHECK(half.idleSeconds == doctest::Approx(100.5f * kDt));

    const Game::AnimPose cut = Game::BlendAnim(previous, current, 100, 101, false, 0.5, kDt, true, true);
    CHECK(cut.phase == doctest::Approx(0.05f));
    CHECK(cut.speed == doctest::Approx(8.0f));
    CHECK(cut.idleSeconds == doctest::Approx(101.0f * kDt));
}

TEST_CASE("anim: the same step input gives the same anim state (determinism)")
{
    Game::WorldState a = Game::InitialWorld();
    Game::WorldState b = Game::InitialWorld();
    for (uint32_t i = 0; i < 900; ++i)
    {
        const uint32_t buttons = (i / 90) % 3 == 0 ? Game::kButtonForward : (i / 90) % 3 == 1 ? Game::kButtonRight | Game::kButtonSprint : 0;
        const Game::TickInput input = i % 150 == 10 ? Press(Game::kButtonJump, buttons) : Held(buttons);
        Game::StepWorld(a, input, kDt);
        Game::StepWorld(b, input, kDt);
    }
    CHECK(Game::HashWorld(a) == Game::HashWorld(b));
    CHECK(std::memcmp(&a.anim, &b.anim, sizeof(Game::AnimState)) == 0);
}
