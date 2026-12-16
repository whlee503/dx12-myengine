// 고정 스텝 게임 루프 (src/Game, M9-2, 결정 0053, 0054): 누적기, 입력 기록 왕복, 결정론, 보간된 world와 렌더러의 앞 행렬.
#include "Game/FixedStepClock.h"
#include "Game/GameLoop.h"
#include "Game/InputRecord.h"
#include "Game/ItemVisual.h"
#include "Renderer/SceneProxy.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace
{
    constexpr int64_t kTicksPerSecond = 10'000'000; // QPC 주파수 (환경 A와 같은 10 MHz)

    int64_t Ms(double ms)
    {
        return static_cast<int64_t>(std::llround(ms * kTicksPerSecond / 1000.0));
    }

    std::filesystem::path TempPath(const char* name)
    {
        return std::filesystem::temp_directory_path() / (std::string("myengine_game_tests_") + name);
    }

    // 규칙 없는 월드(M9-3와 같음)에서 시작한다: 이동과 충돌 결정론을 본다. 규칙(상태 머신)은 GameRulesTests.cpp.
    Game::GameLoopSettings FreeSettings()
    {
        Game::GameLoopSettings settings;
        settings.startPhase = Game::GamePhase::Free;
        return settings;
    }

    // 프레임마다 지난 시간 (QPC tick). seed가 다르면 다른 프레임 페이싱이다.
    std::vector<int64_t> RandomFrames(uint32_t seed, size_t count, double minMs, double maxMs)
    {
        std::mt19937 rng(seed);
        std::uniform_real_distribution<double> ms(minMs, maxMs);
        std::vector<int64_t> frames(count);
        for (int64_t& frame : frames)
        {
            frame = Ms(ms(rng));
        }
        return frames;
    }
}

TEST_CASE("fixed step clock turns elapsed time into whole steps without drift")
{
    Game::FixedStepClock clock(60, 0, kTicksPerSecond);
    // 1 ms 프레임 1000개 = 1 s = 정확히 60 스텝 (1/60 s는 tick의 정수배가 아니다).
    uint64_t steps = 0;
    for (int i = 0; i < 1000; ++i)
    {
        steps += clock.Advance(Ms(1.0)).steps;
    }
    CHECK(steps == 60);
    CHECK(clock.TotalSteps() == 60);
    CHECK(clock.Alpha() == doctest::Approx(0.0));

    // 반 스텝 (83,333 tick = 0.49998 스텝): 스텝 없음.
    const Game::StepPlan half = clock.Advance(kTicksPerSecond / 120);
    CHECK(half.steps == 0);
    CHECK(half.alpha == doctest::Approx(0.5).epsilon(1e-3));
    // 1.5 스텝 + 반올림 1 tick 더: 두 스텝, 남은 몫은 거의 0.
    const Game::StepPlan next = clock.Advance(kTicksPerSecond / 40 + 1);
    CHECK(next.steps == 2);
    CHECK(next.alpha < 1e-4);
}

TEST_CASE("max steps drops the overflow but keeps the fraction of a step")
{
    Game::FixedStepClock clock(60, 4, kTicksPerSecond);
    // 260 ms = 15.6 스텝: 4 스텝만 돌고 11 스텝은 버린다. 남은 0.6 스텝은 둔다.
    const Game::StepPlan plan = clock.Advance(Ms(260.0));
    CHECK(plan.steps == 4);
    CHECK(plan.droppedSteps == 11);
    CHECK(plan.alpha == doctest::Approx(0.6));
    CHECK(clock.TotalDropped() == 11);
    // 다음 프레임은 밀린 것을 갚지 않는다.
    const Game::StepPlan after = clock.Advance(Ms(16.0));
    CHECK(after.steps == 1);
    CHECK(after.droppedSteps == 0);
}

