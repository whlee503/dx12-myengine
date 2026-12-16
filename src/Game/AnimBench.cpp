#include "Game/AnimBench.h"

#include "Anim/AnimBlend.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Game/Character.h"
#include "Game/CharacterAnim.h"
#include "Game/CharacterAnimator.h"
#include "Game/GameScene.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <string>
#include <vector>

namespace
{
    using namespace Game;

    constexpr float kDt = 1.0f / 120.0f;
    // 접지 판정: 모델 공간 2 cm (보폭 측정과 같음) × 메시 배율.
    constexpr float kContactHeight = 0.02f * AnimConstants::kMeshScale;

    double Percentile(std::vector<double> v, double p)
    {
        if (v.empty())
        {
            return 0.0;
        }
        std::sort(v.begin(), v.end());
        const size_t rank = static_cast<size_t>(std::ceil(p * static_cast<double>(v.size())));
        return v[std::clamp<size_t>(rank, 1, v.size()) - 1];
    }

    enum class PhaseMethod
    {
        Distance,  // 채택: 위상 = 간 거리 / 보폭 (재생 속도 = 속도 / 클립 속도)
        ClipTime,  // 비교: 클립을 1배로 (재생 속도 1)
        HalfBlend, // 비교: 걷기를 idle·run 반반으로 섞고 위상 = 간 거리 / 반반 포즈의 보폭
    };

    const char* PhaseMethodName(PhaseMethod m)
    {
        switch (m)
        {
        case PhaseMethod::ClipTime: return "clip 1x";
        case PhaseMethod::HalfBlend: return "idle-run 0.5 blend";
        default: return "distance (chosen)";
        }
    }

    struct SlipResult
    {
        double meanSlip = 0.0;   // 접지한 발의 world 수평 속도 평균 (m/s)
        double meanAlong = 0.0;  // 그 속도의 진행 방향(+X) 성분 평균 (m/s): 0이면 보폭 상수가 맞다 (앞뒤로 미끄러짐이 상쇄)
        double p95Slip = 0.0;
        double contact = 0.0;    // 접지로 본 (발, 스텝) 비율
        double lowestFoot = 0.0; // 발 관절 최저 높이의 평균 (주기마다 최저, 바닥 기준 m)
        double rate = 0.0;       // run 재생 속도
    };

