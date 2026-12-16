// 레벨 선택과 Sponza 1층 레벨 (src/Game, M11-1, 결정 0081, 0082; M11-2, 결정 0084, 0085): 레벨 데이터, 월드의 레벨, 기록 머리의 레벨 식별자,
// 레벨별 재생 결정론, Sponza 충돌 상자(겹침·터널링 없음, 이음매 미끄러짐), 카메라 막이, Sponza 아이템과 규칙 경로(클리어, 기록·재생).
#include "Game/Character.h"
#include "Game/Collision.h"
#include "Game/GameLoop.h"
#include "Game/GameWorld.h"
#include "Game/InputRecord.h"
#include "Game/Level.h"
#include "Game/Route.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace
{
    using Game::Aabb;
    using Game::GamePhase;
    using Game::LevelId;
    using Math::Vec3;

    constexpr float kDt = 1.0f / 120.0f;
    constexpr int64_t kTicksPerSecond = 10'000'000;
    constexpr Vec3 kHalf = Game::CharacterConstants::kHalfExtents;
    constexpr float kSkin = Game::CollisionConstants::kSkin;
    // Sponza 1층 홀 안쪽 (걸레받이 안쪽 면, tools/sponza-collision.py의 SKIRT).
    constexpr float kHallXMin = -11.39f;
    constexpr float kHallXMax = 10.38f;
    constexpr float kHallZMin = -4.56f;
    constexpr float kHallZMax = 5.11f;

    const Game::LevelData& Sponza()
    {
        return Game::GetLevel(LevelId::Sponza);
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

    Game::TickInput Held(uint32_t buttons)
    {
        Game::TickInput input;
        input.buttons = buttons;
        return input;
    }

    // Vec3 축 접근 (0 = x, 1 = y, 2 = z).
    float& At(Vec3& v, int axis)
    {
        return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
    }

    float At(const Vec3& v, int axis)
    {
        return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
    }

    std::filesystem::path TempPath(const char* name)
    {
        return std::filesystem::temp_directory_path() / (std::string("myengine_game_tests_") + name);
    }

    // 무작위 플레이 (CharacterTests의 것과 같은 규칙): 30 스텝마다 이동 키 조합, 2.5 % 점프, 마우스 X ±20, Y ±4.
    Game::TickInput RandomInput(std::mt19937& rng, int step, uint32_t& held)
    {
        if (step % 30 == 0)
        {
            held = rng() & (Game::kButtonForward | Game::kButtonBack | Game::kButtonLeft | Game::kButtonRight | Game::kButtonSprint);
        }
        Game::TickInput input;
        input.buttons = held;
        input.pressed = (rng() % 40 == 0) ? Game::kButtonJump : 0u;
        input.mouseDx = static_cast<int32_t>(rng() % 41) - 20;
        input.mouseDy = static_cast<int32_t>(rng() % 9) - 4;
        return input;
    }
}

TEST_CASE("level names parse both ways and unknown record values are rejected")
{
    for (const LevelId level : { LevelId::Greybox, LevelId::Sponza })
    {
        const std::string name = Game::LevelName(level);
        LevelId parsed = level == LevelId::Greybox ? LevelId::Sponza : LevelId::Greybox;
        REQUIRE(Game::ParseLevel(std::wstring(name.begin(), name.end()), parsed));
        CHECK(parsed == level);
        CHECK(Game::GetLevel(level).id == level);
        CHECK(Game::IsKnownLevel(static_cast<uint32_t>(level)));
    }
    LevelId unchanged = LevelId::Sponza;
    CHECK_FALSE(Game::ParseLevel(L"courtyard", unchanged));
    CHECK(unchanged == LevelId::Sponza);
    CHECK_FALSE(Game::IsKnownLevel(Game::kLevelCount));
    // 그레이박스는 0이다: 레벨 식별자가 없던 기록(머리의 위 32비트 0)이 그레이박스로 읽힌다.
    CHECK(static_cast<uint32_t>(LevelId::Greybox) == 0);
    CHECK(Game::GetLevel(LevelId::Greybox).drawBoxes);
    CHECK_FALSE(Sponza().drawBoxes);
}

TEST_CASE("sponza level data: boxes are well formed and inside the hall, spawn and items are clear")
{
    const Game::LevelData& level = Sponza();
    CHECK(level.floorTop == -0.02f);
    CHECK(level.solids.size() == 59);
    CHECK(level.cameraSolids.size() == 69);
    size_t solids = 0;
    for (const Game::LevelBox& box : level.boxes)
    {
        CAPTURE(box.bounds.min.x);
        CAPTURE(box.bounds.min.z);
        CHECK(box.bounds.min.x < box.bounds.max.x);
        CHECK(box.bounds.min.y < box.bounds.max.y);
        CHECK(box.bounds.min.z < box.bounds.max.z);
        if (box.kind == Game::LevelBoxKind::CameraBlocker)
        {
            continue;
        }
        // solids는 boxes의 CameraBlocker 아닌 것과 같은 순서다 (충돌 판정 순서).
        REQUIRE(solids < level.solids.size());
        CHECK(std::memcmp(&level.solids[solids], &box.bounds, sizeof(Aabb)) == 0);
        ++solids;
        // 바닥과 벽 말고는 홀 안에 있다 (벽 속으로 0.1 m까지 들어가 벽과 겹친다).
        if (box.kind == Game::LevelBoxKind::Block)
        {
            CHECK(box.bounds.min.x >= kHallXMin - 0.11f);
            CHECK(box.bounds.max.x <= kHallXMax + 0.11f);
            CHECK(box.bounds.min.z >= kHallZMin - 0.11f);
            CHECK(box.bounds.max.z <= kHallZMax + 0.11f);
            CHECK(box.bounds.min.y >= level.floorTop);
        }
    }
    CHECK(solids == level.solids.size());

    const Game::WorldState initial = Game::InitialWorld(GamePhase::Free, 0.0f, 0.0f, LevelId::Sponza);
    CHECK_FALSE(OverlapsAny(initial.player.position, level.solids));
    CHECK(initial.player.position.y == doctest::Approx(level.floorTop + kHalf.y + kSkin));
    REQUIRE(level.items.size() >= 1);
    CHECK(level.items.size() <= Game::kMaxItems);
    for (uint32_t i = 0; i < level.items.size(); ++i)
    {
        const Aabb item = Game::ItemBounds(level, i);
        for (const Aabb& box : level.solids)
        {
            CHECK_FALSE(Game::Overlaps((item.min + item.max) * 0.5f, Vec3(Game::kItemHalf), box));
        }
        CHECK(item.min.x > kHallXMin);
        CHECK(item.max.x < kHallXMax);
        CHECK(item.min.z > kHallZMin);
        CHECK(item.max.z < kHallZMax);
        // 아이템 중심은 그 자리에 선 캐릭터의 중심이다: 바닥이나 아래 있는 상자(화분, 팔각 받침) 윗면 + 반높이.
        float support = level.floorTop;
        for (const Aabb& box : level.solids)
        {
            const Vec3 c = level.items[i];
            if (box.min.x <= c.x && c.x <= box.max.x && box.min.z <= c.z && c.z <= box.max.z && box.max.y <= c.y)
            {
                support = std::max(support, box.max.y);
            }
        }
        CHECK(level.items[i].y == doctest::Approx(support + kHalf.y).epsilon(1e-5));
        // 위에 선 물체가 있으면 바닥에 서서는 닿지 않는다: 아이템에 닿는 자리(반폭 + 아이템 반변 안)의 캐릭터 상자가 그 물체와 겹친다.
        if (support > level.floorTop)
        {
            for (const Vec3 offset : { Vec3(0.48f, 0.0f, 0.0f), Vec3(-0.48f, 0.0f, 0.0f), Vec3(0.0f, 0.0f, 0.48f), Vec3(0.0f, 0.0f, -0.48f) })
            {
                const Vec3 standing{ level.items[i].x + offset.x * 0.99f, level.floorTop + kHalf.y + kSkin, level.items[i].z + offset.z * 0.99f };
                CHECK(OverlapsAny(standing, level.solids));
            }
        }
    }
    // 경로의 웨이포인트는 홀 안이고, 바닥에 선 캐릭터가 화분·받침 위 점 말고는 상자와 겹치지 않는다.
    REQUIRE(level.route.size() >= level.items.size());
    for (const Game::RouteWaypoint& point : level.route)
    {
        CAPTURE(point.x);
        CAPTURE(point.z);
        CHECK(point.x > kHallXMin + kHalf.x);
        CHECK(point.x < kHallXMax - kHalf.x);
        CHECK(point.z > kHallZMin + kHalf.z);
        CHECK(point.z < kHallZMax - kHalf.z);
        bool onItem = false;
        for (const Vec3& item : level.items)
        {
            onItem = onItem || (item.x == point.x && item.z == point.z);
        }
        if (!onItem)
        {
            CHECK_FALSE(OverlapsAny({ point.x, level.floorTop + kHalf.y + kSkin, point.z }, level.solids));
        }
    }
    CHECK_FALSE(level.routeFallsFirst);
}

TEST_CASE("the world keeps its level through restarts, steps against that level, and does not hash the level")
{
    Game::WorldState sponza = Game::InitialWorld(GamePhase::Playing, 0.0f, kDt, LevelId::Sponza);
    CHECK(sponza.level == LevelId::Sponza);
    CHECK(sponza.player.position.x == Sponza().spawn.x);
    CHECK(sponza.timeLimitSeconds == Sponza().timeLimitSeconds);
    CHECK(Game::ItemCount(sponza) == Sponza().items.size());

    // 재시작해도 레벨은 그대로다.
    Game::TickInput restart;
    restart.pressed = Game::kButtonRestart;
    Game::StepWorld(sponza, restart, kDt);
    CHECK(sponza.restarts == 1);
    CHECK(sponza.level == LevelId::Sponza);
    CHECK(sponza.player.position.x == Sponza().spawn.x);

    // 스폰(중정, +X를 봄)에서 D(카메라 오른쪽 = −Z)를 누르면 커튼(z −1.51 면)에 막힌다.
    for (int i = 0; i < 360; ++i)
    {
        Game::StepWorld(sponza, Held(Game::kButtonRight), kDt);
    }
    CHECK(sponza.player.position.z == doctest::Approx(-1.51f + kHalf.z + kSkin).epsilon(1e-4));
    CHECK(sponza.player.grounded == 1);
    CHECK(sponza.phase == GamePhase::Playing);

    // 레벨 번호는 해시에 들어가지 않는다 (한 실행의 상수, 기록 머리에 있다): 그레이박스 해시가 M10과 같게.
    Game::WorldState greybox = Game::InitialWorld();
    Game::WorldState relabeled = greybox;
    relabeled.level = LevelId::Sponza;
    CHECK(Game::HashWorld(greybox) == Game::HashWorld(relabeled));
    // 레벨이 다르면 처음 상태(스폰)부터 달라 해시가 다르다.
    CHECK(Game::HashWorld(greybox) != Game::HashWorld(Game::InitialWorld(GamePhase::Free, 0.0f, 0.0f, LevelId::Sponza)));
}

TEST_CASE("input record header carries the level in the upper half of the start word, old records read as greybox")
{
    const std::filesystem::path path = TempPath("level_header.bin");
    std::string error;
    {
        Game::InputRecordWriter writer;
        REQUIRE(writer.Open(path, 120, error, { 1500, static_cast<uint64_t>(GamePhase::Title), static_cast<uint32_t>(LevelId::Sponza) }));
        writer.Append({}, 42);
        CHECK(writer.Close());
    }
    {
        // 파일의 시작 상태 칸 (머리 24 ~ 31 바이트): 아래 32비트 단계, 위 32비트 레벨.
        std::ifstream file(path, std::ios::binary);
        std::array<char, Game::kInputRecordHeaderBytes> header{};
        file.read(header.data(), header.size());
        uint64_t word = 0;
        std::memcpy(&word, header.data() + 24, sizeof(word));
        CHECK(word == ((uint64_t{ 1 } << 32) | static_cast<uint64_t>(GamePhase::Title)));
    }
    Game::InputRecording recording;
    REQUIRE(Game::LoadInputRecording(path, recording, error));
    CHECK(recording.meta.timeLimitMs == 1500);
    CHECK(recording.meta.startPhase == static_cast<uint64_t>(GamePhase::Title));
    CHECK(recording.meta.level == static_cast<uint32_t>(LevelId::Sponza));

    // M9~M10이 쓴 머리: 시작 상태 칸이 단계 번호뿐이다 (위 32비트 0). 형식 버전 1 그대로 읽히고 그레이박스다.
    const auto writeRaw = [&](uint64_t startWord)
    {
        std::array<uint8_t, Game::kInputRecordHeaderBytes> header{};
        std::memcpy(header.data(), "MYGINPUT", 8);
        const uint32_t fields[4] = { Game::kInputRecordVersion, 120, Game::kInputRecordEntryBytes, 5000 };
        std::memcpy(header.data() + 8, fields, sizeof(fields));
        std::memcpy(header.data() + 24, &startWord, sizeof(startWord));
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(header.data()), header.size());
    };
    writeRaw(static_cast<uint64_t>(GamePhase::Playing));
    Game::InputRecording old;
    REQUIRE(Game::LoadInputRecording(path, old, error));
    CHECK(old.meta.startPhase == static_cast<uint64_t>(GamePhase::Playing));
    CHECK(old.meta.level == static_cast<uint32_t>(LevelId::Greybox));
    CHECK(old.meta.timeLimitMs == 5000);

    // 모르는 레벨 번호도 읽기는 한다. 받는 쪽(게임)이 IsKnownLevel로 거부한다.
    writeRaw((uint64_t{ 7 } << 32) | static_cast<uint64_t>(GamePhase::Title));
    Game::InputRecording unknown;
    REQUIRE(Game::LoadInputRecording(path, unknown, error));
    CHECK(unknown.meta.level == 7);
    CHECK_FALSE(Game::IsKnownLevel(unknown.meta.level));
    std::filesystem::remove(path);
}

