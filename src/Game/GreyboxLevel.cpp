// 그레이박스 레벨 (M9-3 결정 0055, M9-4 결정 0059). Sponza 중정 바닥 위에 박스로 지은 경기장이다. M11부터 테스트·비교 레벨이다
// (--level greybox, 결정 0080·0081). 값은 M9~M10과 같다.
//
// - Sponza(배경)와는 충돌하지 않는다. 그래서 경기장을 벽으로 막아 캐릭터가 Sponza 기둥에 닿지 않게 하고, 바닥은 Sponza 바닥보다 높여
//   중정의 화분(높이 약 0.58 m)이 바닥 안에 묻히게 한다.
// - 바닥에 구멍(pit)이 하나 있다. 빠져서 killY 아래로 떨어지면 실패다 (M9-4, 결정 0060).
// - 카메라 팔(스프링 암)은 경기장 상자와 함께 카메라 전용 상자(Sponza 기둥 줄, 끝 벽, 바닥 아래)에 막힌다.
//
// Sponza(glTF 배율 0.008)의 기둥 줄 안쪽 면은 z ≈ −1.46 / 2.11, 중정 화분은 z −1.5~−0.98 / 1.55~2.0이다
// (glTF 접근자 min/max에 배율을 곱하고 z를 뒤집어 확인).
#include "Game/Level.h"

#include <array>
#include <vector>

namespace
{
    using Game::LevelBox;
    using Game::LevelBoxKind;
    using Math::Vec3;

    constexpr float kFloorTop = 0.75f;  // 바닥 윗면 (Sponza 바닥 y ≈ −0.02, 화분 꼭대기 0.58)
    constexpr float kCenterZ = 0.32f;   // 기둥 줄 안쪽 면 z −1.46 / 2.11의 가운데 (엔진 좌표)
    constexpr float kInnerHalfZ = 1.5f; // 벽 안쪽 반폭
    constexpr float kZMin = kCenterZ - kInnerHalfZ; // −1.18
    constexpr float kZMax = kCenterZ + kInnerHalfZ; // 1.82
    constexpr float kWall = 0.2f;       // 벽 두께
    constexpr float kWallTop = 2.75f;   // 옆벽: 바닥 위 2.0 m. 높은 블록(1.65)에서 점프(1.1 m)해도 넘지 못한다
    constexpr float kEndWallTop = 1.25f; // 끝 벽(난간): 바닥 위 0.5 m. 걸어서는 못 나가고, 넘어 뛰면 떨어진다
    constexpr float kXMin = -6.0f;
    constexpr float kXMax = 6.0f;
    constexpr float kPitMin = -1.0f;    // 바닥 구멍 x 범위 (1.6 m, 걸으며 점프하면 건넌다)
    constexpr float kPitMax = 0.6f;

    constexpr LevelBox Box(Vec3 min, Vec3 max, LevelBoxKind kind)
    {
        return { { min, max }, kind };
    }

    constexpr std::array kBoxes = {
        // 바닥: 이음매(x = −3.5)가 있는 두 장, 구멍, 나머지 한 장.
        Box({ kXMin, 0.0f, kZMin }, { -3.5f, kFloorTop, kZMax }, LevelBoxKind::Floor),
        Box({ -3.5f, 0.0f, kZMin }, { kPitMin, kFloorTop, kZMax }, LevelBoxKind::Floor),
        Box({ kPitMax, 0.0f, kZMin }, { kXMax, kFloorTop, kZMax }, LevelBoxKind::Floor),
        // 벽: −Z 쪽은 이음매(x = 0)가 있는 두 장.
        Box({ kXMin - kWall, 0.0f, kZMin - kWall }, { 0.0f, kWallTop, kZMin }, LevelBoxKind::Wall),
        Box({ 0.0f, 0.0f, kZMin - kWall }, { kXMax + kWall, kWallTop, kZMin }, LevelBoxKind::Wall),
        Box({ kXMin - kWall, 0.0f, kZMax }, { kXMax + kWall, kWallTop, kZMax + kWall }, LevelBoxKind::Wall),
        // 끝 벽은 낮은 난간이다: 캐릭터 뒤 카메라(팔 3.2 m, pitch 0.35)가 끝 벽에 막히거나 가리지 않게. 넘어 뛰면 구역 밖으로 떨어진다.
        Box({ kXMin - kWall, 0.0f, kZMin }, { kXMin, kEndWallTop, kZMax }, LevelBoxKind::Wall),
        Box({ kXMax, 0.0f, kZMin }, { kXMax + kWall, kEndWallTop, kZMax }, LevelBoxKind::Wall),
        // 블록: 기둥(가운데 줄에서 +Z로 비켜 있다), 낮은 단(0.45 m), 높은 단(0.9 m), 얇은 울타리(0.1 m 두께, 0.6 m 높이).
        Box({ -2.6f, kFloorTop, kCenterZ + 0.62f }, { -2.2f, kWallTop, kCenterZ + 1.02f }, LevelBoxKind::Block),
        Box({ 2.0f, kFloorTop, kZMin }, { 3.0f, kFloorTop + 0.45f, kCenterZ - 0.28f }, LevelBoxKind::Block),
        Box({ 3.0f, kFloorTop, kZMin }, { 4.2f, kFloorTop + 0.9f, kCenterZ - 0.28f }, LevelBoxKind::Block),
        Box({ 4.9f, kFloorTop, kCenterZ - 0.28f }, { 5.0f, kFloorTop + 0.6f, kZMax }, LevelBoxKind::Block),
        // 카메라 전용: Sponza 기둥 줄 두 개, 양 끝 벽, Sponza 바닥 아래.
        Box({ -16.0f, -3.0f, 2.07f }, { 16.0f, 14.0f, 12.0f }, LevelBoxKind::CameraBlocker),
        Box({ -16.0f, -3.0f, -12.0f }, { 16.0f, 14.0f, -1.42f }, LevelBoxKind::CameraBlocker),
        Box({ -16.0f, -3.0f, -12.0f }, { -10.8f, 14.0f, 12.0f }, LevelBoxKind::CameraBlocker),
        Box({ 10.0f, -3.0f, -12.0f }, { 16.0f, 14.0f, 12.0f }, LevelBoxKind::CameraBlocker),
        Box({ -16.0f, -3.0f, -12.0f }, { 16.0f, -0.02f, 12.0f }, LevelBoxKind::CameraBlocker),
    };