TEST_CASE("input record round trip")
{
    const std::filesystem::path path = TempPath("roundtrip.bin");
    std::string error;
    {
        Game::InputRecordWriter writer;
        REQUIRE(writer.Open(path, 60, error));
        writer.Append({ Game::kButtonForward, Game::kButtonForward, -3, 7 }, 0x0123456789abcdefull);
        writer.Append({ 0, 0, 0, 0 }, 1);
        writer.Append({ 0xff, 0, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max() }, ~0ull);
        CHECK(writer.Count() == 3);
        CHECK(writer.Close());
    }
    CHECK(std::filesystem::file_size(path) == Game::kInputRecordHeaderBytes + 3 * Game::kInputRecordEntryBytes);

    Game::InputRecording recording;
    REQUIRE(Game::LoadInputRecording(path, recording, error));
    CHECK(recording.stepsPerSecond == 60);
    REQUIRE(recording.entries.size() == 3);
    CHECK(recording.entries[0].input == Game::TickInput{ Game::kButtonForward, Game::kButtonForward, -3, 7 });
    CHECK(recording.entries[0].stateHash == 0x0123456789abcdefull);
    CHECK(recording.entries[2].input.mouseDx == std::numeric_limits<int32_t>::min());
    CHECK(recording.entries[2].stateHash == ~0ull);

    // 머리가 다르면 읽지 않는다.
    {
        std::ofstream bad(path, std::ios::binary | std::ios::trunc);
        bad << "NOTINPUTxxxxxxxxxxxxxxxxxxxxxxxx";
    }
    Game::InputRecording rejected;
    CHECK_FALSE(Game::LoadInputRecording(path, rejected, error));
    std::filesystem::remove(path);
}

TEST_CASE("replaying recorded step input gives the same state under any frame pacing")
{
    const std::filesystem::path path = TempPath("determinism.bin");
    std::string error;
    uint64_t recordedHash = 0;
    uint64_t recordedSteps = 0;
    {
        Game::GameLoop loop(FreeSettings(), kTicksPerSecond);
        Game::InputRecordWriter writer;
        REQUIRE(writer.Open(path, Game::GameLoopSettings{}.stepsPerSecond, error));
        loop.SetRecorder(&writer);
        // 무작위 입력 (키, 탭, 마우스)과 무작위 프레임 시간 (2~40 ms).
        std::mt19937 rng(7);
        const std::vector<int64_t> frames = RandomFrames(11, 900, 2.0, 40.0);
        for (const int64_t frame : frames)
        {
            const uint32_t held = rng() & 0xdf; // 점프 빼고
            const uint32_t pressed = (rng() % 4 == 0) ? (rng() & 0xff) : 0;
            const int32_t dx = static_cast<int32_t>(rng() % 61) - 30;
            const int32_t dy = static_cast<int32_t>(rng() % 21) - 10;
            loop.AddInputSample(held, pressed, dx, dy);
            loop.Advance(frame);
        }
        CHECK(writer.Close());
        recordedHash = loop.Hash();
        recordedSteps = loop.Steps();
    }
    REQUIRE(recordedSteps > 300);

    Game::InputRecording recording;
    REQUIRE(Game::LoadInputRecording(path, recording, error));
    REQUIRE(recording.entries.size() == recordedSteps);

    struct Pacing
    {
        const char* name;
        std::vector<int64_t> frames;
        uint32_t maxSteps;
    };
    const std::vector<Pacing> pacings = {
        { "359 Hz", std::vector<int64_t>(20000, kTicksPerSecond / 359), 4 },
        { "60 Hz", std::vector<int64_t>(2000, kTicksPerSecond / 60), 4 },
        { "random 1-50 ms", RandomFrames(99, 4000, 1.0, 50.0), 4 },
        { "max steps 1, 30 ms", std::vector<int64_t>(4000, Ms(30.0)), 1 },
        { "500 ms hitches", std::vector<int64_t>(400, Ms(500.0)), 0 },
    };
    for (const Pacing& pacing : pacings)
    {
        CAPTURE(pacing.name);
        Game::GameLoopSettings settings = FreeSettings();
        settings.maxSteps = pacing.maxSteps;
        Game::GameLoop loop(settings, kTicksPerSecond);
        loop.SetReplay(&recording);
        for (const int64_t frame : pacing.frames)
        {
            // 재생 중의 살아 있는 입력은 무시된다.
            loop.AddInputSample(Game::kButtonForward, 0, 100, 0);
            loop.Advance(frame);
            if (loop.ReplayFinished())
            {
                break;
            }
        }
        CHECK(loop.ReplayFinished());
        CHECK(loop.ReplayMismatches() == 0);
        CHECK(loop.FirstMismatchStep() == 0);
        CHECK(loop.Hash() == recordedHash);
    }
    std::filesystem::remove(path);
}