TEST_CASE("a sponza recording replays to the same hashes from its header, and not on the greybox level")
{
    const std::filesystem::path path = TempPath("sponza_replay.bin");
    std::string error;
    Game::GameLoopSettings settings;
    settings.level = LevelId::Sponza;
    settings.startPhase = GamePhase::Playing;
    uint64_t recordedHash = 0;
    {
        Game::GameLoop loop(settings, kTicksPerSecond);
        Game::InputRecordWriter writer;
        REQUIRE(writer.Open(path, settings.stepsPerSecond, error,
            { 0, static_cast<uint64_t>(settings.startPhase), static_cast<uint32_t>(settings.level) }));
        loop.SetRecorder(&writer);
        std::mt19937 rng(5);
        uint32_t held = 0;
        for (int frame = 0; frame < 1200; ++frame)
        {
            const Game::TickInput input = RandomInput(rng, frame, held);
            loop.AddInputSample(input.buttons, input.pressed, input.mouseDx, input.mouseDy);
            loop.Advance(kTicksPerSecond / 97 + (rng() % 50000));
        }
        CHECK(writer.Close());
        recordedHash = loop.Hash();
        REQUIRE(loop.Steps() > 1000);
    }
    Game::InputRecording recording;
    REQUIRE(Game::LoadInputRecording(path, recording, error));
    REQUIRE(Game::IsKnownLevel(recording.meta.level));

    for (const uint32_t frameHz : { 60u, 240u })
    {
        CAPTURE(frameHz);
        Game::GameLoopSettings replaySettings;
        replaySettings.level = static_cast<LevelId>(recording.meta.level);
        replaySettings.startPhase = static_cast<GamePhase>(recording.meta.startPhase);
        Game::GameLoop loop(replaySettings, kTicksPerSecond);
        loop.SetReplay(&recording);
        for (int i = 0; i < 100000 && !loop.ReplayFinished(); ++i)
        {
            loop.AddInputSample(0, 0, 0, 0);
            loop.Advance(kTicksPerSecond / frameHz);
        }
        CHECK(loop.ReplayFinished());
        CHECK(loop.ReplayMismatches() == 0);
        CHECK(loop.Hash() == recordedHash);
    }

    // 같은 기록을 그레이박스 레벨로 돌리면 첫 스텝부터 어긋난다 (그래서 레벨을 머리에 둔다).
    Game::GameLoopSettings wrong;
    wrong.level = LevelId::Greybox;
    wrong.startPhase = static_cast<GamePhase>(recording.meta.startPhase);
    Game::GameLoop loop(wrong, kTicksPerSecond);
    loop.SetReplay(&recording);
    for (int i = 0; i < 100000 && !loop.ReplayFinished(); ++i)
    {
        loop.AddInputSample(0, 0, 0, 0);
        loop.Advance(kTicksPerSecond / 120);
    }
    CHECK(loop.FirstMismatchStep() == 1);
    std::filesystem::remove(path);
}

