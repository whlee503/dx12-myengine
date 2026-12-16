#include "Asset/AssetInfoSkin.h"

#include "Anim/Skeleton.h"
#include "Anim/Skinning.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include <windows.h>

namespace
{
    using Clock = std::chrono::steady_clock;

    double UsBetween(Clock::time_point a, Clock::time_point b)
    {
        return std::chrono::duration<double, std::micro>(b - a).count();
    }

    double Percentile(std::vector<double> v, double p)
    {
        if (v.empty())
            return 0.0;
        std::sort(v.begin(), v.end());
        const double at = p * double(v.size() - 1);
        const size_t lo = static_cast<size_t>(at);
        const size_t hi = std::min(lo + 1, v.size() - 1);
        return v[lo] + (v[hi] - v[lo]) * (at - double(lo));
    }

    double MaxAbsFromIdentity(const Math::Mat4& m)
    {
        double e = 0.0;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                e = std::max(e, double(std::fabs(m.m[r][c] - (r == c ? 1.0f : 0.0f))));
        return e;
    }

    double PaletteFromIdentity(const Anim::Skeleton& skeleton, std::span<const Math::Transform> local)
    {
        std::vector<Math::Mat4> world(skeleton.JointCount());
        std::vector<Math::Mat4> palette(skeleton.JointCount());
        Anim::ComputeJointWorlds(skeleton, local, world);
        Anim::ComputeSkinPalette(skeleton, world, palette);
        double e = 0.0;
        for (const Math::Mat4& m : palette)
            e = std::max(e, MaxAbsFromIdentity(m));
        return e;
    }

    // 스킨을 쓰는 첫 메시 노드의 메시. 없으면 -1.
    int32_t SkinnedMesh(const Asset::Scene& scene, uint32_t skin)
    {
        for (const Asset::Node& n : scene.nodes)
            if (n.skin == static_cast<int32_t>(skin) && n.mesh >= 0)
                return n.mesh;
        return -1;
    }

