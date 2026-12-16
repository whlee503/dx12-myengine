// Sponza 1층 레벨 (M11-1, 결정 0081·0082). Sponza 1층 홀 전체(x −11.43..10.42 × z −4.59..5.15, 바닥 y −0.02)가 놀이 구역이다.
//
// 충돌 상자는 tools/sponza-collision.py가 glTF 정점에서 뽑은 값이다 (게임은 실행 중에 glTF를 읽지 않는다, 결정 0077):
//   python -I tools/sponza-collision.py <Sponza.gltf>
// 걷는 높이(y 0.03 ~ 1.3 m)에 있는 보이는 물체만 상자다. 그 위의 주두·아치·벽 받침(y 1.4 이상)은 충돌하지 않는다.
// 상자마다 메시 대비 근사 오차는 docs/measurements/M11/의 충돌 근사 기록에 있다. 보이지 않는 벽은 없다: 경계는 바깥 벽(걸레받이 안쪽 면),
// 커튼(기둥 사이 아치를 바닥까지 막는다), 기둥이다. 중정과 회랑은 양 끝으로만 이어진다.
//
// 상자 순서가 충돌 판정 순서다 (결정 0055 결정론). 바닥, 벽, 문틀, 기둥, 커튼, 화분, 기둥 앞 장식, 팔각 받침(십자 둘), 사자 머리, 부조.
// 카메라 전용 상자(그리지 않음): 회랑·양 끝의 천장(2층 바닥 y 3.32 위, 중정 위만 하늘로 열림), 기둥 줄 평면(커튼 사이 틈과 아치),
// 양 끝 아치 위 띠 (결정 0082).
//
// 아이템·스폰·제한 시간·규칙 경로는 M11-2에서 정했다 (결정 0084, 0085).
#include "Game/Level.h"

#include <array>
#include <vector>

namespace
{
    using Game::LevelBox;
    using Game::LevelBoxKind;
    using Math::Vec3;

    constexpr float kFloorTop = -0.02f;
    constexpr float kCeiling = 3.32f;     // 회랑·양 끝 천장 (2층 바닥 아랫면)
    constexpr float kArchCrown = 3.03f;   // 양 끝 아치의 꼭대기 (그 위 천장까지는 벽)
    constexpr float kSky = 12.0f;
    constexpr float kCourtXMin = -8.24f;  // 천장이 뚫린 중정 위 (2층 바닥 primitive 9의 안쪽 가장자리)
    constexpr float kCourtXMax = 7.20f;
    constexpr float kCourtZMin = -1.84f;
    constexpr float kCourtZMax = 2.41f;

    constexpr LevelBox Box(Vec3 min, Vec3 max, LevelBoxKind kind)
    {
        return { { min, max }, kind };
    }