TEST_CASE("sponza level: random play never leaves the character inside a box, never tunnels and never falls")
{
    const Game::LevelData& level = Sponza();
    std::vector<Aabb> expanded;
    for (const Aabb& box : level.solids)
    {
        const Vec3 grow = kHalf - Vec3(1.0e-4f);
        expanded.push_back({ box.min - grow, box.max + grow });
    }
    // 시드 셋 × 2만 스텝. 시작 위치를 중정, 양 끝, 회랑으로 바꿔 홀 전체를 다닌다.
    const Vec3 starts[] = { level.spawn, { 9.0f, level.floorTop, 0.3f }, { 0.0f, level.floorTop, 3.8f }, { -5.0f, level.floorTop, -3.2f } };
    uint32_t jumps = 0;
    float xMin = 1e9f;
    float xMax = -1e9f;
    float zMin = 1e9f;
    float zMax = -1e9f;
    for (uint32_t s = 0; s < std::size(starts); ++s)
    {
        Game::WorldState state = Game::InitialWorld(GamePhase::Free, 0.0f, 0.0f, LevelId::Sponza);
        state.player.position = starts[s] + Vec3(0.0f, kHalf.y + kSkin, 0.0f);
        REQUIRE_FALSE(OverlapsAny(state.player.position, level.solids));
        std::mt19937 rng(100 + s);
        uint32_t held = 0;
        for (int i = 0; i < 20000; ++i)
        {
            const Vec3 before = state.player.position;
            const bool grounded = state.player.grounded != 0;
            const Game::TickInput input = RandomInput(rng, i, held);
            Game::StepWorld(state, input, kDt);
            jumps += (grounded && input.pressed != 0) ? 1 : 0;
            REQUIRE_FALSE(OverlapsAny(state.player.position, level.solids));
            // 시작과 끝 중심을 잇는 선분이 (반크기만큼 키운) 상자를 지나지 않는다 (터널링, 모서리 자르기).
            CHECK(Game::RayCast(before, state.player.position - before, expanded) == 1.0f);
            xMin = std::min(xMin, state.player.position.x);
            xMax = std::max(xMax, state.player.position.x);
            zMin = std::min(zMin, state.player.position.z);
            zMax = std::max(zMax, state.player.position.z);
        }
        CHECK(state.player.teleports == 0);
    }
    CHECK(jumps > 200);
    // 홀 안에만 있다 (보이지 않는 곳으로 빠지지 않는다).
    CHECK(xMin > kHallXMin);
    CHECK(xMax < kHallXMax);
    CHECK(zMin > kHallZMin);
    CHECK(zMax < kHallZMax);
    MESSAGE("jumps " << jumps << ", x " << xMin << ".." << xMax << ", z " << zMin << ".." << zMax);
}