    // 몸이 속도 speed로 +X를 곧게 간다 (yaw = π/2). 1초 뒤부터 5초 동안 잰다.
    SlipResult MeasureSlip(CharacterAnimator& animator, float speed, PhaseMethod method, float halfBlendStride, std::ofstream& trace)
    {
        const uint32_t joints = animator.JointCount();
        const int32_t balls[2] = { Anim::FindJoint(animator.Skeleton(), "ball.l"), Anim::FindJoint(animator.Skeleton(), "ball.r") };
        std::vector<Math::Mat4> palette(joints);
        AnimState anim;
        // 처음부터 그 속도로 (가속 구간의 idle 섞임이 발 최저 높이를 낮추지 않게).
        anim.speed = speed;
        Math::Vec3 position{ 0.0f, CharacterConstants::kHalfExtents.y, 0.0f };
        const float yaw = 0.5f * 3.14159265f;
        Math::Vec3 lastFoot[2];
        bool lastContact[2] = {};
        std::vector<double> slips;
        double alongSum = 0.0;
        uint64_t contacts = 0;
        uint64_t samples = 0;
        // 워밍업 2 s: 4 m/s의 한 주기(1.04 s)보다 길게 (발마다 최저 높이를 잰다).
        const uint32_t warmup = 240;
        float footMin[2] = { 1e9f, 1e9f };
        const uint32_t steps = warmup + 600;
        const float cycleSteps = AnimConstants::kRunStride / std::max(speed, 0.01f) / kDt;
        double lowestSum = 0.0;
        uint32_t lowestCount = 0;
        float cycleLowest = 1e9f;
        float clipTime = 0.0f;
        float halfPhase = 0.0f;
        for (uint32_t i = 0; i < steps; ++i)
        {
            const Math::Vec3 before = position;
            position.x += speed * kDt;
            StepAnim(anim, before, position, true, false, kDt);
            AnimPose pose = BlendAnim(anim, anim, i, i, true, 1.0, kDt, false, true);
            clipTime += kDt;
            halfPhase += speed * kDt / halfBlendStride;
            halfPhase -= std::floor(halfPhase);
            if (method == PhaseMethod::ClipTime)
            {
                pose.phase = std::fmod(clipTime / animator.RunClipSeconds(), 1.0f);
            }
            else if (method == PhaseMethod::HalfBlend)
            {
                pose.speed = 0.5f * AnimConstants::kFullRunSpeed;
                pose.phase = halfPhase;
            }
            animator.Evaluate(pose, palette);
            const Math::Mat4 world = GameProxies::CharacterWorld({ position, yaw, 0 }, animator.PelvisOffset());
            const float floorY = position.y - CharacterConstants::kHalfExtents.y;
            for (int f = 0; f < 2; ++f)
            {
                const Math::Mat4& m = animator.JointWorld(static_cast<uint32_t>(balls[f]));
                const Math::Vec3 local{ m.m[3][0], m.m[3][1], m.m[3][2] };
                const Math::Vec3 foot = world.TransformPoint(local);
                const float height = foot.y - floorY;
                // 접지: 그 발의 최저 높이(워밍업 동안 잰 값) + 2 cm 아래. MeasureStride의 판정과 같다 (두 발의 최저점이 4 cm 다르다).
                if (i < warmup)
                {
                    footMin[f] = std::min(footMin[f], height);
                }
                const bool contact = height < footMin[f] + kContactHeight;
                if (i >= warmup)
                {
                    ++samples;
                    contacts += contact ? 1 : 0;
                    if (contact && lastContact[f])
                    {
                        const float dx = foot.x - lastFoot[f].x;
                        const float dz = foot.z - lastFoot[f].z;
                        slips.push_back(std::sqrt(dx * dx + dz * dz) / kDt);
                        alongSum += dx / kDt;
                    }
                    cycleLowest = std::min(cycleLowest, height);
                    if (trace && f == 0)
                    {
                        trace << std::format("{},{},{},{},{:.4f},{:.4f},{:.4f}\n", PhaseMethodName(method), speed, i, f, foot.x - position.x, height,
                            static_cast<double>(pose.phase));
                    }
                }
                lastFoot[f] = foot;
                lastContact[f] = contact;
            }
            if (i >= warmup && std::fmod(static_cast<float>(i - warmup), std::max(1.0f, cycleSteps)) < 1.0f && i > warmup)
            {
                lowestSum += cycleLowest;
                ++lowestCount;
                cycleLowest = 1e9f;
            }
        }
        SlipResult r;
        double sum = 0.0;
        for (const double s : slips)
        {
            sum += s;
        }
        r.meanSlip = slips.empty() ? 0.0 : sum / static_cast<double>(slips.size());
        r.meanAlong = slips.empty() ? 0.0 : alongSum / static_cast<double>(slips.size());
        r.p95Slip = Percentile(slips, 0.95);
        r.contact = samples != 0 ? static_cast<double>(contacts) / static_cast<double>(samples) : 0.0;
        r.lowestFoot = lowestCount != 0 ? lowestSum / lowestCount : static_cast<double>(cycleLowest);
        r.rate = method == PhaseMethod::ClipTime ? 1.0
            : method == PhaseMethod::HalfBlend   ? static_cast<double>(speed * animator.RunClipSeconds() / halfBlendStride)
                                                 : static_cast<double>(speed * animator.RunClipSeconds() / AnimConstants::kRunStride);
        return r;
    }

    // 몸 관절의 수평 범위 (M11-2, 충돌 AABB 폭을 정하는 근거). 캐릭터 world(메시 배율, 골반을 AABB 중심선에)에서 관절 자리를
    // AABB 중심 기준으로 잰다. AABB는 몸과 같이 돌지 않으므로 몸 yaw 0~90°(1° 간격)에서 x축으로 투영한 최대 거리도 잰다
    // (yaw 0이면 옆 방향 = x, 45°면 대각선). 관절만 보므로 메시 표면은 몇 cm 더 밖이다.
    enum ExtentGroup
    {
        kUpper, // 골반, 척추, 목, 머리, 쇄골, 위팔
        kLegs,  // 넓적다리, 종아리, 발, 발끝
        kArms,  // 아래팔, 손, 손가락
        kGroupCount,
    };

    struct ExtentResult
    {
        // 그룹마다: yaw 0의 옆 방향(x) 최대, 앞뒤(z) 최대, 몸 yaw 0~90°의 x 투영 최대 (AABB 반폭이 덮어야 하는 범위).
        float side[kGroupCount] = {};
        float front[kGroupCount] = {};
        float anyYaw[kGroupCount] = {};
        float headTop = 0.0f; // 머리 관절의 바닥 위 높이 최대
    };

    ExtentGroup JointGroup(const std::string& name)
    {
        for (const char* part : { "lowerarm", "hand", "thumb", "index", "middle", "ring" })
        {
            if (name.find(part) != std::string::npos)
            {
                return kArms;
            }
        }
        for (const char* part : { "thigh", "calf", "foot", "ball" })
        {
            if (name.find(part) != std::string::npos)
            {
                return kLegs;
            }
        }
        return kUpper;
    }

