#pragma once

#include "Game/Collision.h"

#include <cstdint>
#include <span>
#include <string_view>

// 게임 레벨 (M9-3 결정 0055, M9-4 결정 0059, M11-1 결정 0081·0082). 레벨은 코드 표다: 상자, 아이템 위치, 제한 시간, 스폰.
// 파일로 빼지 않는다. 시뮬레이션은 에셋(glTF)을 읽지 않는다 (결정 0077): Sponza 레벨의 충돌 상자도 tools/sponza-collision.py가
// glTF에서 뽑은 값을 코드 표로 옮긴 것이다.
//
// - Greybox (GreyboxLevel.cpp): Sponza 중정 바닥 위 0.75 m에 박스로 지은 경기장 (M9). 바닥 구멍에 떨어지면 실패다. Sponza와는
//   충돌하지 않는다. 테스트·비교 레벨이다 (결정 0080). 상자를 그린다.
// - Sponza (SponzaLevel.cpp): Sponza 1층 전체 (21.85 × 9.74 m). 보이는 물체(바깥 벽, 기둥, 커튼, 화분, 팔각 받침, 기둥 앞 장식,
//   사자 머리, 부조)를 AABB로 근사한다. 떨어질 곳이 없다 (killY는 안전망). 상자를 그리지 않는다 (F2, --show-collision으로 켠다).
//
// 레벨 번호는 월드 상태에 들어가 StepWorld와 재시작이 읽는다. 입력 기록 머리에도 들어간다 (결정 0081).
// 좌표는 엔진 좌표(왼손, 로더가 glTF z를 뒤집음, Asset/CoordinateConversion.h) 미터다.
namespace Game
{
    // 번호는 입력 기록 머리에 남는 값이다. 바꾸지 않는다 (0 = 그레이박스: 레벨 식별자가 없던 M9~M10 기록).
    enum class LevelId : uint32_t
    {
        Greybox = 0,
        Sponza = 1,
    };

    constexpr uint32_t kLevelCount = 2;

    const char* LevelName(LevelId level);
    // "greybox" | "sponza". 모르는 이름이면 false.
    bool ParseLevel(std::wstring_view name, LevelId& out);
    // 입력 기록 머리의 값이 아는 레벨 번호인가.
    constexpr bool IsKnownLevel(uint32_t value) { return value < kLevelCount; }

    enum class LevelBoxKind : uint8_t
    {
        Floor,
        Wall,
        Block,
        // 그리지 않고 캐릭터와도 충돌하지 않는다. 카메라 팔만 막는다.
        CameraBlocker,
    };

    struct LevelBox
    {
        Aabb bounds;
        LevelBoxKind kind;
    };

    // 규칙 경로의 웨이포인트 (M11-2, 결정 0063 갱신·0084). 자동 입력과 테스트의 월드 안 경로가 RouteFollower(Route.h)로 차례로 따라간다.
    enum RouteFlags : uint8_t
    {
        // 이 점을 지날 때 점프한다 (구멍·울타리를 넘거나, 앞의 화분·팔각 받침에 오른다).
        kRouteJump = 1u << 0,
    };

    struct RouteWaypoint
    {
        float x = 0.0f;
        float z = 0.0f;
        uint8_t flags = 0;
    };

    struct LevelData
    {
        LevelId id = LevelId::Greybox;
        // 모든 상자 (그리기: CameraBlocker 빼고).
        std::span<const LevelBox> boxes;
        // 캐릭터 충돌 상자 (Floor, Wall, Block). 목록 순서가 충돌 판정 순서다 (결정론).
        std::span<const Aabb> solids;
        // 카메라 팔이 막히는 상자 (solids + CameraBlocker).
        std::span<const Aabb> cameraSolids;
        float floorTop = 0.0f;
        // 놀이 구역 가운데 줄 (z).
        float centerZ = 0.0f;
        Math::Vec3 spawn;
        float spawnYaw = 0.0f;
        // 캐릭터 중심이 이 아래로 내려가면 구역 밖으로 떨어진 것이다.
        float killY = 0.0f;
        // 모을 아이템의 중심 (엔진 좌표, 개수는 1 ~ 32: 수집 상태가 비트마스크). 크기는 kItemHalf 정육면체.
        std::span<const Math::Vec3> items;
        // 한 판의 제한 시간 (초). 시뮬레이션은 이것을 스텝 수로 바꿔 센다.
        float timeLimitSeconds = 0.0f;
        // 충돌 상자를 처음부터 그리나 (그레이박스: 상자가 곧 레벨의 모습. Sponza: 배경 메시가 레벨의 모습이라 숨김).
        bool drawBoxes = true;
        // 규칙 경로 (스폰에서 아이템을 다 모으는 웨이포인트 차례). 자동 입력 demo와 테스트가 쓴다.
        std::span<const RouteWaypoint> route;
        // 규칙 경로가 클리어 전에 W만 눌러 떨어져 보나 (그레이박스: 구멍이 스폰 앞에 있다). Sponza는 떨어질 곳이 없다 (결정 0080).
        bool routeFallsFirst = false;
    };

    // 아이템 정육면체의 반변 (m). 캐릭터 AABB와 겹치면 모은다.
    constexpr float kItemHalf = 0.18f;
    constexpr uint32_t kMaxItems = 32;

    const LevelData& GetLevel(LevelId level);
    // 아이템 i의 겹침 판정 상자.
    Aabb ItemBounds(const LevelData& level, uint32_t index);

    // 레벨별 표 (GreyboxLevel.cpp, SponzaLevel.cpp). GetLevel로 부른다.
    namespace Levels
    {
        const LevelData& Greybox();
        const LevelData& Sponza();
    }
}