TEST_CASE("sponza level: sliding along any obstacle face at walking height never stalls at a seam")
{
    // 0055의 이음매 장면을 레벨 상자 전체에: 캐릭터를 상자 옆면 앞에 세우고 면을 대각으로 누르며 면을 따라 미끄러진다.
    // 면을 따라만 쓸었을 때 막히지 않는 스텝(앞이 열려 있음)에서, 대각으로 누른 이동이 면 방향으로 반 스텝도 못 가면 멈칫이다.
    const Game::LevelData& level = Sponza();
    const std::span<const Aabb> solids = level.solids;
    const float y = level.floorTop + kHalf.y + kSkin;
    const float step = Game::CharacterConstants::kWalkSpeed * kDt;
    uint32_t faces = 0;
    uint32_t steps = 0;
    uint32_t stalls = 0;
    for (size_t b = 0; b < solids.size(); ++b)
    {
        const Aabb& box = solids[b];
        if (box.max.y <= y - kHalf.y || box.min.y >= y + kHalf.y)
        {
            continue; // 걷는 캐릭터 높이에 없다 (바닥)
        }
        for (int axis : { 0, 2 })
        {
            const int tangentAxis = axis == 0 ? 2 : 0;
            for (int side : { -1, 1 })
            {
                const float face = side < 0 ? At(box.min, axis) : At(box.max, axis);
                for (int direction : { -1, 1 })
                {
                    Vec3 position;
                    At(position, axis) = face + static_cast<float>(side) * (At(kHalf, axis) + kSkin);
                    position.y = y;
                    At(position, tangentAxis) = (direction > 0 ? At(box.min, tangentAxis) : At(box.max, tangentAxis)) - static_cast<float>(direction) * 0.25f;
                    if (OverlapsAny(position, solids))
                    {
                        continue; // 면 앞에 설 자리가 없다 (벽 속, 이웃 상자)
                    }
                    ++faces;
                    Vec3 delta;
                    At(delta, axis) = -static_cast<float>(side) * step;
                    At(delta, tangentAxis) = static_cast<float>(direction) * step;
                    Vec3 along;
                    At(along, tangentAxis) = static_cast<float>(direction) * step;
                    const float end = direction > 0 ? At(box.max, tangentAxis) + At(kHalf, tangentAxis) : At(box.min, tangentAxis) - At(kHalf, tangentAxis);
                    for (int i = 0; i < 2000 && (At(position, tangentAxis) - end) * static_cast<float>(direction) < 0.0f; ++i)
                    {
                        const Game::SweepHit ahead = Game::SweepAabb(position, kHalf, along, solids);
                        if (ahead.hit)
                        {
                            break; // 앞이 막혔다 (안쪽 모서리): 멈추는 것이 맞다
                        }
                        Vec3 velocity = delta / kDt;
                        const float before = At(position, tangentAxis);
                        Game::MoveBody(Game::MoveMethod::Sweep, position, velocity, kHalf, delta, solids);
                        ++steps;
                        if ((At(position, tangentAxis) - before) * static_cast<float>(direction) < 0.5f * step)
                        {
                            ++stalls;
                            MESSAGE("stall at box " << b << " axis " << axis << " side " << side << " dir " << direction << " pos (" << position.x
                                                    << ", " << position.z << ")");
                        }
                    }
                }
            }
        }
    }
    CHECK(faces > 100);
    CHECK(steps > 5000);
    CHECK(stalls == 0);
    MESSAGE("faces " << faces << ", slide steps " << steps << ", stalls " << stalls);
}

