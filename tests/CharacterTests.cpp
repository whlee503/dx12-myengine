// 그레이박스 충돌과 캐릭터 (src/Game, M9-3, 결정 0055, 0056, 0057).
// 터널링과 모서리 끼임을 재현하는 테스트를 먼저 두고(비교 방식 AxisSeparated, DiscreteMtv가 실패를 보인다), 기본 방식 Sweep이 통과하게 했다.
#include "Game/Character.h"
#include "Game/Collision.h"
#include "Game/GameWorld.h"
#include "Game/Level.h"

#include <doctest/doctest.h>

#include <cmath>
#include <random>
#include <vector>

namespace
{
    // 그레이박스 레벨 (M9~M10의 Level()). 이 파일의 레벨 테스트 값은 그레이박스 기준이다 (M11-1, 결정 0081).
    const Game::LevelData& Greybox()
    {
        return Game::GetLevel(Game::LevelId::Greybox);
    }

    using Game::Aabb;
    using Game::MoveMethod;
    using Math::Vec3;

    constexpr Vec3 kHalf = Game::CharacterConstants::kHalfExtents;
    constexpr float kSkin = Game::CollisionConstants::kSkin;
    constexpr MoveMethod kMethods[] = { MoveMethod::Sweep, MoveMethod::AxisSeparated, MoveMethod::DiscreteMtv };

    Aabb Box(float x0, float y0, float z0, float x1, float y1, float z1)
    {
        return { { x0, y0, z0 }, { x1, y1, z1 } };
    }

    bool OverlapsAny(const Vec3& position, std::span<const Aabb> boxes)
    {
        for (const Aabb& box : boxes)
        {
            if (Game::Overlaps(position, kHalf, box))
            {
                return true;
            }
        }
        return false;
    }
}

TEST_CASE("fast body: sweep stops at a thin wall, per-step methods tunnel through")
{
    // 0.1 m 벽. 캐릭터 중심이 지나갈 수 없는 구간은 x [0.7, 1.4] (벽 + 반폭 0.3씩)다.
    const Aabb wall = Box(1.0f, -1.0f, -1.0f, 1.1f, 1.0f, 1.0f);
    const std::vector<Aabb> boxes = { wall };
    // 스텝당 이동 (m). 60 Hz에서 0.5 m = 30 m/s, 0.8 m = 48 m/s.
    const float steps[] = { 0.05f, 0.2f, 0.34f, 0.5f, 0.8f, 1.2f, 3.0f, 20.0f };
    for (const MoveMethod method : kMethods)
    {
        for (const float step : steps)
        {
            CAPTURE(Game::MoveMethodName(method));
            CAPTURE(step);
            Vec3 position{ 0.0f, 0.0f, 0.0f };
            Vec3 velocity{ step * 60.0f, 0.0f, 0.0f };
            for (int i = 0; i < 20; ++i)
            {
                velocity.x = step * 60.0f;
                Game::MoveBody(method, position, velocity, kHalf, { step, 0.0f, 0.0f }, boxes);
            }
            const bool tunneled = position.x > 1.1f;
            if (method == MoveMethod::Sweep)
            {
                CHECK_FALSE(tunneled);
                CHECK(position.x == doctest::Approx(1.0f - kHalf.x - kSkin).epsilon(1e-5));
                CHECK(velocity.x == 0.0f);
            }
            else if (method == MoveMethod::AxisSeparated)
            {
                // 한 스텝에 0.7 m 구간을 넘어서면 뚫는다.
                CHECK(tunneled == (step > 0.7f));
            }
            else
            {
                // 반을 넘게 들어가면 반대쪽으로 밀려 나간다 (0.35 m 근처부터).
                CHECK(tunneled == (step >= 0.5f));
            }
        }
    }
}