    ExtentResult MeasureExtent(CharacterAnimator& animator, AnimPose pose, float speed, float seconds)
    {
        const uint32_t joints = animator.JointCount();
        const int32_t head = Anim::FindJoint(animator.Skeleton(), "head");
        std::vector<Math::Mat4> palette(joints);
        const Math::Vec3 center{ 0.0f, CharacterConstants::kHalfExtents.y, 0.0f };
        const Math::Mat4 world = GameProxies::CharacterWorld({ center, 0.0f, 0 }, animator.PelvisOffset());
        ExtentResult r;
        const uint32_t samples = static_cast<uint32_t>(seconds / kDt);
        for (uint32_t i = 0; i < samples; ++i)
        {
            const float t = static_cast<float>(i) * kDt;
            pose.idleSeconds = t;
            if (speed > 0.0f)
            {
                pose.phase = std::fmod(speed * t / AnimConstants::kRunStride, 1.0f);
            }
            if (pose.air > 0.0f)
            {
                pose.airSeconds = t;
            }
            if (pose.land > 0.0f)
            {
                pose.landSeconds = t;
            }
            animator.Evaluate(pose, palette);
            for (uint32_t j = 0; j < joints; ++j)
            {
                const Math::Mat4& m = animator.JointWorld(j);
                const Math::Vec3 p = world.TransformPoint({ m.m[3][0], m.m[3][1], m.m[3][2] }) - center;
                const ExtentGroup group = JointGroup(animator.Skeleton().names[j]);
                float projected = 0.0f;
                for (int degree = 0; degree <= 90; ++degree)
                {
                    const float a = static_cast<float>(degree) * 3.14159265f / 180.0f;
                    projected = std::max(projected, std::abs(p.x * std::cos(a) + p.z * std::sin(a)));
                }
                r.anyYaw[group] = std::max(r.anyYaw[group], projected);
                r.side[group] = std::max(r.side[group], std::abs(p.x));
                r.front[group] = std::max(r.front[group], std::abs(p.z));
                if (static_cast<int32_t>(j) == head)
                {
                    r.headTop = std::max(r.headTop, p.y + CharacterConstants::kHalfExtents.y);
                }
            }
        }
        return r;
    }
}