TEST_CASE("held input gives the same states under different frame pacing without recording")
{
    // 마우스가 없으면 스텝 입력이 프레임 페이싱과 상관없다. 그러면 같은 스텝 수에서 상태가 같아야 한다.
    // 두 루프를 스텝이 적은 쪽부터 한 프레임씩 진행하고, 스텝 수가 같아지는 때마다 해시를 비교한다.
    Game::GameLoop x(FreeSettings(), kTicksPerSecond);
    Game::GameLoop y(FreeSettings(), kTicksPerSecond);
    const std::vector<int64_t> fx(3000, kTicksPerSecond / 144);
    const std::vector<int64_t> fy = RandomFrames(5, 3000, 3.0, 45.0);
    size_t ix = 0;
    size_t iy = 0;
    uint32_t compared = 0;
    while (ix < fx.size() && iy < fy.size())
    {
        if (x.Steps() <= y.Steps())
        {
            x.AddInputSample(Game::kButtonForward | Game::kButtonTurnLeft | Game::kButtonSprint, 0, 0, 0);
            x.Advance(fx[ix++]);
        }
        else
        {
            y.AddInputSample(Game::kButtonForward | Game::kButtonTurnLeft | Game::kButtonSprint, 0, 0, 0);
            y.Advance(fy[iy++]);
        }
        if (x.Steps() == y.Steps() && x.Steps() > 0)
        {
            CHECK(x.Hash() == y.Hash());
            ++compared;
        }
    }
    CHECK(compared > 20);
    CHECK(x.Hash() != Game::HashWorld(Game::InitialWorld(Game::GamePhase::Free)));
}

TEST_CASE("renderer previous world is the interpolated world of the previous frame")
{
    // 결정 0051의 "다시 볼 조건" (M9-2): 게임이 보간된 world를 프레임마다 UpdateProxies로 보내면, 렌더러가 기억하는 앞 행렬은
    // 앞 프레임에 그린 보간값이다 (앞 시뮬레이션 스텝의 world가 아니다). 그래서 모션 벡터 = 화면에서 실제로 움직인 양이다.
    Game::GameLoop loop(FreeSettings(), kTicksPerSecond);
    SceneProxyTable table;
    const std::vector<int64_t> frames = RandomFrames(3, 240, 4.0, 30.0);
    Math::Vec3 drawnLast{};
    uint32_t framesWhereStepDiffers = 0;
    for (uint64_t frame = 0; frame < frames.size(); ++frame)
    {
        loop.AddInputSample(Game::kButtonForward | Game::kButtonTurnLeft, 0, 0, 0);
        const Game::FrameResult result = loop.Advance(frames[frame]);
        SceneObject object;
        object.world = Math::Mat4::Translation(result.player.position);
        if (frame == 0)
        {
            REQUIRE(table.Create(0, ProxyMesh::Cube, 0, object, frame));
        }
        else
        {
            REQUIRE(table.Update(0, object, frame));
        }
        Math::Mat4 previous;
        table.PreviousWorlds(ProxyMesh::Cube, frame, std::span<Math::Mat4>(&previous, 1));
        const Math::Vec3 previousPosition(previous.m[3][0], previous.m[3][1], previous.m[3][2]);
        if (frame > 0)
        {
            CHECK(previousPosition.x == drawnLast.x);
            CHECK(previousPosition.z == drawnLast.z);
            // 앞 시뮬레이션 스텝의 위치와는 다르다 (alpha가 0이 아닌 프레임).
            const Math::Vec3 stepPosition = loop.Previous().player.position;
            if (std::fabs(stepPosition.x - previousPosition.x) > 1e-4f || std::fabs(stepPosition.z - previousPosition.z) > 1e-4f)
            {
                ++framesWhereStepDiffers;
            }
        }
        drawnLast = result.player.position;
    }
    CHECK(framesWhereStepDiffers > 100);
}