TEST_CASE("falling at the speed cap lands on a thin platform")
{
    const std::vector<Aabb> boxes = { Box(-2.0f, -0.05f, -2.0f, 2.0f, 0.0f, 2.0f) };
    for (const float rate : { 30.0f, 60.0f, 120.0f })
    {
        CAPTURE(rate);
        Game::CharacterBody body;
        body.position = { 0.0f, 30.0f, 0.0f };
        const float dt = 1.0f / rate;
        bool landed = false;
        for (int i = 0; i < static_cast<int>(rate) * 4 && !landed; ++i)
        {
            landed = Game::StepCharacter(body, {}, dt, boxes).landed;
        }
        CHECK(landed);
        CHECK(body.position.y == doctest::Approx(kHalf.y + kSkin).epsilon(1e-4));
    }
}

TEST_CASE("sliding along a wall of two boxes: sweep passes the seam, MTV catches on it")
{
    // 벽 x [1.0, 1.2], 이음매 z = 0. 벽 쪽으로 누르며(대각) +z로 미끄러진다. 시작 z를 스텝 길이 안에서 100가지로 바꾼다.
    // 상자 목록 순서를 둘 다 본다: MTV는 들어서는 상자가 먼저 검사될 때 걸린다.
    const Aabb before = Box(1.0f, -1.0f, -3.0f, 1.2f, 1.0f, 0.0f);
    const Aabb after = Box(1.0f, -1.0f, 0.0f, 1.2f, 1.0f, 3.0f);
    const std::vector<Aabb> orders[2] = { { before, after }, { after, before } };
    const float step = 4.0f * 0.70710678f / 60.0f;
    for (const MoveMethod method : kMethods)
    {
        uint32_t stalledSteps = 0;
        for (int offset = 0; offset < 200; ++offset)
        {
            const std::vector<Aabb>& boxes = orders[offset % 2];
            Vec3 position{ 1.0f - kHalf.x - kSkin, 0.0f, -1.0f + step * static_cast<float>(offset / 2) / 100.0f };
            for (int i = 0; i < 30; ++i)
            {
                Vec3 velocity{ step * 60.0f, 0.0f, step * 60.0f };
                const float zBefore = position.z;
                Game::MoveBody(method, position, velocity, kHalf, { step, 0.0f, step }, boxes);
                stalledSteps += (position.z - zBefore) < 0.5f * step ? 1 : 0;
                CHECK_FALSE(OverlapsAny(position, boxes));
            }
        }
        CAPTURE(Game::MoveMethodName(method));
        if (method == MoveMethod::DiscreteMtv)
        {
            // 재현: 이음매를 넘는 스텝에서 z 침투가 x 침투보다 얕으면 z로 되밀린다.
            CHECK(stalledSteps > 20);
        }
        else
        {
            CHECK(stalledSteps == 0);
        }
    }
}

TEST_CASE("walking across floor tiles does not catch on the seam")
{
    // 같은 높이 바닥 세 장 (이음매 x = 0, 1). 중력과 접지까지 도는 캐릭터 스텝으로 +x로 걷는다.
    const std::vector<Aabb> boxes = { Box(-3.0f, -1.0f, -1.0f, 0.0f, 0.0f, 1.0f), Box(0.0f, -1.0f, -1.0f, 1.0f, 0.0f, 1.0f),
        Box(1.0f, -1.0f, -1.0f, 4.0f, 0.0f, 1.0f) };
    for (const Game::GroundMethod ground : { Game::GroundMethod::Probe, Game::GroundMethod::HitNormal })
    {
        CAPTURE(Game::GroundMethodName(ground));
        Game::CharacterSettings settings;
        settings.groundMethod = ground;
        uint32_t stalled = 0;
        uint32_t ungrounded = 0;
        for (int offset = 0; offset < 50; ++offset)
        {
            Game::CharacterBody body;
            body.position = { -1.5f + 0.0667f * static_cast<float>(offset) / 50.0f, kHalf.y + kSkin, 0.0f };
            body.grounded = true;
            for (int i = 0; i < 60; ++i)
            {
                const float xBefore = body.position.x;
                Game::StepCharacter(body, { 1.0f, 0.0f, false, false }, 1.0f / 60.0f, boxes, settings);
                stalled += (body.position.x - xBefore) < 0.06f ? 1 : 0;
                ungrounded += body.grounded ? 0 : 1;
            }
        }
        CHECK(stalled == 0);
        CHECK(ungrounded == 0);
    }
}