    // 달리는 길(lane): 바닥 위 z = kLaneZ 줄은 낮은 단(z < 0.04)과 기둥(z > 0.94)에 닿지 않고, 울타리(x 4.9)만 넘어야 한다.
    constexpr float kLaneZ = kCenterZ + 0.13f;
    constexpr float kItemY = kFloorTop + 0.45f; // 걸어서 몸 중심 높이
    // 아이템 다섯: 시작 가까이(걸어서), 구멍 위(점프 중), 구멍 건너, 높은 단 앞(걸어서), 울타리 위(점프 중).
    constexpr std::array kItems = {
        Vec3{ -3.3f, kItemY, kLaneZ },
        Vec3{ 0.2f, kFloorTop + 1.25f, kLaneZ },
        Vec3{ 1.5f, kItemY, kLaneZ },
        Vec3{ 3.4f, kItemY, kLaneZ },
        Vec3{ 4.95f, kFloorTop + 1.0f, kLaneZ },
    };
    static_assert(kItems.size() <= Game::kMaxItems);
    constexpr float kTimeLimitSeconds = 30.0f;

    // 규칙 경로 (결정 0063, M11-2에서 웨이포인트로 옮김): 달리는 길을 따라 +X로, x −1.9에서 점프(구멍: x −2.6~−0.7에서 뛰면 건넌다),
    // x 3.3에서 점프(울타리: 2.74~4.1). 걷기 4 m/s, 점프 0.77 s. 클리어 전에 W만 눌러 구멍에 떨어져 본다 (routeFallsFirst).
    constexpr std::array kRoute = {
        Game::RouteWaypoint{ -1.9f, kLaneZ, Game::kRouteJump },
        Game::RouteWaypoint{ 3.3f, kLaneZ, Game::kRouteJump },
        Game::RouteWaypoint{ 5.4f, kLaneZ, 0 },
    };

    struct Built
    {
        std::vector<Game::Aabb> solids;
        std::vector<Game::Aabb> cameraSolids;
        Game::LevelData level;
    };

    Built Build()
    {
        Built built;
        for (const LevelBox& box : kBoxes)
        {
            if (box.kind != LevelBoxKind::CameraBlocker)
            {
                built.solids.push_back(box.bounds);
            }
            built.cameraSolids.push_back(box.bounds);
        }
        Game::LevelData& level = built.level;
        level.id = Game::LevelId::Greybox;
        level.boxes = kBoxes;
        level.solids = built.solids;
        level.cameraSolids = built.cameraSolids;
        level.floorTop = kFloorTop;
        level.centerZ = kCenterZ;
        level.spawn = { -4.5f, kFloorTop, kLaneZ };
        level.spawnYaw = 0.5f * 3.14159265358979f; // +X (경기장의 긴 축)
        level.killY = -1.5f;                        // Sponza 바닥(−0.02) 아래로 캐릭터가 다 묻힌 뒤
        level.items = kItems;
        level.timeLimitSeconds = kTimeLimitSeconds;
        level.drawBoxes = true;
        level.route = kRoute;
        level.routeFallsFirst = true;
        return built;
    }
}

const Game::LevelData& Game::Levels::Greybox()
{
    // 처음 부를 때 한 번 만든다 (C++11 이후 함수 정적 초기화는 스레드 안전). vector가 옮겨지지 않으므로 span이 유효하다.
    static const Built built = Build();
    return built.level;
}
