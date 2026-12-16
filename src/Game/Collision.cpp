#include "Game/Collision.h"

#include <algorithm>
#include <cmath>

namespace
{
    using Game::Aabb;
    using Game::CollisionConstants;
    using Math::Vec3;

    float& At(Vec3& v, uint32_t axis)
    {
        return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
    }

    float At(const Vec3& v, uint32_t axis)
    {
        return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
    }

    Vec3 AxisNormal(uint32_t axis, float sign)
    {
        Vec3 n = Vec3::Zero();
        At(n, axis) = sign;
        return n;
    }

    // 모서리에서 같은 시각이면 앞 축이 이긴다: y(올라섬) → x → z.
    constexpr uint32_t kAxisOrder[3] = { 1, 0, 2 };

    // 점 p가 [lo, hi] 상자를 p + d·t (t ∈ [0, 1])로 지날 때 들어가는 시각. 들어가지 않으면 false.
    // startInsideDepth: t = 0에 이미 안이면, 들어온 축 방향 깊이 (≥ 0). 아니면 -1.
    bool SlabEnter(const Vec3& p, const Vec3& d, const Vec3& lo, const Vec3& hi, float& tEnter, uint32_t& axisEnter, float& startInsideDepth)
    {
        tEnter = -std::numeric_limits<float>::infinity();
        float tExit = std::numeric_limits<float>::infinity();
        axisEnter = 1;
        bool anyMoving = false;
        for (const uint32_t axis : kAxisOrder)
        {
            const float pa = At(p, axis);
            const float da = At(d, axis);
            const float la = At(lo, axis);
            const float ha = At(hi, axis);
            if (da == 0.0f)
            {
                // 이 축으로 움직이지 않는다: 지금 안에 있어야 닿을 수 있다. 면 위(경계)는 밖이다 (면을 따라 미끄러진다).
                if (pa <= la || pa >= ha)
                {
                    return false;
                }
                continue;
            }
            anyMoving = true;
            float t0 = (la - pa) / da;
            float t1 = (ha - pa) / da;
            if (t0 > t1)
            {
                std::swap(t0, t1);
            }
            if (t0 > tEnter)
            {
                tEnter = t0;
                axisEnter = axis;
            }
            tExit = std::min(tExit, t1);
        }
        if (!anyMoving || tEnter >= tExit || tExit <= 0.0f || tEnter > 1.0f)
        {
            return false;
        }
        startInsideDepth = tEnter < 0.0f ? -tEnter * std::fabs(At(d, axisEnter)) : -1.0f;
        return true;
    }
}

const char* Game::MoveMethodName(MoveMethod method)
{
    switch (method)
    {
    case MoveMethod::Sweep: return "sweep";
    case MoveMethod::AxisSeparated: return "axis";
    default: return "mtv";
    }
}

Game::SweepHit Game::SweepAabb(const Vec3& center, const Vec3& half, const Vec3& delta, std::span<const Aabb> boxes)
{
    SweepHit best;
    for (uint32_t i = 0; i < boxes.size(); ++i)
    {
        const Vec3 lo = boxes[i].min - half;
        const Vec3 hi = boxes[i].max + half;
        float tEnter = 0.0f;
        uint32_t axis = 1;
        float insideDepth = -1.0f;
        if (!SlabEnter(center, delta, lo, hi, tEnter, axis, insideDepth))
        {
            continue;
        }
        if (insideDepth >= 0.0f)
        {
            // 시작부터 겹쳤다. 얕으면 닿음(시각 0), 깊으면 무시 (밀어내기 몫).
            if (insideDepth > CollisionConstants::kTouchEpsilon)
            {
                continue;
            }
            tEnter = 0.0f;
        }
        if (!best.hit || tEnter < best.time)
        {
            best.hit = true;
            best.time = tEnter;
            best.axis = axis;
            best.normal = AxisNormal(axis, At(delta, axis) > 0.0f ? -1.0f : 1.0f);
            best.box = i;
        }
    }
    return best;
}

float Game::RayCast(const Vec3& start, const Vec3& delta, std::span<const Aabb> boxes)
{
    float best = 1.0f;
    for (const Aabb& box : boxes)
    {
        float tEnter = 0.0f;
        uint32_t axis = 1;
        float insideDepth = -1.0f;
        if (SlabEnter(start, delta, box.min, box.max, tEnter, axis, insideDepth) && insideDepth < 0.0f)
        {
            best = std::min(best, tEnter);
        }
    }
    return best;
}

bool Game::Overlaps(const Vec3& center, const Vec3& half, const Aabb& box)
{
    for (uint32_t axis = 0; axis < 3; ++axis)
    {
        const float c = At(center, axis);
        const float h = At(half, axis);
        const float penetration = std::min(At(box.max, axis) - (c - h), (c + h) - At(box.min, axis));
        if (penetration <= CollisionConstants::kTouchEpsilon)
        {
            return false;
        }
    }
    return true;
}