TEST_CASE("pushing into an inside corner stops at both walls and stays still")
{
    const std::vector<Aabb> boxes = { Box(1.0f, -1.0f, -3.0f, 1.2f, 1.0f, 1.2f), Box(-3.0f, -1.0f, 1.0f, 1.2f, 1.0f, 1.2f) };
    Vec3 position{ 0.0f, 0.0f, 0.0f };
    Vec3 last{};
    for (int i = 0; i < 60; ++i)
    {
        Vec3 velocity{ 3.0f, 0.0f, 3.0f };
        const Game::MoveResult result = Game::MoveBody(MoveMethod::Sweep, position, velocity, kHalf, { 0.05f, 0.0f, 0.05f }, boxes);
        CHECK(result.iterations <= Game::CollisionConstants::kMaxSlideIterations);
        if (i > 40)
        {
            CHECK(position.x == last.x);
            CHECK(position.z == last.z);
            CHECK(velocity.x == 0.0f);
            CHECK(velocity.z == 0.0f);
        }
        last = position;
    }
    CHECK(position.x == doctest::Approx(1.0f - kHalf.x - kSkin).epsilon(1e-5));
    CHECK(position.z == doctest::Approx(1.0f - kHalf.z - kSkin).epsilon(1e-5));
}

TEST_CASE("moving diagonally onto a convex corner slides past it")
{
    // 확장한 상자 [0.7, 2.3]²의 모서리에 정확히 닿는다 (x, z 같은 시각). 법선은 x를 골라 z로 미끄러진다.
    const std::vector<Aabb> boxes = { Box(1.0f, -1.0f, 1.0f, 2.0f, 1.0f, 2.0f) };
    Vec3 position{ 0.0f, 0.0f, 0.0f };
    Vec3 velocity{ 1.0f, 0.0f, 1.0f };
    const Game::MoveResult result = Game::MoveBody(MoveMethod::Sweep, position, velocity, kHalf, { 1.0f, 0.0f, 1.0f }, boxes);
    CHECK(result.hits == 1);
    CHECK(position.x == doctest::Approx(0.7f - kSkin).epsilon(1e-5));
    CHECK(position.z == doctest::Approx(1.0f).epsilon(1e-5));
    CHECK_FALSE(OverlapsAny(position, boxes));
}

TEST_CASE("a body that starts inside a box is pushed out along the shallowest axis")
{
    const std::vector<Aabb> boxes = { Box(-2.0f, -1.0f, -2.0f, 2.0f, 0.0f, 2.0f) };
    Vec3 position{ 0.5f, kHalf.y - 0.1f, 0.0f };
    Vec3 velocity{ 0.0f, -1.0f, 0.0f };
    const Game::MoveResult result = Game::MoveBody(MoveMethod::Sweep, position, velocity, kHalf, { 0.0f, 0.0f, 0.0f }, boxes);
    CHECK(result.depenetrations == 1);
    CHECK(position.y == doctest::Approx(kHalf.y + kSkin).epsilon(1e-5));
    CHECK(velocity.y == 0.0f);
    CHECK_FALSE(OverlapsAny(position, boxes));
}

