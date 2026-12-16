#include "Anim/Skeleton.h"

#include "Math/Quat.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Anim
{
    bool BuildSkeleton(const Asset::Scene& scene, uint32_t skinIndex, Skeleton& out, std::string& error)
    {
        out = Skeleton{};
        if (skinIndex >= scene.skins.size())
        {
            error = "스킨 인덱스가 범위를 벗어난다";
            return false;
        }
        const Asset::Skin& skin = scene.skins[skinIndex];
        const size_t count = skin.joints.size();
        std::vector<int32_t> jointOfNode(scene.nodes.size(), -1);
        for (size_t j = 0; j < count; ++j)
        {
            if (skin.joints[j] >= scene.nodes.size())
            {
                error = "관절 " + std::to_string(j) + "의 노드 인덱스가 범위를 벗어난다";
                return false;
            }
            jointOfNode[skin.joints[j]] = static_cast<int32_t>(j);
        }

        out.names.resize(count);
        out.nodes = skin.joints;
        out.parents.assign(count, -1);
        out.parentOffset.assign(count, Math::Mat4::Identity());
        out.restLocal.resize(count);
        out.inverseBind = skin.inverseBind;
        std::vector<uint32_t> depth(count, 0);
        for (size_t j = 0; j < count; ++j)
        {
            const Asset::Node& node = scene.nodes[skin.joints[j]];
            out.names[j] = node.name;
            out.restLocal[j] = node.rest;
            // 가장 가까운 관절 조상까지 올라가며 관절 아닌 노드의 local을 곱한다 (행 벡터: 아래 노드가 먼저).
            Math::Mat4 offset = Math::Mat4::Identity();
            int32_t n = node.parent;
            while (n >= 0 && jointOfNode[static_cast<size_t>(n)] < 0)
            {
                offset = offset * scene.nodes[static_cast<size_t>(n)].local;
                n = scene.nodes[static_cast<size_t>(n)].parent;
            }
            out.parentOffset[j] = offset;
            out.parents[j] = n >= 0 ? jointOfNode[static_cast<size_t>(n)] : -1;
        }
        // 관절 조상 수(깊이)로 정렬하면 부모가 먼저 온다. 같은 깊이는 스킨 순서를 지킨다.
        for (size_t j = 0; j < count; ++j)
        {
            for (int32_t p = out.parents[j]; p >= 0; p = out.parents[static_cast<size_t>(p)])
            {
                if (++depth[j] > count)
                {
                    error = "관절 계층에 순환이 있다";
                    return false;
                }
            }
        }
        out.evalOrder.resize(count);
        std::iota(out.evalOrder.begin(), out.evalOrder.end(), 0u);
        std::stable_sort(out.evalOrder.begin(), out.evalOrder.end(),
                         [&](uint32_t a, uint32_t b) { return depth[a] < depth[b]; });
        return true;
    }

    Clip BuildClip(const Asset::Scene& scene, const Asset::Animation& animation, const Skeleton& skeleton)
    {
        Clip clip;
        clip.name = animation.name;
        clip.startTime = animation.startTime;
        clip.endTime = animation.endTime;
        std::vector<int32_t> jointOfNode(scene.nodes.size(), -1);
        for (size_t j = 0; j < skeleton.nodes.size(); ++j)
            jointOfNode[skeleton.nodes[j]] = static_cast<int32_t>(j);
        for (const Asset::AnimationChannel& ch : animation.channels)
        {
            const int32_t joint = ch.node < jointOfNode.size() ? jointOfNode[ch.node] : -1;
            if (joint < 0)
            {
                ++clip.ignoredChannels;
                continue;
            }
            Track t;
            t.joint = static_cast<uint32_t>(joint);
            t.path = ch.path;
            t.interpolation = ch.interpolation;
            t.times = ch.times;
            t.values = ch.values;
            clip.tracks.push_back(std::move(t));
        }
        return clip;
    }

    namespace
    {
        Math::Quat Nlerp(const Math::Quat& a, const Math::Quat& b, float t)
        {
            const Math::Quat e = Math::Dot(a, b) < 0.0f ? -b : b;
            const float s = 1.0f - t;
            return Math::Quat{s * a.x + t * e.x, s * a.y + t * e.y, s * a.z + t * e.z, s * a.w + t * e.w}.Normalized();
        }

        Math::Vec3 Key3(const Track& t, size_t k)
        {
            const float* v = t.values.data() + k * 3;
            return {v[0], v[1], v[2]};
        }

        Math::Quat Key4(const Track& t, size_t k)
        {
            const float* v = t.values.data() + k * 4;
            return {v[0], v[1], v[2], v[3]};
        }
    }

    void SampleClip(const Skeleton& skeleton, const Clip& clip, float time, std::span<Math::Transform> local, RotationLerp rotation)
    {
        const size_t count = std::min(local.size(), skeleton.restLocal.size());
        for (size_t j = 0; j < count; ++j)
            local[j] = skeleton.restLocal[j];

        for (const Track& track : clip.tracks)
        {
            if (track.joint >= count || track.times.empty())
                continue;
            // k0, k1: time을 감싸는 두 키. alpha: 그 사이 비율. 첫 키 앞과 마지막 키 뒤는 끝 키 하나로 자른다.
            const size_t keys = track.times.size();
            size_t k0 = 0;
            size_t k1 = 0;
            float alpha = 0.0f;
            if (time >= track.times.back())
            {
                k0 = k1 = keys - 1;
            }
            else if (time > track.times.front())
            {
                const auto it = std::upper_bound(track.times.begin(), track.times.end(), time);
                k1 = static_cast<size_t>(it - track.times.begin()); // times[k1] > time, k1 >= 1
                k0 = k1 - 1;
                if (track.interpolation == Asset::AnimationInterpolation::Step)
                    k1 = k0;
                else
                    alpha = (time - track.times[k0]) / (track.times[k1] - track.times[k0]);
            }

            Math::Transform& out = local[track.joint];
            switch (track.path)
            {
            case Asset::AnimationPath::Translation:
            {
                const Math::Vec3 a = Key3(track, k0);
                out.translation = k0 == k1 ? a : a + (Key3(track, k1) - a) * alpha;
                break;
            }
            case Asset::AnimationPath::Scale:
            {
                const Math::Vec3 a = Key3(track, k0);
                out.scale = k0 == k1 ? a : a + (Key3(track, k1) - a) * alpha;
                break;
            }
            case Asset::AnimationPath::Rotation:
            {
                const Math::Quat a = Key4(track, k0);
                if (k0 == k1)
                    out.rotation = a;
                else if (rotation == RotationLerp::Slerp)
                    out.rotation = Math::Slerp(a, Key4(track, k1), alpha);
                else
                    out.rotation = Nlerp(a, Key4(track, k1), alpha);
                break;
            }
            }
        }
    }

    float LoopClipTime(const Clip& clip, double playTime)
    {
        const double length = static_cast<double>(clip.endTime) - static_cast<double>(clip.startTime);
        if (!(length > 0.0))
            return clip.startTime;
        double phase = std::fmod(playTime, length);
        if (phase < 0.0)
            phase += length;
        return static_cast<float>(static_cast<double>(clip.startTime) + phase);
    }

    void ComputeJointWorlds(const Skeleton& skeleton, std::span<const Math::Transform> local, std::span<Math::Mat4> world)
    {
        for (const uint32_t j : skeleton.evalOrder)
        {
            const int32_t parent = skeleton.parents[j];
            const Math::Mat4 above = parent >= 0 ? skeleton.parentOffset[j] * world[static_cast<size_t>(parent)]
                                                 : skeleton.parentOffset[j];
            world[j] = local[j].ToMatrix() * above;
        }
    }

    void ComputeSkinPalette(const Skeleton& skeleton, std::span<const Math::Mat4> world, std::span<Math::Mat4> palette)
    {
        const size_t count = skeleton.JointCount();
        for (size_t j = 0; j < count; ++j)
            palette[j] = skeleton.inverseBind[j] * world[j];
    }

    void BindPoseLocal(const Skeleton& skeleton, std::span<Math::Transform> local)
    {
        const size_t count = skeleton.JointCount();
        std::vector<Math::Mat4> bindWorld(count);
        for (size_t j = 0; j < count; ++j)
            bindWorld[j] = skeleton.inverseBind[j].Inverse();
        for (size_t j = 0; j < count; ++j)
        {
            // world = local * offset * parentWorld → local = world * (offset * parentWorld)^-1
            const int32_t parent = skeleton.parents[j];
            const Math::Mat4 above = parent >= 0 ? skeleton.parentOffset[j] * bindWorld[static_cast<size_t>(parent)]
                                                 : skeleton.parentOffset[j];
            local[j] = Math::Transform::FromMatrix(bindWorld[j] * above.Inverse());
        }
    }
}