TEST_CASE("sponza camera blockers: the arm stops at the outer wall, the curtain line and the aisle ceiling, and is open over the courtyard")
{
    const std::span<const Aabb> camera = Sponza().cameraSolids;
    const auto reach = [&](const Vec3& target, const Vec3& toward)
    {
        return Game::RayCast(target, toward * 3.2f, camera) * 3.2f;
    };
    // −Z 회랑 가운데 (z −3.2), 머리 높이 0.9 m.
    // 바깥 벽 쪽 (−Z, 걸레받이 면 −4.56): 1.36 m.
    CHECK(reach({ -3.5f, 0.9f, -3.2f }, { 0.0f, 0.0f, -1.0f }) == doctest::Approx(1.36f).epsilon(1e-3));
    // 중정 쪽 (+Z, 커튼 뒷면 −1.71): 1.49 m. 커튼 위 아치(y 2.3)로도 넘어가지 않는다.
    CHECK(reach({ -3.5f, 0.9f, -3.2f }, { 0.0f, 0.0f, 1.0f }) == doctest::Approx(1.49f).epsilon(1e-3));
    CHECK(reach({ -3.5f, 2.3f, -3.2f }, { 0.0f, 0.0f, 1.0f }) == doctest::Approx(1.49f).epsilon(1e-3));
    // 커튼과 기둥 사이 틈 (x −5.22, 커튼 −7.57..−5.27, 기둥 −5.17..−4.76)도 막힌다.
    CHECK(reach({ -5.22f, 0.9f, -3.2f }, { 0.0f, 0.0f, 1.0f }) == doctest::Approx(1.49f).epsilon(1e-3));
    // 위 (천장 3.32): 2.42 m.
    CHECK(reach({ -3.5f, 0.9f, -3.2f }, { 0.0f, 1.0f, 0.0f }) == doctest::Approx(2.42f).epsilon(1e-3));
    // 양 끝 구역도 천장 아래다.
    CHECK(reach({ -9.9f, 0.9f, 0.3f }, { 0.0f, 1.0f, 0.0f }) == doctest::Approx(2.42f).epsilon(1e-3));
    // 중정 가운데에서 위로, 비스듬히 위로는 열려 있다 (하늘).
    CHECK(reach({ 0.0f, 0.9f, 0.32f }, { 0.0f, 1.0f, 0.0f }) == doctest::Approx(3.2f));
    const Vec3 up = Math::Normalize(Vec3(-0.36f, 0.93f, 0.0f));
    CHECK(reach({ 0.0f, 0.9f, 0.32f }, up) == doctest::Approx(3.2f));
    // 중정에서 회랑 쪽으로 2층 높이를 지나가는 반직선은 천장 고리(y 3.32 위, z < −1.84)에 막힌다.
    CHECK(reach({ 0.0f, 1.5f, -0.9f }, Math::Normalize(Vec3(0.0f, 0.8f, -0.6f))) < 3.2f);
    // 바닥 아래로도 내려가지 않는다 (바닥 상자 윗면 −0.02).
    CHECK(reach({ 0.0f, 0.9f, 0.32f }, { 0.0f, -1.0f, 0.0f }) == doctest::Approx(0.92f).epsilon(1e-3));
}

