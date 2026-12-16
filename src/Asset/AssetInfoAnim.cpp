#include "Asset/AssetInfoSkin.h"

#include "Anim/AnimBlend.h"
#include "Anim/Skeleton.h"
#include "Math/Quat.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

// myengine_asset_info --anim-stats (M10-4, 결정 0078): 클립의 루트 이동, 이동 클립의 보폭(1배 재생 속도), idle과 섞은 보폭,
// 블렌드 회전의 slerp/nlerp 차이와 비용.
namespace
{
    const Anim::Clip* FindClip(const std::vector<Anim::Clip>& clips, const char* name)
    {
        for (const Anim::Clip& c : clips)
            if (c.name == name)
                return &c;
        return nullptr;
    }

    double AngleBetween(const Math::Quat& a, const Math::Quat& b)
    {
        const double d = std::min(1.0, std::fabs(double(Math::Dot(a, b))));
        return 2.0 * std::acos(d);
    }
}

bool AssetInfo::RunAnimStats(const Asset::Scene& scene, const std::filesystem::path& csvPath)
{
    Anim::Skeleton skeleton;
    std::string error;
    if (scene.skins.empty() || !Anim::BuildSkeleton(scene, 0, skeleton, error))
    {
        std::printf("anim stats: 스킨이 없거나 스켈레톤 실패 %s\n", error.c_str());
        return false;
    }
    std::vector<Anim::Clip> clips;
    for (const Asset::Animation& a : scene.animations)
        clips.push_back(Anim::BuildClip(scene, a, skeleton));
    const size_t joints = skeleton.JointCount();
    std::vector<Math::Transform> local(joints);
    std::vector<Math::Mat4> world(joints);

    // 1. 클립마다 루트 관절과 발의 움직임 범위.
    const uint32_t root = skeleton.evalOrder.front();
    const int32_t ballL = Anim::FindJoint(skeleton, "ball.l");
    const int32_t ballR = Anim::FindJoint(skeleton, "ball.r");
    std::printf("anim stats: root joint '%s', feet ball.l %d ball.r %d\n", skeleton.names[root].c_str(), ballL, ballR);
    {
        // 모델의 앞: 바인드 포즈에서 발 앞꿈치(ball)가 발목(foot) 앞에 있다.
        Anim::BindPoseLocal(skeleton, local);
        Anim::ComputeJointWorlds(skeleton, local, world);
        const int32_t footL = Anim::FindJoint(skeleton, "foot.l");
        const int32_t head = Anim::FindJoint(skeleton, "head");
        if (footL >= 0 && ballL >= 0 && head >= 0)
            std::printf("  bind pose: ball.l - foot.l = (%+.3f, %+.3f, %+.3f), head y %.3f\n", world[size_t(ballL)].m[3][0] - world[size_t(footL)].m[3][0],
                        world[size_t(ballL)].m[3][1] - world[size_t(footL)].m[3][1], world[size_t(ballL)].m[3][2] - world[size_t(footL)].m[3][2],
                        world[size_t(head)].m[3][1]);
    }
    for (const Anim::Clip& clip : clips)
    {
        float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f, minZ = 1e9f, maxZ = -1e9f, minFoot = 1e9f;
        for (int i = 0; i <= 120; ++i)
        {
            Anim::SampleClip(skeleton, clip, clip.startTime + clip.Duration() * float(i) / 120.0f, local);
            Anim::ComputeJointWorlds(skeleton, local, world);
            const Math::Mat4& r = world[root];
            minX = std::min(minX, r.m[3][0]); maxX = std::max(maxX, r.m[3][0]);
            minY = std::min(minY, r.m[3][1]); maxY = std::max(maxY, r.m[3][1]);
            minZ = std::min(minZ, r.m[3][2]); maxZ = std::max(maxZ, r.m[3][2]);
            if (ballL >= 0 && ballR >= 0)
                minFoot = std::min({minFoot, world[size_t(ballL)].m[3][1], world[size_t(ballR)].m[3][1]});
        }
        const Anim::StrideInfo s = Anim::MeasureStride(skeleton, clip, {{uint32_t(std::max(ballL, 0)), uint32_t(std::max(ballR, 0))}, 1.0f, 60});
        std::printf("  %-22s %.3f s | root x %+.3f..%+.3f y %.3f..%.3f z %+.3f..%+.3f, first-last drift %.4f m | lowest ball y %.3f\n",
                    clip.name.c_str(), clip.Duration(), minX, maxX, minY, maxY, minZ, maxZ, s.rootDrift, minFoot);
    }

    // 2. 이동 클립(run)의 보폭: run만, idle 첫 키 포즈와 섞은 것.
    const Anim::Clip* run = FindClip(clips, "run");
    const Anim::Clip* idle = FindClip(clips, "idle");
    if (run == nullptr || idle == nullptr || ballL < 0 || ballR < 0)
    {
        std::printf("anim stats: run, idle, ball.l/r 중 없는 것이 있다\n");
        return false;
    }
    std::vector<Math::Transform> idlePose(joints);
    Anim::SampleClip(skeleton, *idle, idle->startTime, idlePose);
    const uint32_t samples = 600;
    std::vector<Anim::StrideSample> trace(samples);
    std::ofstream csv;
    if (!csvPath.empty())
    {
        csv.open(csvPath);
        csv << "weight,contact_height,time,ball_l_y,ball_l_z,ball_r_y,ball_r_z,root_x,root_z\n";
    }
    std::printf("stride (run blended with idle first key, ball joints, %u samples per cycle):\n", samples);
    std::printf("  %-6s %-8s %-10s %-10s %-10s %-10s %-12s %-12s\n", "weight", "contact", "speed m/s", "stride m", "contact %", "slip rms",
                "rate @4 m/s", "rate @8 m/s");
    for (const float contact : {0.01f, 0.02f, 0.04f})
    {
        for (const float weight : {1.0f, 0.75f, 0.6f, 0.5f, 0.4f, 0.25f})
        {
            Anim::StrideSettings settings{{uint32_t(ballL), uint32_t(ballR)}, weight, samples, contact};
            const Anim::StrideInfo s = weight < 1.0f ? Anim::MeasureStride(skeleton, *run, settings, idlePose, trace)
                                                     : Anim::MeasureStride(skeleton, *run, settings, {}, trace);
            std::printf("  %-6.2f %-8.3f %-10.3f %-10.3f %-10.1f %-10.3f %-12.3f %-12.3f fwd %+.0f z\n", weight, contact, s.speed, s.strideLength,
                        100.0f * s.contactFraction, s.slipRms, s.speed > 0.0f ? 4.0f / s.speed : 0.0f, s.speed > 0.0f ? 8.0f / s.speed : 0.0f,
                        double(s.forwardSign));
            if (csv && contact == 0.02f)
            {
                for (const Anim::StrideSample& t : trace)
                    csv << weight << ',' << contact << ',' << t.time << ',' << t.footY[0] << ',' << t.footZ[0] << ',' << t.footY[1] << ','
                        << t.footZ[1] << ',' << t.rootX << ',' << t.rootZ << '\n';
            }
        }
    }

    // 3. 블렌드 회전: idle ↔ run(시각 여러 개) 가중치 0.5의 slerp 대 nlerp 관절 각 차이와 비용.
    std::vector<Math::Transform> runPose(joints), a(joints), b(joints);
    double maxAngle = 0.0, sumAngle = 0.0;
    size_t count = 0;
    for (int i = 0; i < 60; ++i)
    {
        Anim::SampleClip(skeleton, *run, run->startTime + run->Duration() * float(i) / 60.0f, runPose);
        for (const float w : {0.25f, 0.5f, 0.75f})
        {
            Anim::BlendPoses(idlePose, runPose, w, a, Anim::RotationLerp::Slerp);
            Anim::BlendPoses(idlePose, runPose, w, b, Anim::RotationLerp::Nlerp);
            for (size_t j = 0; j < joints; ++j)
            {
                const double e = AngleBetween(a[j].rotation, b[j].rotation);
                maxAngle = std::max(maxAngle, e);
                sumAngle += e;
                ++count;
            }
        }
    }
    // 비용: 같은 두 포즈를 반복해 섞는다 (관절 45개 한 번).
    auto time = [&](Anim::RotationLerp lerp) {
        const int reps = 200000;
        float sink = 0.0f;
        const auto t0 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; ++r)
        {
            Anim::BlendPoses(idlePose, runPose, 0.3f + 0.4f * float(r & 1), a, lerp);
            sink += a[r % joints].rotation.w;
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (sink == 12345.0f)
            std::printf("%f", sink);
        return std::chrono::duration<double, std::nano>(t1 - t0).count() / reps;
    };
    const double slerpNs = time(Anim::RotationLerp::Slerp);
    const double nlerpNs = time(Anim::RotationLerp::Nlerp);
    std::printf("blend rotation idle<->run w 0.25/0.5/0.75, 60 run times x %zu joints: slerp vs nlerp max %.4f deg, mean %.5f deg; "
                "BlendPoses %zu joints slerp %.0f ns, nlerp %.0f ns\n",
                joints, maxAngle * 57.2957795, sumAngle / double(count) * 57.2957795, joints, slerpNs, nlerpNs);
    return true;
}