// 아이템의 렌더 쪽 모양 (M11-3, 결정 0086): 시각에만 기대고, 판정 상자 아래로 내려가지 않는다.
TEST_CASE("item visual depends only on render sim time and stays above its box center")
{
    const Game::ItemVisualSettings settings;
    const Game::ItemVisualPose a = Game::EvaluateItemVisual(settings, 12.34, 3);
    const Game::ItemVisualPose b = Game::EvaluateItemVisual(settings, 12.34, 3);
    CHECK(a.lift == b.lift);
    CHECK(a.yaw == b.yaw);
    // 아이템마다 위상이 달라 한꺼번에 오르내리지 않는다.
    CHECK(Game::EvaluateItemVisual(settings, 12.34, 4).lift != doctest::Approx(a.lift));
    // 한 주기 뒤 같은 자세 (돌기 3 s, 떠오름 2 s의 공배수 6 s).
    const Game::ItemVisualPose later = Game::EvaluateItemVisual(settings, 12.34 + 6.0, 3);
    CHECK(later.lift == doctest::Approx(a.lift).epsilon(1e-5));
    CHECK(later.yaw == doctest::Approx(a.yaw).epsilon(1e-5));
    float minLift = 1.0f;
    float maxLift = 0.0f;
    for (int i = 0; i < 1200; ++i)
    {
        const Game::ItemVisualPose pose = Game::EvaluateItemVisual(settings, i / 120.0, 0);
        minLift = std::min(minLift, pose.lift);
        maxLift = std::max(maxLift, pose.lift);
        CHECK(pose.yaw >= 0.0f);
        CHECK(pose.yaw < 6.2832f);
    }
    CHECK(minLift == doctest::Approx(settings.hoverBase - settings.bobAmplitude).epsilon(0.01));
    CHECK(maxLift == doctest::Approx(settings.hoverBase + settings.bobAmplitude).epsilon(0.01));
    CHECK(minLift > 0.0f);
    // 끈 설정은 움직이지 않는다.
    const Game::ItemVisualSettings off{ .spinPeriodSeconds = 0.0f, .hoverBase = 0.0f, .bobAmplitude = 0.0f, .phasePerItem = 0.0f };
    const Game::ItemVisualPose still = Game::EvaluateItemVisual(off, 99.0, 5);
    CHECK(still.lift == 0.0f);
    CHECK(still.yaw == 0.0f);
}

TEST_CASE("render sim time interpolates ticks and keeps precision after long play")
{
    CHECK(Game::RenderSimSeconds(10, 11, 0.5, 1.0 / 120.0) == doctest::Approx(10.5 / 120.0));
    CHECK(Game::RenderSimSeconds(10, 10, 0.75, 1.0 / 120.0) == doctest::Approx(10.0 / 120.0));
    // 하루 넘게 돈 뒤에도 주기로 나눈 자세가 시작 직후와 같다 (6 s × 14,400 = 86,400 s).
    const Game::ItemVisualSettings settings;
    const double day = 86400.0;
    const Game::ItemVisualPose start = Game::EvaluateItemVisual(settings, 1.25, 2);
    const Game::ItemVisualPose afterDay = Game::EvaluateItemVisual(settings, day + 1.25, 2);
    CHECK(afterDay.lift == doctest::Approx(start.lift).epsilon(1e-4));
    CHECK(afterDay.yaw == doctest::Approx(start.yaw).epsilon(1e-4));
}