#pragma once

#include "Math/Vector.h"

#include <cstdint>
#include <limits>
#include <span>

// 그레이박스 충돌 (M9-3, 결정 0055). 축 정렬 상자(AABB)끼리만 본다. 월드도 캐릭터도 AABB다.
//
// 기본 방식(MoveMethod::Sweep): 움직이는 상자를 Minkowski 합으로 점으로 줄이고, 월드 상자를 반크기만큼 키운 뒤 slab 검사로
// 처음 닿는 시각을 찾는다. 닿은 면에서 kSkin만큼 앞에 멈추고, 남은 이동에서 그 면의 법선 성분을 빼고 다시 쓴다 (move-and-slide).
// 움직이기 전에 이미 겹친 상자는 최소 침투 축으로 밀어낸다 (Depenetrate).
// 비교 방식 둘(AxisSeparated, DiscreteMtv)은 테스트와 측정이 터널링·모서리 끼임을 재현하려고 남긴다.
//
// 결정론: 입력(위치, 이동량, 상자 목록)만 읽고, 상자를 목록 순서대로 본다. 같은 시각에 둘이 닿으면 앞 상자가 이긴다.
namespace Game
{
    struct Aabb
    {
        Math::Vec3 min;
        Math::Vec3 max;
    };

    constexpr Aabb MakeAabb(const Math::Vec3& min, const Math::Vec3& max) { return { min, max }; }

    struct CollisionConstants
    {
        // 쓸고 멈출 때 면 앞에 남기는 틈 (m). 바닥에 서면 발과 바닥 사이가 이만큼이다. 좌표 10 m에서 float 간격(약 1 µm)보다 충분히 크다.
        static constexpr float kSkin = 0.001f;
        // 이보다 얕게 겹친 것은 닿음으로 본다 (밀어내지 않는다, m).
        static constexpr float kTouchEpsilon = 1.0e-5f;
        // 한 이동에서 쓸기 반복 상한. 축 정렬 면은 한 번 닿을 때마다 이동의 한 축을 없애므로 3번 닿고 1번 더 움직이면 끝난다.
        static constexpr uint32_t kMaxSlideIterations = 4;
        static constexpr uint32_t kMaxDepenetrationPasses = 4;
    };

    enum class MoveMethod : uint8_t
    {
        // 쓸기 + 미끄러짐 + 시작 겹침 밀어내기 (기본, 결정 0055).
        Sweep,
        // 축마다 따로 옮기고 겹치면 그 축의 이동 반대쪽으로 되돌림 (비교용). 한 스텝 이동이 (상자 두께 + 캐릭터 폭)보다 크면 뚫는다.
        AxisSeparated,
        // 다 옮긴 뒤 겹친 상자에서 최소 침투 축으로 밀어냄 (비교용). 이음매에서 걸리고, 반을 넘게 들어가면 반대쪽으로 빠진다.
        DiscreteMtv,
    };

    const char* MoveMethodName(MoveMethod method);

    struct SweepHit
    {
        bool hit = false;
        // 이동량 대비 닿는 시각 (0~1).
        float time = 1.0f;
        // 닿은 면의 법선 (축 하나만 ±1).
        Math::Vec3 normal;
        uint32_t axis = 0;
        uint32_t box = std::numeric_limits<uint32_t>::max();
    };

    // center, half 상자를 delta만큼 쓸 때 boxes 중 처음 닿는 것. 시작부터 kTouchEpsilon보다 깊게 겹친 상자는 무시한다 (밀어내기가 먼저 돈다).
    // 같은 시각에 두 축으로 닿으면(모서리) y, x, z 순서로 법선을 고른다: 모서리에 떨어지면 올라선다.
    SweepHit SweepAabb(const Math::Vec3& center, const Math::Vec3& half, const Math::Vec3& delta, std::span<const Aabb> boxes);

    // start에서 start + delta로 가는 반직선이 처음 닿는 시각 (0~1, 닿지 않으면 1). 시작점이 안에 든 상자는 무시한다 (카메라 팔).
    float RayCast(const Math::Vec3& start, const Math::Vec3& delta, std::span<const Aabb> boxes);

    // 두 상자가 kTouchEpsilon보다 깊게 겹치나.
    bool Overlaps(const Math::Vec3& center, const Math::Vec3& half, const Aabb& box);

    // 겹친 상자마다 최소 침투 축으로 (침투 + kSkin)만큼 밀어낸다. 밀어낸 횟수를 낸다.
    uint32_t Depenetrate(Math::Vec3& position, const Math::Vec3& half, std::span<const Aabb> boxes, Math::Vec3* velocity = nullptr);

    struct MoveResult
    {
        uint32_t hits = 0;
        uint32_t iterations = 0;
        uint32_t depenetrations = 0;
        // 위를 향한 면(바닥)에 닿았다 / 아래를 향한 면(천장)에 닿았다.
        bool hitGround = false;
        bool hitCeiling = false;
    };

    // position을 delta만큼 옮긴다. velocity에서는 막힌 면 쪽으로 향한 성분을 뺀다.
    MoveResult MoveBody(MoveMethod method, Math::Vec3& position, Math::Vec3& velocity, const Math::Vec3& half, const Math::Vec3& delta,
        std::span<const Aabb> boxes);
}
