// 게임 규칙 (src/Game, M9-4, 결정 0059~0061): 상태 머신 전이, 아이템 수집, 시간 초과, 낙하 실패, 재시작, 레벨 값, 입력 기록·재생.
#include "Game/Character.h"
#include "Game/GameLoop.h"
#include "Game/GameWorld.h"
#include "Game/InputRecord.h"
#include "Game/Level.h"
#include "Game/Route.h"

#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

namespace
{
    // 그레이박스 레벨 (M9~M10의 Level()). 이 파일의 레벨 테스트 값은 그레이박스 기준이다 (M11-1, 결정 0081).
    const Game::LevelData& Greybox()
    {
        return Game::GetLevel(Game::LevelId::Greybox);
    }

    using Game::GamePhase;
    using Math::Vec3;

    constexpr float kDt = 1.0f / 120.0f;
    constexpr int64_t kTicksPerSecond = 10'000'000;

    Game::TickInput Held(uint32_t buttons)
    {
        Game::TickInput input;
        input.buttons = buttons;
        return input;
    }

    Game::TickInput Press(uint32_t button)
    {
        Game::TickInput input;
        input.buttons = button;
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

    Game::WorldState Playing(float timeLimitSeconds = 0.0f)
    {
        Game::WorldState state = Game::InitialWorld(GamePhase::Title, timeLimitSeconds);
        Game::StepWorld(state, Press(Game::kButtonStart), kDt);
        REQUIRE(state.phase == GamePhase::Playing);
        return state;
    }

    // 아이템 index 위치에 캐릭터를 놓고 한 스텝 (서 있는 채로 겹치게).
    void StandAt(Game::WorldState& state, const Vec3& center)
    {
        state.player.position = center;
        state.player.velocity = Vec3::Zero();
        Game::StepWorld(state, {}, kDt);
    }

    // 규칙 경로 (AutoInput::RunRulesRoute와 같은 RouteFollower, 결정 0084): 레벨의 웨이포인트를 따라 W, 점프, 카메라 돌리기.
    // 그레이박스는 달리는 길을 따라 +X로 가며 x −1.9(구멍)와 3.3(울타리)에서 뛴다.
    Game::TickInput RouteInput(const Game::WorldState& state, Game::RouteFollower& follower)
    {
        return Game::RouteTickInput(follower.Update(state.player.position, state.view.yaw, state.player.grounded != 0, kDt));
    }

    uint64_t NormalizedHash(Game::WorldState state, const Game::WorldState& like)
    {
        // 재시작은 tick, 순간이동 횟수, 재시작 횟수를 이어서 센다. 그 밖의 모든 것이 처음 상태와 같은지 해시로 비교한다.
        state.tick = like.tick;
        state.player.teleports = like.player.teleports;
        state.orbiter.teleports = like.orbiter.teleports;
        state.restarts = like.restarts;
        return Game::HashWorld(state);
    }
}

TEST_CASE("level data: items are inside the arena, clear of solids, distinct, and fit the collected mask")
{
    const Game::LevelData& level = Greybox();
    REQUIRE(level.items.size() >= 1);
    CHECK(level.items.size() <= Game::kMaxItems);
    CHECK(level.timeLimitSeconds > 0.0f);
    for (uint32_t i = 0; i < level.items.size(); ++i)
    {
        const Game::Aabb item = Game::ItemBounds(Greybox(), i);
        // 아이템 상자는 고정 솔리드와 겹치지 않고 (파묻히지 않았다), Sponza 기둥 줄 안에 있다.
        for (const Game::Aabb& box : level.solids)
        {
            CHECK_FALSE(Game::Overlaps((item.min + item.max) * 0.5f, Vec3(Game::kItemHalf), box));
        }
        CHECK(item.min.z >= -1.42f);
        CHECK(item.max.z <= 2.07f);
        CHECK(item.min.x > -6.0f);
        CHECK(item.max.x < 6.0f);
        for (uint32_t j = i + 1; j < level.items.size(); ++j)
        {
            CHECK(Math::Length(level.items[i] - level.items[j]) > 2.0f * Game::kItemHalf);
        }
    }
}

TEST_CASE("state machine: title ignores movement, Enter starts, the clock only runs while playing")
{
    Game::WorldState state = Game::InitialWorld(GamePhase::Title);
    CHECK(state.phase == GamePhase::Title);
    const Vec3 spawn = state.player.position;
    StepN(state, 120, Held(Game::kButtonForward | Game::kButtonJump));
    CHECK(state.phase == GamePhase::Title);
    CHECK(std::fabs(state.player.position.x - spawn.x) < 1e-4f);
    CHECK(state.timeLeftSteps == 0);
    CHECK(state.collected == 0);

    Game::StepWorld(state, Press(Game::kButtonStart), kDt);
    CHECK(state.phase == GamePhase::Playing);
    const uint32_t limitSteps = static_cast<uint32_t>(std::lround(Greybox().timeLimitSeconds * 120.0f));
    CHECK(state.timeLeftSteps == limitSteps);
    StepN(state, 10);
    CHECK(state.timeLeftSteps == limitSteps - 10);

    // 시작 뒤 이동 입력은 먹는다.
    StepN(state, 60, Held(Game::kButtonForward));
    CHECK(state.player.position.x > spawn.x + 1.0f);
}

TEST_CASE("a world that starts in Playing (--skip-title) has its clock set and times out")
{
    Game::GameLoopSettings settings;
    settings.startPhase = GamePhase::Playing;
    settings.timeLimitSeconds = 1.0f;
    Game::GameLoop loop(settings, kTicksPerSecond);
    CHECK(loop.Current().timeLeftSteps == 120);
    for (int i = 0; i < 121; ++i) // 1/120 s는 tick의 정수배가 아니라 121 프레임이 120 스텝이다
    {
        loop.AddInputSample(0, 0, 0, 0);
        loop.Advance(kTicksPerSecond / 120);
    }
    CHECK(loop.Steps() >= 120);
    CHECK(loop.Current().phase == GamePhase::Failed);
    CHECK(loop.Current().failReason == Game::FailReason::TimeUp);
    CHECK(loop.Rules().timeUp == 1);
}

TEST_CASE("items are collected by overlap only while playing, and collecting all clears")
{
    Game::WorldState title = Game::InitialWorld(GamePhase::Title);
    StandAt(title, Greybox().items[0]);
    CHECK(title.collected == 0);

    Game::WorldState state = Playing();
    // 멀리 서 있으면 모으지 않는다.
    StepN(state, 30);
    CHECK(state.collected == 0);
    // 닿으면 모은다. 이미 모은 것은 그대로고 다른 것은 아니다.
    StandAt(state, Greybox().items[1]);
    CHECK(state.collected == (1u << 1));
    CHECK(Game::CollectedCount(state) == 1);
    StandAt(state, Greybox().items[1]);
    CHECK(state.collected == (1u << 1));
    for (uint32_t i = 0; i < Game::ItemCount(state); ++i)
    {
        CHECK(state.phase == (i == 0 ? GamePhase::Playing : state.phase));
        StandAt(state, Greybox().items[i]);
        if (state.phase == GamePhase::Cleared)
        {
            break;
        }
    }
    CHECK(state.collected == (1u << Game::ItemCount(state)) - 1u);
    CHECK(state.phase == GamePhase::Cleared);
    CHECK(state.failReason == Game::FailReason::None);

    // 클리어 뒤에는 시간이 멈추고 캐릭터는 입력을 받지 않는다.
    const uint32_t left = state.timeLeftSteps;
    const Vec3 position = state.player.position;
    StepN(state, 120, Held(Game::kButtonForward));
    CHECK(state.timeLeftSteps == left);
    CHECK(state.phase == GamePhase::Cleared);
    CHECK(std::fabs(state.player.position.x - position.x) < 1e-3f);
}

TEST_CASE("time up fails after exactly the limit in steps, at any step rate")
{
    Game::WorldState state = Playing(1.0f);
    StepN(state, 119);
    CHECK(state.phase == GamePhase::Playing);
    CHECK(state.timeLeftSteps == 1);
    StepN(state, 1);
    CHECK(state.phase == GamePhase::Failed);
    CHECK(state.failReason == Game::FailReason::TimeUp);
    CHECK(state.timeLeftSteps == 0);
    // 실패 뒤에는 시간이 더 줄지 않고 상태가 바뀌지 않는다.
    StepN(state, 50);
    CHECK(state.phase == GamePhase::Failed);
    CHECK(state.failReason == Game::FailReason::TimeUp);

    // 60 Hz에서는 60 스텝 (시간은 스텝 수로 센다: 벽시계에 매이지 않는다).
    Game::WorldState slow = Game::InitialWorld(GamePhase::Title, 1.0f);
    Game::StepWorld(slow, Press(Game::kButtonStart), 1.0f / 60.0f);
    CHECK(slow.timeLeftSteps == 60);
}

TEST_CASE("falling out of the arena fails the round and teleports back to the spawn")
{
    Game::WorldState state = Playing();
    const Vec3 spawn = state.player.position;
    state.player.position = { -0.2f, Greybox().floorTop + Game::CharacterConstants::kHalfExtents.y + Game::CollisionConstants::kSkin, Greybox().spawn.z };
    const uint32_t teleports = state.player.teleports;
    for (int i = 0; i < 600 && state.phase == GamePhase::Playing; ++i)
    {
        Game::StepWorld(state, {}, kDt);
    }
    CHECK(state.phase == GamePhase::Failed);
    CHECK(state.failReason == Game::FailReason::Fell);
    CHECK(state.player.teleports == teleports + 1);
    CHECK(state.player.position.x == spawn.x);
    CHECK(state.player.position.y == spawn.y);
}

TEST_CASE("restart returns every simulated value to the first state and counts a cut")
{
    for (const GamePhase from : { GamePhase::Playing, GamePhase::Cleared, GamePhase::Failed })
    {
        CAPTURE(Game::GamePhaseName(from));
        Game::WorldState state = Playing(2.0f);
        // 움직이고 아이템을 모으고 카메라를 돌려 처음과 다르게 만든다.
        StandAt(state, Greybox().items[0]);
        StepN(state, 40, Held(Game::kButtonForward | Game::kButtonTurnRight));
        if (from == GamePhase::Cleared)
        {
            for (uint32_t i = 0; i < Game::ItemCount(state); ++i)
            {
                StandAt(state, Greybox().items[i]);
            }
        }
        else if (from == GamePhase::Failed)
        {
            StepN(state, 240);
        }
        REQUIRE(state.phase == from);
        REQUIRE(state.collected != 0);
        const uint32_t teleports = state.player.teleports;
        const uint32_t restarts = state.restarts;

        // Cleared·Failed는 R 또는 Enter, Playing은 R.
        Game::StepWorld(state, Press(Game::kButtonRestart), kDt);
        CHECK(state.phase == GamePhase::Playing);
        CHECK(state.restarts == restarts + 1);
        CHECK(state.player.teleports == teleports + 1);
        CHECK(state.collected == 0);
        CHECK(state.failReason == Game::FailReason::None);
        Game::WorldState expected = Game::InitialWorld(GamePhase::Playing, 2.0f);
        expected.timeLeftSteps = 240;
        CHECK(NormalizedHash(state, state) == NormalizedHash(expected, state));
    }
    // 시작 화면과 규칙 없는 월드에서는 R이 아무것도 하지 않는다.
    Game::WorldState title = Game::InitialWorld(GamePhase::Title);
    Game::StepWorld(title, Press(Game::kButtonRestart), kDt);
    CHECK(title.phase == GamePhase::Playing); // R도 시작으로 본다
    Game::WorldState free = Game::InitialWorld(GamePhase::Free);
    Game::StepWorld(free, Press(Game::kButtonRestart), kDt);
    CHECK(free.phase == GamePhase::Free);
    CHECK(free.restarts == 0);
}

TEST_CASE("the route used by the auto input clears the level, and plain running falls into the pit")
{
    Game::WorldState state = Playing();
    Game::RouteFollower follower(Greybox().route);
    for (int i = 0; i < 120 * 10 && state.phase == GamePhase::Playing; ++i)
    {
        Game::StepWorld(state, RouteInput(state, follower), kDt);
    }
    CHECK(state.phase == GamePhase::Cleared);
    // 구멍과 울타리에서 한 번씩, 막혀서 뛴 적은 없다.
    CHECK(follower.WaypointJumps() == 2);
    CHECK(follower.StuckJumps() == 0);
    CHECK(state.timeLeftSteps > 0);

    Game::WorldState runner = Playing();
    for (int i = 0; i < 120 * 10 && runner.phase == GamePhase::Playing; ++i)
    {
        Game::StepWorld(runner, Held(Game::kButtonForward), kDt);
    }
    CHECK(runner.phase == GamePhase::Failed);
    CHECK(runner.failReason == Game::FailReason::Fell);
}

namespace
{
    // 규칙 경로를 닫힌 고리(월드를 보고 입력을 정함)로 도는 봇: 낙하 실패 → R → 클리어 → R → 시간 초과 → R.
    struct RulesBot
    {
        int stage = 0;
        Game::RouteFollower follower{ Game::GetLevel(Game::LevelId::Greybox).route };
        uint32_t waitFrames = 0;

