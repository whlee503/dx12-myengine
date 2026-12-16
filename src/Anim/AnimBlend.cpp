#include "Anim/AnimBlend.h"

#include "Math/Quat.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Anim
{
    Math::Quat NlerpShortest(const Math::Quat& a, const Math::Quat& b, float t)
    {
        const Math::Quat e = Math::Dot(a, b) < 0.0f ? -b : b;
        const float s = 1.0f - t;
        return Math::Quat{s * a.x + t * e.x, s * a.y + t * e.y, s * a.z + t * e.z, s * a.w + t * e.w}.Normalized();
    }

    void BlendPoses(std::span<const Math::Transform> a, std::span<const Math::Transform> b, float weight, std::span<Math::Transform> out,
                    RotationLerp rotation)
    {
        const size_t count = std::min({a.size(), b.size(), out.size()});
        const float s = 1.0f - weight;
        for (size_t j = 0; j < count; ++j)
        {
            const Math::Transform& x = a[j];
            const Math::Transform& y = b[j];
            Math::Transform r;
            r.translation = x.translation * s + y.translation * weight;
            r.scale = x.scale * s + y.scale * weight;
            r.rotation = rotation == RotationLerp::Slerp ? Math::Slerp(x.rotation, y.rotation, weight) : NlerpShortest(x.rotation, y.rotation, weight);
            out[j] = r;
        }
    }

    int32_t FindJoint(const Skeleton& skeleton, std::string_view name)
    {
        for (size_t j = 0; j < skeleton.names.size(); ++j)
        {
            if (skeleton.names[j] == name)
            {
                return static_cast<int32_t>(j);
            }
        }
        return -1;
    }

    StrideInfo MeasureStride(const Skeleton& skeleton, const Clip& clip, const StrideSettings& settings, std::span<const Math::Transform> blendPose,
                             std::span<StrideSample> samplesOut)
    {
        StrideInfo info;
        const uint32_t n = std::max<uint32_t>(settings.samples, 8);
        const size_t joints = skeleton.JointCount();
        std::vector<Math::Transform> local(joints);
        std::vector<Math::Mat4> world(joints);
        std::vector<StrideSample> samples(n);
        const float duration = clip.Duration();
        info.cycleSeconds = duration;
        const uint32_t root = skeleton.evalOrder.empty() ? 0 : skeleton.evalOrder.front();
        for (uint32_t i = 0; i < n; ++i)
        {
            const float time = clip.startTime + duration * static_cast<float>(i) / static_cast<float>(n);
            SampleClip(skeleton, clip, time, local);
            if (!blendPose.empty())
            {
                BlendPoses(blendPose, local, settings.blendWeight, local);
            }
            ComputeJointWorlds(skeleton, local, world);
            StrideSample& s = samples[i];
            s.time = time;
            for (int f = 0; f < 2; ++f)
            {
                const Math::Mat4& m = world[settings.footJoints[f]];
                s.footY[f] = m.m[3][1];
                s.footZ[f] = m.m[3][2];
            }
            s.rootX = world[root].m[3][0];
            s.rootZ = world[root].m[3][2];
        }

        // 루트의 첫 키와 마지막 키 (반복 주기 밖의 끝 키를 따로 샘플링).
        {
            SampleClip(skeleton, clip, clip.startTime, local);
            ComputeJointWorlds(skeleton, local, world);
            const float x0 = world[root].m[3][0];
            const float z0 = world[root].m[3][2];
            SampleClip(skeleton, clip, clip.endTime, local);
            ComputeJointWorlds(skeleton, local, world);
            info.rootDrift = std::hypot(world[root].m[3][0] - x0, world[root].m[3][2] - z0);
        }

        // 접지: 발 높이가 그 발의 최저점에서 contactHeight 안. 그 동안의 -dz/dt(중앙 차분, 주기로 감음)를 모은다.
        const float dt = duration / static_cast<float>(n);
        double speedSum = 0.0;
        uint32_t contacts = 0;
        std::vector<float> contactSpeeds;
        for (int f = 0; f < 2; ++f)
        {
            float minY = samples[0].footY[f];
            for (const StrideSample& s : samples)
            {
                minY = std::min(minY, s.footY[f]);
            }
            for (uint32_t i = 0; i < n; ++i)
            {
                if (samples[i].footY[f] > minY + settings.contactHeight)
                {
                    continue;
                }
                const float zNext = samples[(i + 1) % n].footZ[f];
                const float zPrev = samples[(i + n - 1) % n].footZ[f];
                const float v = -(zNext - zPrev) / (2.0f * dt);
                contactSpeeds.push_back(v);
                speedSum += v;
                ++contacts;
            }
        }
        if (contacts > 0 && duration > 0.0f)
        {
            // 부호는 모델의 앞 방향을 따른다 (+z가 앞이면 접지한 발이 -z로 가서 양수). 속도와 보폭은 크기로 낸다.
            const float signedSpeed = static_cast<float>(speedSum / contacts);
            info.forwardSign = signedSpeed >= 0.0f ? 1.0f : -1.0f;
            info.speed = std::fabs(signedSpeed);
            info.strideLength = info.speed * duration;
            info.contactFraction = static_cast<float>(contacts) / (2.0f * static_cast<float>(n));
            double slip = 0.0;
            for (const float v : contactSpeeds)
            {
                slip += static_cast<double>(v - signedSpeed) * (v - signedSpeed);
            }
            info.slipRms = static_cast<float>(std::sqrt(slip / contacts));
        }
        for (size_t i = 0; i < std::min<size_t>(samplesOut.size(), samples.size()); ++i)
        {
            samplesOut[i] = samples[i];
        }
        return info;
    }
}