namespace
{
    struct RouteRun
    {
        GamePhase phase = GamePhase::Playing;
        uint32_t steps = 0;
        uint32_t waypointJumps = 0;
        uint32_t stuckJumps = 0;
        float minY = 1e9f;
    };

    // 월드 안 규칙 경로 (AutoInput과 같은 RouteFollower): 스폰에서 클리어까지.
    RouteRun RunSponzaRoute(float dt, uint32_t maxSteps)
    {
        Game::WorldState state = Game::InitialWorld(GamePhase::Playing, 600.0f, dt, LevelId::Sponza);
        Game::RouteFollower follower(Sponza().route);
        RouteRun run;
        while (state.phase == GamePhase::Playing && run.steps < maxSteps)
        {
            const Game::RouteSteer steer = follower.Update(state.player.position, state.view.yaw, state.player.grounded != 0, dt);
            Game::StepWorld(state, Game::RouteTickInput(steer), dt);
            run.minY = std::min(run.minY, state.player.position.y);
            ++run.steps;
        }
        run.phase = state.phase;
        run.waypointJumps = follower.WaypointJumps();
        run.stuckJumps = follower.StuckJumps();
        return run;
    }
}

TEST_CASE("sponza rules route: the in-world route collects every item at 60 and 120 Hz, well inside the time limit")
{
    for (const float rate : { 120.0f, 60.0f })
    {
        CAPTURE(rate);
        const RouteRun run = RunSponzaRoute(1.0f / rate, static_cast<uint32_t>(rate * 60.0f));
        CHECK(run.phase == GamePhase::Cleared);
        // 화분과 팔각 받침에 한 번씩 뛰어 오른다.
        CHECK(run.waypointJumps == 2);
        const float seconds = static_cast<float>(run.steps) / rate;
        CHECK(seconds < 0.5f * Sponza().timeLimitSeconds);
        // 떨어지지 않는다 (바닥 위).
        CHECK(run.minY > Sponza().floorTop);
        MESSAGE("route at " << rate << " Hz: cleared in " << run.steps << " steps (" << seconds << " s), waypoint jumps " << run.waypointJumps
                            << ", stuck jumps " << run.stuckJumps);
    }
}