        void Sample(Game::GameLoop& loop)
        {
            const Game::WorldState& world = loop.Current();
            uint32_t held = 0;
            uint32_t pressed = 0;
            int32_t mouseDx = 0;
            switch (stage)
            {
            case 0:
                if (world.phase == GamePhase::Title) { pressed = Game::kButtonStart; held = pressed; }
                else if (world.phase == GamePhase::Playing) { stage = 1; }
                break;
            case 1:
                held = Game::kButtonForward;
                if (world.phase == GamePhase::Failed) { held = 0; pressed = Game::kButtonRestart; stage = 2; }
                break;
            case 2:
                if (world.phase == GamePhase::Playing)
                {
                    const Game::TickInput input = RouteInput(world, follower);
                    held = input.buttons;
                    pressed = input.pressed;
                    mouseDx = input.mouseDx;
                }
                else if (world.phase == GamePhase::Cleared) { pressed = Game::kButtonRestart; held = pressed; stage = 3; }
                break;
            case 3:
                if (world.phase == GamePhase::Failed) { pressed = Game::kButtonRestart; held = pressed; stage = 4; }
                break;
            default:
                break;
            }
            loop.AddInputSample(held, pressed, mouseDx, 0);
        }
    };

    bool SameRules(const Game::RuleStats& a, const Game::RuleStats& b)
    {
        return a.starts == b.starts && a.cleared == b.cleared && a.fell == b.fell && a.timeUp == b.timeUp && a.restarts == b.restarts;
    }
}

TEST_CASE("a recorded round (fall, restart, clear, restart, time up, restart) replays to the same states under any frame pacing")
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "myengine_game_tests_rules.bin";
    Game::GameLoopSettings settings;
    settings.timeLimitSeconds = 4.0f;
    std::string error;
    uint64_t recordedHash = 0;
    uint64_t recordedSteps = 0;
    Game::RuleStats recordedRules;
    {
        Game::GameLoop loop(settings, kTicksPerSecond);
        Game::InputRecordWriter writer;
        REQUIRE(writer.Open(path, settings.stepsPerSecond, error, { 4000, static_cast<uint64_t>(settings.startPhase) }));
        loop.SetRecorder(&writer);
        RulesBot bot;
        std::mt19937 rng(21);
        for (int frame = 0; frame < 4000 && bot.stage < 4; ++frame)
        {
            bot.Sample(loop);
            loop.Advance(static_cast<int64_t>(kTicksPerSecond * (0.002 + 0.018 * (rng() % 1000) / 1000.0)));
        }
        // 마지막 R이 먹을 때까지 몇 프레임 더.
        for (int frame = 0; frame < 10; ++frame)
        {
            loop.AddInputSample(0, 0, 0, 0);
            loop.Advance(kTicksPerSecond / 60);
        }
        CHECK(writer.Close());
        recordedHash = loop.Hash();
        recordedSteps = loop.Steps();
        recordedRules = loop.Rules();
    }
    // 클리어, 낙하 실패, 시간 초과, 재시작 셋이 다 났다.
    CHECK(recordedRules.starts == 1);
    CHECK(recordedRules.fell == 1);
    CHECK(recordedRules.cleared == 1);
    CHECK(recordedRules.timeUp == 1);
    CHECK(recordedRules.restarts == 3);