    float Pos(const Asset::Vertex& a, const Asset::Vertex& b)
    {
        const float dx = a.position[0] - b.position[0], dy = a.position[1] - b.position[1], dz = a.position[2] - b.position[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    float AngleDeg(const float a[3], const float b[3])
    {
        const float d = std::clamp(a[0] * b[0] + a[1] * b[1] + a[2] * b[2], -1.0f, 1.0f);
        return std::acos(d) * 57.29578f;
    }

    // 가중치를 levels(255 또는 65535) 단계 정수로 반올림하고 합이 정확히 levels가 되도록 가장 큰 칸을 고친 뒤 되돌린다.
    std::vector<Asset::SkinVertex> QuantizeWeights(const std::vector<Asset::SkinVertex>& in, int levels)
    {
        std::vector<Asset::SkinVertex> out = in;
        for (Asset::SkinVertex& s : out)
        {
            int q[4];
            int sum = 0;
            int largest = 0;
            for (int k = 0; k < 4; ++k)
            {
                q[k] = static_cast<int>(std::lround(s.weights[k] * float(levels)));
                sum += q[k];
                if (s.weights[k] > s.weights[largest])
                    largest = k;
            }
            q[largest] += levels - sum;
            for (int k = 0; k < 4; ++k)
                s.weights[k] = float(q[k]) / float(levels);
        }
        return out;
    }
}

void AssetInfo::PrintSkinSummary(const Asset::Scene& scene)
{
    if (scene.skins.empty() && scene.animations.empty())
        return;

    // 정점 영향: 가중치가 0이 아닌 칸 수의 분포, 가중치 합의 최대 오차, 쓰인 최대 관절 인덱스.
    uint64_t influences[5] = {};
    double maxSumErr = 0.0;
    uint32_t maxJoint = 0;
    for (const Asset::SkinVertex& s : scene.skinVertices)
    {
        int nonzero = 0;
        double sum = 0.0;
        for (int k = 0; k < 4; ++k)
        {
            nonzero += s.weights[k] > 0.0f ? 1 : 0;
            sum += s.weights[k];
            if (s.weights[k] > 0.0f)
                maxJoint = std::max<uint32_t>(maxJoint, s.joints[k]);
        }
        ++influences[nonzero];
        maxSumErr = std::max(maxSumErr, std::fabs(sum - 1.0));
    }
    uint32_t skinnedPrims = 0;
    for (const Asset::Primitive& p : scene.primitives)
        skinnedPrims += p.firstSkinVertex >= 0 ? 1 : 0;
    std::printf("skin vertices %zu (%.2f MiB, %zu B each) in %u skinned prims; influences 1=%llu 2=%llu 3=%llu 4=%llu; "
                "max |sum(w) - 1| %.3g; max joint index %u\n",
                scene.skinVertices.size(), scene.skinVertices.size() * sizeof(Asset::SkinVertex) / 1048576.0,
                sizeof(Asset::SkinVertex), skinnedPrims, static_cast<unsigned long long>(influences[1]),
                static_cast<unsigned long long>(influences[2]), static_cast<unsigned long long>(influences[3]),
                static_cast<unsigned long long>(influences[4]), maxSumErr, maxJoint);

    for (size_t s = 0; s < scene.skins.size(); ++s)
    {
        const Asset::Skin& skin = scene.skins[s];
        Anim::Skeleton skeleton;
        std::string error;
        if (!Anim::BuildSkeleton(scene, static_cast<uint32_t>(s), skeleton, error))
        {
            std::printf("skin %zu '%s': %s\n", s, skin.name.c_str(), error.c_str());
            continue;
        }
        int roots = 0;
        for (int32_t p : skeleton.parents)
            roots += p < 0 ? 1 : 0;
        std::vector<Math::Transform> local = skeleton.restLocal;
        const double restErr = PaletteFromIdentity(skeleton, local);
        Anim::BindPoseLocal(skeleton, local);
        const double bindErr = PaletteFromIdentity(skeleton, local);
        std::printf("skin %zu '%s': joints %zu, root joints %d, skeleton node %d; palette at rest pose max |P - I| %.3g, "
                    "at bind pose (from inverseBind) %.3g\n",
                    s, skin.name.c_str(), skin.joints.size(), roots, skin.skeleton, restErr, bindErr);
    }

    for (const Asset::Animation& a : scene.animations)
    {
        int paths[3] = {};
        int interp[2] = {};
        size_t minKeys = SIZE_MAX;
        size_t maxKeys = 0;
        for (const Asset::AnimationChannel& c : a.channels)
        {
            ++paths[static_cast<int>(c.path)];
            ++interp[static_cast<int>(c.interpolation)];
            minKeys = std::min(minKeys, c.times.size());
            maxKeys = std::max(maxKeys, c.times.size());
        }
        std::printf("animation '%s': channels %zu (T %d, R %d, S %d; step %d, linear %d), keys %zu-%zu, time %.4f-%.4f s (length %.4f s)\n",
                    a.name.c_str(), a.channels.size(), paths[0], paths[1], paths[2], interp[0], interp[1],
                    a.channels.empty() ? 0 : minKeys, maxKeys, a.startTime, a.endTime, a.endTime - a.startTime);
    }
}

bool AssetInfo::RunSkinBench(const Asset::Scene& scene, int samplesPerClip, int passes, const std::filesystem::path& csvPath,
                             unsigned long long affinity)
{
    if (affinity != 0 && SetThreadAffinityMask(GetCurrentThread(), static_cast<DWORD_PTR>(affinity)) == 0)
    {
        std::printf("skin bench: SetThreadAffinityMask(0x%llx) 실패\n", affinity);
        return false;
    }
    if (scene.skins.empty() || scene.animations.empty())
    {
        std::printf("skin bench: 스킨이나 애니메이션이 없다\n");
        return false;
    }
    const int32_t mesh = SkinnedMesh(scene, 0);
    Anim::Skeleton skeleton;
    std::string error;
    if (mesh < 0 || !Anim::BuildSkeleton(scene, 0, skeleton, error))
    {
        std::printf("skin bench: 스킨 0을 쓰는 메시가 없거나 스켈레톤 실패 %s\n", error.c_str());
        return false;
    }
    std::vector<Anim::Clip> clips;
    for (const Asset::Animation& a : scene.animations)
        clips.push_back(Anim::BuildClip(scene, a, skeleton));

    const size_t joints = skeleton.JointCount();
    std::vector<Math::Transform> local(joints);
    std::vector<Math::Transform> localNlerp(joints);
    std::vector<Math::Mat4> world(joints);
    std::vector<Math::Mat4> palette(joints);
    std::vector<Math::Mat4> paletteNlerp(joints);
    std::vector<Asset::Vertex> skinned(scene.vertices.size());
    std::vector<Asset::Vertex> other(scene.vertices.size());
    uint64_t skinnedCount = 0;

    // 클립마다 [start, end]를 samplesPerClip개로 고르게 나눈 시각들. 프레임 하나 = 한 시각의 포즈 + 팔레트 + 스키닝.
    struct FrameTime
    {
        double sampleUs, paletteUs, skinUs;
    };
    std::vector<FrameTime> frames;
    std::vector<double> nlerpSampleUs;
    std::vector<double> matrixSkinUs;
    const int total = int(clips.size()) * samplesPerClip;
    for (int pass = 0; pass < passes; ++pass)
    {
        for (int f = 0; f < total; ++f)
        {
            const Anim::Clip& clip = clips[size_t(f / samplesPerClip)];
            const float t = clip.startTime + clip.Duration() * float(f % samplesPerClip) / float(std::max(1, samplesPerClip - 1));
            const Clock::time_point t0 = Clock::now();
            Anim::SampleClip(skeleton, clip, t, local);
            const Clock::time_point t1 = Clock::now();
            Anim::ComputeJointWorlds(skeleton, local, world);
            Anim::ComputeSkinPalette(skeleton, world, palette);
            const Clock::time_point t2 = Clock::now();
            skinnedCount = Anim::SkinMesh(scene, uint32_t(mesh), palette, skinned);
            const Clock::time_point t3 = Clock::now();
            Anim::SampleClip(skeleton, clip, t, localNlerp, Anim::RotationLerp::Nlerp);
            const Clock::time_point t4 = Clock::now();
            Anim::SkinMesh(scene, uint32_t(mesh), palette, other, Anim::NormalTransform::Matrix);
            const Clock::time_point t5 = Clock::now();
            if (pass > 0)
            {
                frames.push_back({UsBetween(t0, t1), UsBetween(t1, t2), UsBetween(t2, t3)});
                nlerpSampleUs.push_back(UsBetween(t3, t4));
                matrixSkinUs.push_back(UsBetween(t4, t5));
            }
        }
    }

    std::vector<double> sample, pal, skin, frame;
    for (const FrameTime& f : frames)
    {
        sample.push_back(f.sampleUs);
        pal.push_back(f.paletteUs);
        skin.push_back(f.skinUs);
        frame.push_back(f.sampleUs + f.paletteUs + f.skinUs);
    }
    std::printf("skin bench: joints %zu, tracks/clip %zu, skinned vertices %llu, clips %zu x %d samples, passes %d (first discarded), "
                "frames %zu, affinity 0x%llx, last processor %lu\n",
                joints, clips[0].tracks.size(), static_cast<unsigned long long>(skinnedCount), clips.size(), samplesPerClip, passes,
                frames.size(), affinity, GetCurrentProcessorNumber());
    auto line = [](const char* name, const std::vector<double>& v) {
        std::printf("  %-26s median %8.2f us  p95 %8.2f  min %8.2f\n", name, Percentile(v, 0.5), Percentile(v, 0.95),
                    Percentile(v, 0.0));
    };
    line("pose sample (slerp)", sample);
    line("pose sample (nlerp)", nlerpSampleUs);
    line("joint worlds + palette", pal);
    line("skin (inverse transpose)", skin);
    line("skin (matrix normals)", matrixSkinUs);
    line("frame (slerp + palette + skin)", frame);

    // 오차: slerp 대 nlerp (관절 회전 각, 스킨드 위치), 노멀 변환 두 가지, 가중치 양자화.
    double maxJointAngleDeg = 0.0;
    double maxNlerpPos = 0.0;
    double maxNormalDeg = 0.0;
    double sumNormalDeg = 0.0;
    uint64_t normalCount = 0;
    double maxQ16 = 0.0;
    double maxQ8 = 0.0;
    std::string worstNormalClip;
    const std::vector<Asset::SkinVertex> q16 = QuantizeWeights(scene.skinVertices, 65535);
    const std::vector<Asset::SkinVertex> q8 = QuantizeWeights(scene.skinVertices, 255);
    Asset::Scene quantized; // 스킨 정점만 바꾼 사본으로 SkinMesh를 쓴다
    quantized.vertices = scene.vertices;
    quantized.primitives = scene.primitives;
    quantized.meshes = scene.meshes;
    for (int f = 0; f < total; ++f)
    {
        const Anim::Clip& clip = clips[size_t(f / samplesPerClip)];
        const float t = clip.startTime + clip.Duration() * float(f % samplesPerClip) / float(std::max(1, samplesPerClip - 1));
        Anim::SampleClip(skeleton, clip, t, local);
        Anim::SampleClip(skeleton, clip, t, localNlerp, Anim::RotationLerp::Nlerp);
        for (size_t j = 0; j < joints; ++j)
        {
            const float d = std::min(1.0f, std::fabs(Math::Dot(local[j].rotation, localNlerp[j].rotation)));
            maxJointAngleDeg = std::max(maxJointAngleDeg, 2.0 * std::acos(double(d)) * 57.29577951);
        }
        Anim::ComputeJointWorlds(skeleton, local, world);
        Anim::ComputeSkinPalette(skeleton, world, palette);
        Anim::ComputeJointWorlds(skeleton, localNlerp, world);
        Anim::ComputeSkinPalette(skeleton, world, paletteNlerp);

        Anim::SkinMesh(scene, uint32_t(mesh), palette, skinned);
        Anim::SkinMesh(scene, uint32_t(mesh), paletteNlerp, other);
        for (size_t i = 0; i < skinned.size(); ++i)
            maxNlerpPos = std::max(maxNlerpPos, double(Pos(skinned[i], other[i])));

        Anim::SkinMesh(scene, uint32_t(mesh), palette, other, Anim::NormalTransform::Matrix);
        for (size_t i = 0; i < skinned.size(); ++i)
        {
            const double a = AngleDeg(skinned[i].normal, other[i].normal);
            if (a > maxNormalDeg)
            {
                maxNormalDeg = a;
                worstNormalClip = clip.name;
            }
            sumNormalDeg += a;
            ++normalCount;
        }

        quantized.skinVertices = q16;
        Anim::SkinMesh(quantized, uint32_t(mesh), palette, other);
        for (size_t i = 0; i < skinned.size(); ++i)
            maxQ16 = std::max(maxQ16, double(Pos(skinned[i], other[i])));
        quantized.skinVertices = q8;
        Anim::SkinMesh(quantized, uint32_t(mesh), palette, other);
        for (size_t i = 0; i < skinned.size(); ++i)
            maxQ8 = std::max(maxQ8, double(Pos(skinned[i], other[i])));
    }
    std::printf("  slerp vs nlerp: max joint rotation diff %.4f deg, max skinned position diff %.3g m\n", maxJointAngleDeg, maxNlerpPos);
    std::printf("  normals matrix vs inverse transpose: max %.3f deg (clip '%s'), mean %.4f deg\n", maxNormalDeg,
                worstNormalClip.c_str(), sumNormalDeg / double(std::max<uint64_t>(1, normalCount)));
    std::printf("  weight quantization vs float: unorm16 max position diff %.3g m, unorm8 %.3g m\n", maxQ16, maxQ8);

    if (!csvPath.empty())
    {
        std::ofstream csv(csvPath);
        csv << "frame,clip,sample_slerp_us,sample_nlerp_us,palette_us,skin_inverse_transpose_us,skin_matrix_normals_us\n";
        for (size_t i = 0; i < frames.size(); ++i)
        {
            const size_t f = i % size_t(total);
            csv << i << ',' << clips[f / size_t(samplesPerClip)].name << ',' << frames[i].sampleUs << ',' << nlerpSampleUs[i] << ','
                << frames[i].paletteUs << ',' << frames[i].skinUs << ',' << matrixSkinUs[i] << '\n';
        }
    }
    return true;
}