bool Game::RunAnimBench(const std::filesystem::path& dir)
{
    std::filesystem::create_directories(dir);
    // P 코어 하나에 고정한다 (0069: 고정하지 않으면 E 코어에 놓여 1.5배).
    SetThreadAffinityMask(GetCurrentThread(), 1);
    CharacterAnimator animator;
    if (!animator.LoadAsset())
    {
        return false;
    }
    const int32_t ballL = Anim::FindJoint(animator.Skeleton(), "ball.l");
    const int32_t ballR = Anim::FindJoint(animator.Skeleton(), "ball.r");
    if (ballL < 0 || ballR < 0)
    {
        Log::Error("Anim bench: ball.l / ball.r joints missing");
        return false;
    }
    // 반반 섞은 포즈의 보폭 (idle 첫 키와 섞어 잰다, --anim-stats와 같은 방법).
    const float halfStride = animator.MeasureRunStride(0.5f, static_cast<uint32_t>(ballL), static_cast<uint32_t>(ballR)) * AnimConstants::kMeshScale;

    std::ofstream csv(dir / "anim-foot-slip.csv");
    csv << "method,speed,rate,mean_slip_mps,mean_along_mps,p95_slip_mps,contact_fraction,lowest_foot_m\n";
    std::ofstream trace(dir / "anim-foot-trace.csv");
    trace << "method,speed,step,foot,foot_x_rel,foot_height,phase\n";
    for (const float speed : { 4.0f, 8.0f })
    {
        for (const PhaseMethod method : { PhaseMethod::Distance, PhaseMethod::ClipTime, PhaseMethod::HalfBlend })
        {
            if (method == PhaseMethod::HalfBlend && speed > 4.0f)
            {
                continue;
            }
            const SlipResult r = MeasureSlip(animator, speed, method, halfStride, trace);
            csv << std::format("{},{},{:.3f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f}\n", PhaseMethodName(method), speed, r.rate, r.meanSlip, r.meanAlong,
                r.p95Slip, r.contact, r.lowestFoot);
            Log::Info("Anim bench foot slip {} m/s {}: rate {:.2f}x, contact foot speed mean {:.3f} m/s (along travel {:+.3f}) p95 {:.3f} m/s, "
                "contact {:.1f} %, lowest foot {:.3f} m", speed, PhaseMethodName(method), r.rate, r.meanSlip, r.meanAlong, r.p95Slip, 100.0 * r.contact,
                r.lowestFoot);
        }
    }
    Log::Info("Anim bench: half blend stride {:.3f} m ({:.2f} m/s at 1x), full run stride {:.3f} m", halfStride, halfStride / animator.RunClipSeconds(),
        AnimConstants::kRunStride);

    // 몸 관절 수평 범위 (충돌 AABB 폭, M11-2).
    {
        std::ofstream extent(dir / "anim-body-extent.csv");
        extent << "pose,mesh_scale,group,side_m,front_m,any_yaw_m,head_joint_height_m\n";
        AnimPose idlePose;
        AnimPose walkPose;
        walkPose.speed = 4.0f;
        AnimPose sprintPose;
        sprintPose.speed = 8.0f;
        AnimPose airPose = walkPose;
        airPose.grounded = false;
        airPose.air = 1.0f;
        airPose.jumped = true;
        AnimPose landPose;
        landPose.land = 1.0f;
        struct ExtentCase
        {
            const char* name;
            AnimPose pose;
            float speed;
            float seconds;
        };
        const ExtentCase extentCases[] = { { "idle", idlePose, 0.0f, 4.0f }, { "walk 4 m/s", walkPose, 4.0f, 2.0f },
            { "sprint 8 m/s", sprintPose, 8.0f, 2.0f }, { "takeoff+air", airPose, 0.0f, 0.6f }, { "land", landPose, 0.0f, 1.2f } };
        for (const ExtentCase& c : extentCases)
        {
            const ExtentResult r = MeasureExtent(animator, c.pose, c.speed, c.seconds);
            const char* groupNames[kGroupCount] = { "upper body", "legs", "arms" };
            for (int g = 0; g < kGroupCount; ++g)
            {
                extent << std::format("{},{:.2f},{},{:.4f},{:.4f},{:.4f},{:.4f}\n", c.name, AnimConstants::kMeshScale, groupNames[g], r.side[g],
                    r.front[g], r.anyYaw[g], r.headTop);
            }
            Log::Info("Anim bench body extent {} (mesh scale {:.2f}, joints, side / front / any yaw m): upper body {:.3f} / {:.3f} / {:.3f}, "
                "legs {:.3f} / {:.3f} / {:.3f}, arms {:.3f} / {:.3f} / {:.3f}; head joint {:.3f} m above the floor", c.name, AnimConstants::kMeshScale,
                r.side[kUpper], r.front[kUpper], r.anyYaw[kUpper], r.side[kLegs], r.front[kLegs], r.anyYaw[kLegs], r.side[kArms], r.front[kArms],
                r.anyYaw[kArms], r.headTop);
        }
    }

    // 포즈 비용: 상태별 Evaluate (관절 45, 클립 샘플링 1~4개 + 블렌딩 + 계층 + 팔레트).
    std::ofstream cost(dir / "anim-evaluate.csv");
    cost << "state,round,us_median,us_p95\n";
    struct Case
    {
        const char* name;
        AnimPose pose;
    };
    AnimPose idle;
    AnimPose walk;
    walk.speed = 4.0f;
    walk.phase = 0.3f;
    AnimPose air = walk;
    air.grounded = false;
    air.air = 0.6f;
    air.jumped = true;
    air.airSeconds = 0.2f;
    AnimPose land = walk;
    land.land = 0.7f;
    land.landSeconds = 0.3f;
    const Case cases[] = { { "idle", idle }, { "walk", walk }, { "takeoff+air blend", air }, { "land", land } };
    std::vector<Math::Mat4> palette(animator.JointCount());
    for (const Case& c : cases)
    {
        std::vector<double> rounds;
        for (int round = 0; round < 5; ++round)
        {
            std::vector<double> us;
            AnimPose pose = c.pose;
            for (int i = 0; i < 4000; ++i)
            {
                pose.idleSeconds = static_cast<float>(i) * kDt;
                pose.phase = std::fmod(c.pose.phase + static_cast<float>(i) * 0.01f, 1.0f);
                const int64_t start = Clock::Now();
                animator.Evaluate(pose, palette);
                us.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1000.0);
            }
            const double median = Percentile(us, 0.5);
            rounds.push_back(median);
            cost << std::format("{},{},{:.3f},{:.3f}\n", c.name, round, median, Percentile(us, 0.95));
        }
        Log::Info("Anim bench evaluate {}: median of 5 rounds {:.2f} us (P core, 4000 evaluations per round)", c.name, Percentile(rounds, 0.5));
    }
    return true;
}