    constexpr std::array kBoxes = {
        // ---- 충돌 상자 (tools/sponza-collision.py --octagon cross 출력 그대로) ----
        Box({ -12.43f, -1.02f, -5.59f }, { 11.42f, -0.02f, 6.15f }, LevelBoxKind::Floor), // floor
        Box({ -12.39f, -1.02f, -5.56f }, { -11.39f, 12.00f, 6.11f }, LevelBoxKind::Wall), // wall -X
        Box({ 10.38f, -1.02f, -5.56f }, { 11.38f, 12.00f, 6.11f }, LevelBoxKind::Wall), // wall +X
        Box({ -11.39f, -1.02f, -5.56f }, { 10.38f, 12.00f, -4.56f }, LevelBoxKind::Wall), // wall -Z
        Box({ -11.39f, -1.02f, 5.11f }, { 10.38f, 12.00f, 6.11f }, LevelBoxKind::Wall), // wall +Z
        Box({ -1.24f, -0.02f, -4.66f }, { 0.21f, 2.31f, -4.54f }, LevelBoxKind::Wall), // door 0
        Box({ -1.12f, -0.02f, 5.06f }, { 0.10f, 2.31f, 5.21f }, LevelBoxKind::Wall), // door 1
        Box({ -8.35f, -0.02f, -1.87f }, { -7.85f, 1.49f, -1.22f }, LevelBoxKind::Block), // column 0a
        Box({ -7.85f, -0.02f, -1.87f }, { -7.70f, 1.49f, -1.46f }, LevelBoxKind::Block), // column 0b
        Box({ -5.17f, -0.02f, -1.85f }, { -4.76f, 1.47f, -1.44f }, LevelBoxKind::Block), // column 1
        Box({ -2.17f, -0.02f, -1.85f }, { -1.76f, 1.47f, -1.44f }, LevelBoxKind::Block), // column 2
        Box({ 0.77f, -0.02f, -1.85f }, { 1.18f, 1.47f, -1.44f }, LevelBoxKind::Block), // column 3
        Box({ 3.72f, -0.02f, -1.85f }, { 4.13f, 1.47f, -1.44f }, LevelBoxKind::Block), // column 4
        Box({ 6.65f, -0.02f, -1.87f }, { 7.30f, 1.49f, -1.37f }, LevelBoxKind::Block), // column 5a
        Box({ 6.89f, -0.02f, -1.37f }, { 7.30f, 1.49f, -1.22f }, LevelBoxKind::Block), // column 5b
        Box({ -8.35f, -0.02f, 1.78f }, { -7.85f, 1.49f, 2.43f }, LevelBoxKind::Block), // column 6a
        Box({ -7.85f, -0.02f, 2.02f }, { -7.70f, 1.49f, 2.43f }, LevelBoxKind::Block), // column 6b
        Box({ -5.17f, -0.02f, 2.02f }, { -4.76f, 1.47f, 2.43f }, LevelBoxKind::Block), // column 7
        Box({ -2.17f, -0.02f, 2.02f }, { -1.76f, 1.47f, 2.43f }, LevelBoxKind::Block), // column 8
        Box({ 0.77f, -0.02f, 2.02f }, { 1.18f, 1.47f, 2.43f }, LevelBoxKind::Block), // column 9
        Box({ 3.72f, -0.02f, 2.02f }, { 4.13f, 1.47f, 2.43f }, LevelBoxKind::Block), // column 10
        Box({ 6.89f, -0.02f, 1.78f }, { 7.30f, 1.49f, 1.93f }, LevelBoxKind::Block), // column 11a
        Box({ 6.65f, -0.02f, 1.93f }, { 7.30f, 1.49f, 2.43f }, LevelBoxKind::Block), // column 11b
        Box({ -7.57f, -0.02f, -1.71f }, { -5.27f, 2.26f, -1.51f }, LevelBoxKind::Block), // curtain 0
        Box({ -4.62f, -0.02f, -1.67f }, { -2.32f, 2.27f, -1.46f }, LevelBoxKind::Block), // curtain 1
        Box({ -1.64f, -0.02f, -1.71f }, { 0.66f, 2.26f, -1.51f }, LevelBoxKind::Block), // curtain 2
        Box({ 1.29f, -0.02f, -1.67f }, { 3.58f, 2.27f, -1.46f }, LevelBoxKind::Block), // curtain 3
        Box({ 4.26f, -0.02f, -1.71f }, { 6.56f, 2.26f, -1.51f }, LevelBoxKind::Block), // curtain 4
        Box({ -7.57f, -0.02f, 2.12f }, { -5.27f, 2.26f, 2.31f }, LevelBoxKind::Block), // curtain 5
        Box({ -4.62f, -0.02f, 2.16f }, { -2.32f, 2.27f, 2.36f }, LevelBoxKind::Block), // curtain 6
        Box({ -1.64f, -0.02f, 2.12f }, { 0.66f, 2.26f, 2.31f }, LevelBoxKind::Block), // curtain 7
        Box({ 1.29f, -0.02f, 2.16f }, { 3.58f, 2.27f, 2.36f }, LevelBoxKind::Block), // curtain 8
        Box({ 4.26f, -0.02f, 2.12f }, { 6.56f, 2.26f, 2.31f }, LevelBoxKind::Block), // curtain 9
        Box({ -7.94f, -0.02f, -1.47f }, { -7.43f, 0.55f, -0.92f }, LevelBoxKind::Block), // pot 0
        Box({ -2.22f, -0.02f, -1.50f }, { -1.67f, 0.55f, -0.99f }, LevelBoxKind::Block), // pot 1
        Box({ 0.73f, -0.02f, -1.47f }, { 1.18f, 0.54f, -1.01f }, LevelBoxKind::Block), // pot 2
        Box({ 6.45f, -0.02f, -1.47f }, { 6.90f, 0.54f, -1.01f }, LevelBoxKind::Block), // pot 3
        Box({ -7.94f, -0.02f, 1.55f }, { -7.43f, 0.58f, 2.09f }, LevelBoxKind::Block), // pot 4
        Box({ -2.22f, -0.02f, 1.51f }, { -1.67f, 0.58f, 2.02f }, LevelBoxKind::Block), // pot 5
        Box({ 0.73f, -0.02f, 1.55f }, { 1.18f, 0.57f, 2.01f }, LevelBoxKind::Block), // pot 6
        Box({ 6.45f, -0.02f, 1.55f }, { 6.90f, 0.57f, 2.01f }, LevelBoxKind::Block), // pot 7
        Box({ -5.23f, 0.79f, -1.36f }, { -4.67f, 1.74f, -0.94f }, LevelBoxKind::Block), // ornament 0
        Box({ 3.62f, 0.79f, -1.36f }, { 4.18f, 1.74f, -0.94f }, LevelBoxKind::Block), // ornament 1
        Box({ -5.23f, 0.79f, 1.55f }, { -4.67f, 1.74f, 1.97f }, LevelBoxKind::Block), // ornament 2
        Box({ 3.62f, 0.79f, 1.55f }, { 4.18f, 1.74f, 1.97f }, LevelBoxKind::Block), // ornament 3
        Box({ -10.21f, -0.02f, -3.57f }, { -9.02f, 1.06f, -2.89f }, LevelBoxKind::Block), // octagon 0a
        Box({ -9.96f, -0.02f, -3.83f }, { -9.28f, 1.06f, -2.63f }, LevelBoxKind::Block), // octagon 0b
        Box({ 8.36f, -0.02f, -3.57f }, { 9.55f, 1.06f, -2.89f }, LevelBoxKind::Block), // octagon 1a
        Box({ 8.62f, -0.02f, -3.83f }, { 9.30f, 1.06f, -2.63f }, LevelBoxKind::Block), // octagon 1b
        Box({ -10.21f, -0.02f, 3.25f }, { -9.02f, 1.06f, 3.93f }, LevelBoxKind::Block), // octagon 2a
        Box({ -9.96f, -0.02f, 3.00f }, { -9.28f, 1.06f, 4.19f }, LevelBoxKind::Block), // octagon 2b
        Box({ 8.36f, -0.02f, 3.25f }, { 9.55f, 1.06f, 3.93f }, LevelBoxKind::Block), // octagon 3a
        Box({ 8.62f, -0.02f, 3.00f }, { 9.30f, 1.06f, 4.19f }, LevelBoxKind::Block), // octagon 3b
        Box({ -11.42f, 0.64f, -0.34f }, { -11.19f, 2.12f, 0.91f }, LevelBoxKind::Block), // lion 0a
        Box({ -11.19f, 0.64f, 0.00f }, { -10.82f, 2.12f, 0.58f }, LevelBoxKind::Block), // lion 0b
        Box({ 9.79f, 0.64f, 0.00f }, { 10.17f, 2.12f, 0.57f }, LevelBoxKind::Block), // lion 1a
        Box({ 10.17f, 0.64f, -0.33f }, { 10.39f, 2.12f, 0.92f }, LevelBoxKind::Block), // lion 1b
        Box({ -11.49f, 0.33f, -0.71f }, { -11.24f, 2.40f, 1.28f }, LevelBoxKind::Block), // relief 0
        Box({ 10.22f, 0.33f, -0.71f }, { 10.48f, 2.40f, 1.28f }, LevelBoxKind::Block), // relief 1
        // ---- 카메라 전용 ----
        // 천장 고리: 회랑 두 줄과 양 끝 (중정 위만 뚫림). 그 위 2층은 모두 막는다.
        Box({ -12.43f, kCeiling, -5.59f }, { 11.42f, kSky, kCourtZMin }, LevelBoxKind::CameraBlocker),
        Box({ -12.43f, kCeiling, kCourtZMax }, { 11.42f, kSky, 6.15f }, LevelBoxKind::CameraBlocker),
        Box({ -12.43f, kCeiling, kCourtZMin }, { kCourtXMin, kSky, kCourtZMax }, LevelBoxKind::CameraBlocker),
        Box({ kCourtXMax, kCeiling, kCourtZMin }, { 11.42f, kSky, kCourtZMax }, LevelBoxKind::CameraBlocker),
        // 기둥 줄 평면: 양 끝 기둥 바깥 면 사이, 커튼 두께, 바닥에서 천장까지 (커튼과 기둥 사이 틈, 커튼 위 아치).
        Box({ -8.35f, kFloorTop, -1.71f }, { 7.30f, kCeiling, -1.46f }, LevelBoxKind::CameraBlocker),
        Box({ -8.35f, kFloorTop, 2.12f }, { 7.30f, kCeiling, 2.36f }, LevelBoxKind::CameraBlocker),
        // 양 끝 아치 위 띠 (아치 꼭대기 ~ 천장): 중정 양 끝에서 회랑으로 넘어가는 반직선이 아치 위 벽을 지나지 않게.
        Box({ -11.43f, kArchCrown, -2.12f }, { -8.35f, kCeiling, -0.99f }, LevelBoxKind::CameraBlocker),
        Box({ -11.43f, kArchCrown, 1.55f }, { -8.35f, kCeiling, 2.70f }, LevelBoxKind::CameraBlocker),
        Box({ 7.30f, kArchCrown, -2.12f }, { 10.42f, kCeiling, -0.99f }, LevelBoxKind::CameraBlocker),
        Box({ 7.30f, kArchCrown, 1.55f }, { 10.42f, kCeiling, 2.70f }, LevelBoxKind::CameraBlocker),
    };