    Game::InputRecording recording;
    REQUIRE(Game::LoadInputRecording(path, recording, error));
    REQUIRE(recording.entries.size() == recordedSteps);
    // 머리에 제한 시간과 시작 상태가 남는다 (재생이 같은 처음 상태에서 시작하려고).
    CHECK(recording.meta.timeLimitMs == 4000);
    CHECK(recording.meta.startPhase == static_cast<uint64_t>(GamePhase::Title));

    struct Pacing
    {
        const char* name;
        int64_t frame;
        uint32_t maxSteps;
    };
    const Pacing pacings[] = { { "359 Hz", kTicksPerSecond / 359, 4 }, { "60 Hz", kTicksPerSecond / 60, 4 }, { "30 ms, max 1", kTicksPerSecond * 30 / 1000, 1 },
        { "500 ms hitches", kTicksPerSecond / 2, 0 } };
    for (const Pacing& pacing : pacings)
    {
        CAPTURE(pacing.name);
        Game::GameLoopSettings replaySettings;
        replaySettings.startPhase = static_cast<GamePhase>(recording.meta.startPhase);
        replaySettings.timeLimitSeconds = static_cast<float>(recording.meta.timeLimitMs) / 1000.0f;
        replaySettings.maxSteps = pacing.maxSteps;
        Game::GameLoop loop(replaySettings, kTicksPerSecond);
        loop.SetReplay(&recording);
        for (int frame = 0; frame < 200000 && !loop.ReplayFinished(); ++frame)
        {
            loop.AddInputSample(Game::kButtonForward, Game::kButtonRestart, 50, 0); // 재생 중의 살아 있는 입력은 무시된다
            loop.Advance(pacing.frame);
        }
        CHECK(loop.ReplayFinished());
        CHECK(loop.ReplayMismatches() == 0);
        CHECK(loop.Hash() == recordedHash);
        CHECK(SameRules(loop.Rules(), recordedRules));
    }
    std::filesystem::remove(path);
}