namespace
{
    // Sponza 규칙 경로를 닫힌 고리로 도는 봇 (AutoInput::RunRulesRoute와 같은 차례): 시작 → 클리어 → R → 시간 초과 → R. 떨어지지 않는다.
    struct SponzaRulesBot
    {
        int stage = 0;
        Game::RouteFollower follower{ Sponza().route };

        void Sample(Game::GameLoop& loop)
        {
            const Game::WorldState& world = loop.Current();
            Game::TickInput input;
            switch (stage)
            {
            case 0:
                if (world.phase == GamePhase::Title) { input.pressed = Game::kButtonStart; }
                else if (world.phase == GamePhase::Playing) { stage = 1; }
                break;
            case 1:
                if (world.phase == GamePhase::Playing)
                {
                    input = Game::RouteTickInput(follower.Update(world.player.position, world.view.yaw, world.player.grounded != 0, kDt));
                }
                else if (world.phase == GamePhase::Cleared) { input.pressed = Game::kButtonRestart; stage = 2; }
                break;
            case 2:
                if (world.phase == GamePhase::Failed) { input.pressed = Game::kButtonRestart; stage = 3; }
                break;
            default:
                break;
            }
            loop.AddInputSample(input.buttons | input.pressed, input.pressed, input.mouseDx, 0);
        }
    };
}