TEST_CASE("standing still keeps the position bit-exact with the ground probe")
{
    const std::vector<Aabb> boxes = { Box(-2.0f, -1.0f, -2.0f, 2.0f, 0.0f, 2.0f) };
    Game::CharacterBody body;
    body.position = { 0.25f, kHalf.y + kSkin, -0.5f };
    // 첫 스텝은 공중에서 시작해 내려앉는다. 그 뒤로는 그대로여야 한다.
    Game::StepCharacter(body, {}, 1.0f / 120.0f, boxes);
    REQUIRE(body.grounded);
    const Vec3 rest = body.position;
    for (int i = 0; i < 600; ++i)
    {
        Game::StepCharacter(body, {}, 1.0f / 120.0f, boxes);
        CHECK(body.grounded);
        CHECK(body.position.x == rest.x);
        CHECK(body.position.y == rest.y);
        CHECK(body.position.z == rest.z);
    }
}

TEST_CASE("walking off an edge falls, and the jump needs a new press on the ground")
{
    const std::vector<Aabb> boxes = { Box(-2.0f, -1.0f, -2.0f, 0.0f, 0.0f, 2.0f) };
    Game::CharacterBody body;
    body.position = { -1.0f, kHalf.y + kSkin, 0.0f };
    body.grounded = true;
    const float dt = 1.0f / 120.0f;
    // 점프: 땅에서 새로 누르면 뛴다. 공중에서 다시 눌러도 아무 일 없다.
    CHECK(Game::StepCharacter(body, { 0.0f, 0.0f, false, true }, dt, boxes).jumped);
    CHECK_FALSE(body.grounded);
    for (int i = 0; i < 10; ++i)
    {
        Game::StepCharacter(body, {}, dt, boxes);
    }
    const float vyBefore = body.velocity.y;
    CHECK_FALSE(Game::StepCharacter(body, { 0.0f, 0.0f, false, true }, dt, boxes).jumped);
    CHECK(body.velocity.y < vyBefore);
    bool landed = false;
    for (int i = 0; i < 240 && !landed; ++i)
    {
        landed = Game::StepCharacter(body, {}, dt, boxes).landed;
    }
    CHECK(landed);
    // 가장자리 밖으로 걸어 나가면 접지가 풀리고 떨어진다.
    for (int i = 0; i < 120; ++i)
    {
        Game::StepCharacter(body, { 1.0f, 0.0f, false, false }, dt, boxes);
    }
    CHECK_FALSE(body.grounded);
    CHECK(body.position.y < 0.0f);
}

TEST_CASE("jump apex matches the designed height at 60 and 120 Hz with the exact integrator")
{
    const std::vector<Aabb> boxes = { Box(-2.0f, -1.0f, -2.0f, 2.0f, 0.0f, 2.0f) };
    for (const Game::Integrator integrator : { Game::Integrator::Exact, Game::Integrator::SemiImplicitEuler })
    {
        for (const float rate : { 60.0f, 120.0f })
        {
            CAPTURE(Game::IntegratorName(integrator));
            CAPTURE(rate);
            Game::CharacterSettings settings;
            settings.integrator = integrator;
            Game::CharacterBody body;
            body.position = { 0.0f, kHalf.y + kSkin, 0.0f };
            body.grounded = true;
            const float start = body.position.y;
            float apex = start;
            Game::StepCharacter(body, { 0.0f, 0.0f, false, true }, 1.0f / rate, boxes, settings);
            for (int i = 0; i < static_cast<int>(rate) * 2 && !body.grounded; ++i)
            {
                apex = std::max(apex, body.position.y);
                Game::StepCharacter(body, {}, 1.0f / rate, boxes, settings);
            }
            const float error = 1.1f - (apex - start);
            if (integrator == Game::Integrator::Exact)
            {
                // 스텝 경계에서만 보므로 꼭대기를 최대 g/2·(dt/2)²만큼 놓친다 (60 Hz 0.5 mm).
                CHECK(std::fabs(error) < 0.001f);
            }
            else
            {
                // semi-implicit Euler는 약 v0·dt/2 낮다 (60 Hz 48 mm, 120 Hz 24 mm).
                CHECK(error > 0.02f);
            }
        }
    }
}