uint32_t Game::Depenetrate(Vec3& position, const Vec3& half, std::span<const Aabb> boxes, Vec3* velocity)
{
    uint32_t pushes = 0;
    for (uint32_t pass = 0; pass < CollisionConstants::kMaxDepenetrationPasses; ++pass)
    {
        bool moved = false;
        for (const Aabb& box : boxes)
        {
            if (!Overlaps(position, half, box))
            {
                continue;
            }
            // 최소 침투 축과 방향. 같으면 y(위로 밀기)가 이긴다.
            float bestDepth = std::numeric_limits<float>::infinity();
            uint32_t bestAxis = 1;
            float bestSign = 1.0f;
            for (const uint32_t axis : kAxisOrder)
            {
                const float c = At(position, axis);
                const float h = At(half, axis);
                const float up = At(box.max, axis) - (c - h);   // +쪽으로 밀 거리
                const float down = (c + h) - At(box.min, axis); // -쪽으로 밀 거리
                if (up < bestDepth)
                {
                    bestDepth = up;
                    bestAxis = axis;
                    bestSign = 1.0f;
                }
                if (down < bestDepth)
                {
                    bestDepth = down;
                    bestAxis = axis;
                    bestSign = -1.0f;
                }
            }
            At(position, bestAxis) += bestSign * (bestDepth + CollisionConstants::kSkin);
            if (velocity != nullptr && At(*velocity, bestAxis) * bestSign < 0.0f)
            {
                At(*velocity, bestAxis) = 0.0f;
            }
            ++pushes;
            moved = true;
        }
        if (!moved)
        {
            break;
        }
    }
    return pushes;
}

Game::MoveResult Game::MoveBody(MoveMethod method, Vec3& position, Vec3& velocity, const Vec3& half, const Vec3& delta,
    std::span<const Aabb> boxes)
{
    MoveResult result;
    if (method == MoveMethod::Sweep)
    {
        result.depenetrations = Depenetrate(position, half, boxes, &velocity);
        Vec3 remaining = delta;
        for (uint32_t iteration = 0; iteration < CollisionConstants::kMaxSlideIterations; ++iteration)
        {
            if (remaining.x == 0.0f && remaining.y == 0.0f && remaining.z == 0.0f)
            {
                break;
            }
            ++result.iterations;
            const SweepHit hit = SweepAabb(position, half, remaining, boxes);
            if (!hit.hit)
            {
                position += remaining;
                break;
            }
            // 면에서 kSkin 앞(법선 방향 거리)에 멈춘다.
            const float approach = std::fabs(At(remaining, hit.axis));
            const float t = std::max(0.0f, hit.time - CollisionConstants::kSkin / approach);
            position += remaining * t;
            remaining = remaining * (1.0f - t);
            // 미끄러짐: 남은 이동과 속도에서 면 쪽 성분을 뺀다 (축 정렬 면이라 그 축을 0으로).
            At(remaining, hit.axis) = 0.0f;
            if (At(velocity, hit.axis) * At(hit.normal, hit.axis) < 0.0f)
            {
                At(velocity, hit.axis) = 0.0f;
            }
            ++result.hits;
            result.hitGround = result.hitGround || hit.normal.y > 0.0f;
            result.hitCeiling = result.hitCeiling || hit.normal.y < 0.0f;
        }
        return result;
    }

    if (method == MoveMethod::AxisSeparated)
    {
        constexpr uint32_t kOrder[3] = { 0, 2, 1 };
        for (const uint32_t axis : kOrder)
        {
            const float d = At(delta, axis);
            if (d == 0.0f)
            {
                continue;
            }
            ++result.iterations;
            At(position, axis) += d;
            for (const Aabb& box : boxes)
            {
                if (!Overlaps(position, half, box))
                {
                    continue;
                }
                // 이 축의 이동 반대쪽 면으로 되돌린다.
                At(position, axis) = d > 0.0f ? At(box.min, axis) - At(half, axis) - CollisionConstants::kSkin
                                              : At(box.max, axis) + At(half, axis) + CollisionConstants::kSkin;
                if (At(velocity, axis) * d > 0.0f)
                {
                    At(velocity, axis) = 0.0f;
                }
                ++result.hits;
                result.hitGround = result.hitGround || (axis == 1 && d < 0.0f);
                result.hitCeiling = result.hitCeiling || (axis == 1 && d > 0.0f);
            }
        }
        return result;
    }

    // DiscreteMtv: 다 옮기고 겹친 것을 최소 침투 축으로 밀어낸다.
    position += delta;
    result.iterations = 1;
    const float vyBefore = velocity.y;
    const float yBefore = position.y;
    result.hits = Depenetrate(position, half, boxes, &velocity);
    result.depenetrations = result.hits;
    result.hitGround = position.y > yBefore;
    result.hitCeiling = position.y < yBefore && vyBefore > 0.0f;
    return result;
}