    // 아이템 (M11-2, 결정 0085): 일곱 개. 중정, 화분 위, +X 끝, 팔각 받침 위, +Z 회랑, −X 끝, −Z 회랑을 한 바퀴 돈다.
    // 높이는 그 자리에 선 캐릭터의 중심 (바닥, 화분 윗면, 받침 윗면 + 반높이 0.63 m). 화분·받침 위 아이템은 그 위에 올라야 닿는다
    // (캐릭터 반폭 0.3 + 아이템 반변 0.18 = 0.48 m 안으로 가면 캐릭터 상자가 화분·받침 발자국과 겹친다).
    constexpr float kHalfHeight = 0.63f; // CharacterConstants::kHalfExtents.y (tests/LevelTests.cpp가 같은지 본다)
    constexpr float kItemY = kFloorTop + kHalfHeight;
    constexpr float kPotTop = 0.57f;     // 화분 6 (x 0.73..1.18, z 1.55..2.01)
    constexpr float kOctagonTop = 1.06f; // 팔각 받침 3 (+X, +Z 모서리)
    constexpr std::array kItems = {
        Vec3{ -3.0f, kItemY, 0.32f },                     // 중정
        Vec3{ 0.955f, kPotTop + kHalfHeight, 1.78f },     // 화분 6 위 (점프)
        Vec3{ 8.7f, kItemY, 0.32f },                      // +X 끝
        Vec3{ 8.955f, kOctagonTop + kHalfHeight, 3.59f }, // 팔각 받침 3 위 (점프, 1.06 m)
        Vec3{ -3.4f, kItemY, 3.8f },                      // +Z 회랑
        Vec3{ -9.9f, kItemY, 0.32f },                     // −X 끝
        Vec3{ -3.0f, kItemY, -3.2f },                     // −Z 회랑
    };
    static_assert(kItems.size() <= Game::kMaxItems);
    // 제한 시간: 규칙 경로(질주 섞음)가 도는 시간에 여유를 더해 정한다 (결정 0085).
    constexpr float kTimeLimitSeconds = 45.0f;