TEST_CASE("greybox level: spawn is clear, solids stay inside the courtyard, the pit is open")
{
    const Game::LevelData& level = Greybox();
    const Game::WorldState initial = Game::InitialWorld();
    CHECK_FALSE(OverlapsAny(initial.player.position, level.solids));
    for (const Aabb& box : level.solids)
    {
        // Sponza 기둥 줄(엔진 좌표 z −1.46 / 2.11)에 닿지 않는다.
        CHECK(box.min.z >= -1.42f);
        CHECK(box.max.z <= 2.07f);
    }
    // 구멍 가운데에서 아래로 쏘면 아무 상자에도 닿지 않는다.
    CHECK(Game::RayCast({ -0.2f, level.floorTop + 0.5f, level.centerZ }, { 0.0f, -5.0f, 0.0f }, level.solids) == 1.0f);
}

TEST_CASE("falling into the pit teleports back to the spawn and the blend does not cross the teleport")
{
    Game::WorldState state = Game::InitialWorld();
    const Vec3 spawn = state.player.position;
    state.player.position = { -0.2f, Greybox().floorTop + kHalf.y + kSkin, Greybox().centerZ };
    Game::WorldState previous = state;
    int steps = 0;
    while (state.player.teleports == 0 && steps < 600)
    {
        previous = state;
        Game::StepWorld(state, {}, 1.0f / 120.0f);
        ++steps;
    }
    REQUIRE(state.player.teleports == 1);
    CHECK(state.player.position.x == spawn.x);
    CHECK(state.player.position.y == spawn.y);
    CHECK(state.player.position.z == spawn.z);
    const Game::BodyPose pose = Game::BlendBody(previous.player, state.player, 0.25, 1.0f / 120.0f, Game::RenderBlend::Interpolate);
    CHECK(pose.position.y == spawn.y);
    CHECK(pose.teleports == 1);
}

TEST_CASE("random input never leaves the character inside a box")
{
    // 무작위 입력 (이동, 질주, 점프, 마우스) 2만 스텝. 스텝마다 캐릭터가 어떤 상자와도 겹치지 않아야 한다.
    Game::WorldState state = Game::InitialWorld();
    std::mt19937 rng(17);
    uint32_t held = 0;
    uint32_t jumps = 0;
    uint32_t teleports = 0;
    for (int i = 0; i < 20000; ++i)
    {
        if (i % 30 == 0)
        {
            held = rng() & (Game::kButtonForward | Game::kButtonBack | Game::kButtonLeft | Game::kButtonRight | Game::kButtonSprint);
        }
        Game::TickInput input;
        input.buttons = held;
        input.pressed = (rng() % 40 == 0) ? Game::kButtonJump : 0u;
        input.mouseDx = static_cast<int32_t>(rng() % 41) - 20;
        input.mouseDy = static_cast<int32_t>(rng() % 9) - 4;
        const bool grounded = state.player.grounded != 0;
        Game::StepWorld(state, input, 1.0f / 120.0f);
        jumps += (grounded && input.pressed != 0) ? 1 : 0;
        CHECK_FALSE(OverlapsAny(state.player.position, Greybox().solids));
        teleports = state.player.teleports;
    }
    CHECK(jumps > 50);
    MESSAGE("jumps " << jumps << ", teleports " << teleports);
}

TEST_CASE("camera arm ray stops at the first box and ignores the box around its start")
{
    const std::vector<Aabb> boxes = { Box(-1.0f, 0.0f, -2.0f, 1.0f, 2.0f, -1.8f), Box(-1.0f, -1.0f, -1.0f, 1.0f, 3.0f, 1.0f) };
    // 두 번째 상자 안에서 시작한다: 무시하고 첫 상자(z −1.8)에서 멈춘다.
    const float t = Game::RayCast({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, -5.0f }, boxes);
    CHECK(t == doctest::Approx(1.8f / 5.0f));
    CHECK(Game::RayCast({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, boxes) == 1.0f);
}