TEST_CASE("a sponza round (clear, restart, time up, restart) replays to the same states under any frame pacing")
{
    const std::filesystem::path path = TempPath("sponza_rules.bin");
    Game::GameLoopSettings settings;
    settings.level = LevelId::Sponza;
    settings.timeLimitSeconds = 20.0f;
    std::string error;
    uint64_t recordedHash = 0;
    Game::RuleStats recorded;
    {
        Game::GameLoop loop(settings, kTicksPerSecond);
        Game::InputRecordWriter writer;
        REQUIRE(writer.Open(path, settings.stepsPerSecond, error,
            { 20000, static_cast<uint64_t>(settings.startPhase), static_cast<uint32_t>(settings.level) }));
        loop.SetRecorder(&writer);
        SponzaRulesBot bot;
        std::mt19937 rng(23);
        for (int frame = 0; frame < 20000 && bot.stage < 3; ++frame)
        {
            bot.Sample(loop);
            loop.Advance(static_cast<int64_t>(kTicksPerSecond * (0.002 + 0.018 * (rng() % 1000) / 1000.0)));
        }
        for (int frame = 0; frame < 10; ++frame)
        {
            loop.AddInputSample(0, 0, 0, 0);
            loop.Advance(kTicksPerSecond / 60);
        }
        CHECK(writer.Close());
        recordedHash = loop.Hash();
        recorded = loop.Rules();
    }
    // 결정론 검사가 요구하는 전이 (시작, 클리어, 시간 초과, 재시작). 낙하는 없다.
    CHECK(recorded.starts == 1);
    CHECK(recorded.cleared == 1);
    CHECK(recorded.timeUp == 1);
    CHECK(recorded.restarts == 2);
    CHECK(recorded.fell == 0);

    Game::InputRecording recording;
    REQUIRE(Game::LoadInputRecording(path, recording, error));
    for (const int64_t frame : { kTicksPerSecond / 359, kTicksPerSecond / 60, kTicksPerSecond / 2 })
    {
        CAPTURE(frame);
        Game::GameLoopSettings replaySettings;
        replaySettings.level = static_cast<LevelId>(recording.meta.level);
        replaySettings.startPhase = static_cast<GamePhase>(recording.meta.startPhase);
        replaySettings.timeLimitSeconds = static_cast<float>(recording.meta.timeLimitMs) / 1000.0f;
        replaySettings.maxSteps = 0;
        Game::GameLoop loop(replaySettings, kTicksPerSecond);
        loop.SetReplay(&recording);
        for (int i = 0; i < 400000 && !loop.ReplayFinished(); ++i)
        {
            loop.AddInputSample(0, 0, 0, 0);
            loop.Advance(frame);
        }
        CHECK(loop.ReplayFinished());
        CHECK(loop.ReplayMismatches() == 0);
        CHECK(loop.Hash() == recordedHash);
        CHECK(loop.Rules().cleared == recorded.cleared);
        CHECK(loop.Rules().timeUp == recorded.timeUp);
        CHECK(loop.Rules().restarts == recorded.restarts);
    }
    std::filesystem::remove(path);
}