    // 규칙 경로 (결정 0084): 아이템 차례로 한 바퀴. 화분·받침은 옆면 앞 점(점프)에서 뛰어 누른 채 오른다.
    // 기둥(반폭 0.3만큼 키운 발자국)과 기둥 앞 장식(y 0.79, 키 1.26이면 머리가 닿음)을 피해 꺾는 점을 둔다.
    using Game::kRouteJump;
    constexpr std::array kRoute = {
        Game::RouteWaypoint{ -3.0f, 0.32f, 0 },          // 아이템 0
        Game::RouteWaypoint{ 0.955f, 0.0f, 0 },          // 화분 6 앞으로 꺾음
        Game::RouteWaypoint{ 0.955f, 0.85f, kRouteJump }, // 화분 옆면(z 1.55) 0.4 m 앞에서 점프
        Game::RouteWaypoint{ 0.955f, 1.78f, 0 },         // 아이템 1 (화분 위)
        Game::RouteWaypoint{ 2.0f, 0.9f, 0 },            // 화분에서 내려 기둥 앞 장식(x 3.62.., z 1.55..)을 피함
        Game::RouteWaypoint{ 8.7f, 0.32f, 0 },           // 아이템 2
        Game::RouteWaypoint{ 8.955f, 2.2f, kRouteJump }, // 받침 옆면(z 3.00) 0.5 m 앞에서 점프
        Game::RouteWaypoint{ 8.955f, 3.59f, 0 },         // 아이템 3 (받침 위)
        Game::RouteWaypoint{ 8.6f, 4.65f, 0 },           // 받침 북쪽으로 내려 벽(z 5.11) 앞
        Game::RouteWaypoint{ -3.4f, 3.8f, 0 },           // 아이템 4
        Game::RouteWaypoint{ -8.8f, 2.85f, 0 },          // 기둥 6(z 2.43)과 받침 2(x −8.98..) 사이
        Game::RouteWaypoint{ -9.9f, 0.32f, 0 },          // 아이템 5
        Game::RouteWaypoint{ -8.85f, -2.35f, 0 },        // 기둥 0(z −1.87)과 받침 0 사이
        Game::RouteWaypoint{ -3.0f, -3.2f, 0 },          // 아이템 6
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
        level.id = Game::LevelId::Sponza;
        level.boxes = kBoxes;
        level.solids = built.solids;
        level.cameraSolids = built.cameraSolids;
        level.floorTop = kFloorTop;
        level.centerZ = 0.32f;                       // 중정 가운데 줄 (기둥 줄 안쪽 면 z −1.46 / 2.11)
        level.spawn = { -6.0f, kFloorTop, 0.32f };   // 중정 서쪽, +X(중정 긴 축)를 본다
        level.spawnYaw = 0.5f * 3.14159265358979f;
        level.killY = -1.5f;                         // 떨어질 곳이 없다. 안전망
        level.items = kItems;
        level.timeLimitSeconds = kTimeLimitSeconds;
        level.drawBoxes = false;
        level.route = kRoute;
        level.routeFallsFirst = false;               // 떨어질 곳이 없다 (결정 0080)
        return built;
    }
}

const Game::LevelData& Game::Levels::Sponza()
{
    static const Built built = Build();
    return built.level;
}
