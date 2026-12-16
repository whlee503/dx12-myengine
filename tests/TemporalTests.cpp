// TAA jitter, 모션 벡터 재투영 (M5-4, 결정 0039, 0040)과 프레임 번호 카메라 경로 (--camera-path).
#include "App/CameraPath.h"
#include "App/CameraPresets.h"
#include "Renderer/TemporalMath.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
    constexpr uint32_t kWidth = 1920;
    constexpr uint32_t kHeight = 1080;
    constexpr float kAspect = static_cast<float>(kWidth) / static_cast<float>(kHeight);
    // Sponza 월드 AABB (CameraPresets 주석의 값).
    const Math::Vec3 kBoundsMin{ -15.4f, -1.0f, -8.8f };
    const Math::Vec3 kBoundsMax{ 14.4f, 11.4f, 9.5f };

    Math::Mat4 ViewProjection(const CameraPose& pose)
    {
        return CameraPresets::ViewProjection(CameraPresets::SetupLookAt(pose.eye, pose.target, kAspect), false);
    }

    // 결정적인 의사 난수 (테스트가 실행마다 같다).
    struct Lcg
    {
        uint32_t state = 12345u;
        float Next()
        {
            state = state * 1664525u + 1013904223u;
            return static_cast<float>(state >> 8) / static_cast<float>(1u << 24);
        }
    };

    TemporalMath::Float2 Pixels(TemporalMath::Float2 uv)
    {
        return { uv.x * kWidth, uv.y * kHeight };
    }
}

TEST_CASE("Halton(2,3) jitter: known values, range, and zero mean over the sequence")
{
    CHECK(TemporalMath::Halton(1, 2) == doctest::Approx(0.5f));
    CHECK(TemporalMath::Halton(2, 2) == doctest::Approx(0.25f));
    CHECK(TemporalMath::Halton(3, 2) == doctest::Approx(0.75f));
    CHECK(TemporalMath::Halton(1, 3) == doctest::Approx(1.0f / 3.0f));
    CHECK(TemporalMath::Halton(2, 3) == doctest::Approx(2.0f / 3.0f));
    CHECK(TemporalMath::Halton(4, 3) == doctest::Approx(4.0f / 9.0f));

    for (const uint32_t length : { 8u, 16u })
    {
        double sumX = 0.0;
        double sumY = 0.0;
        for (uint64_t frame = 0; frame < length; ++frame)
        {
            const TemporalMath::Float2 j = TemporalMath::JitterPixels(frame, length);
            CHECK(j.x >= -0.5f);
            CHECK(j.x < 0.5f);
            CHECK(j.y >= -0.5f);
            CHECK(j.y < 0.5f);
            sumX += j.x;
            sumY += j.y;
            // 같은 프레임 번호는 같은 값, 길이마다 되풀이한다.
            const TemporalMath::Float2 again = TemporalMath::JitterPixels(frame + length * 7, length);
            CHECK(again.x == j.x);
            CHECK(again.y == j.y);
        }
        // Halton은 낮은 불일치 수열이라 짧은 길이에서도 평균이 픽셀 중심 근처다.
        CHECK(std::abs(sumX / length) < 0.07);
        CHECK(std::abs(sumY / length) < 0.07);
    }
    const TemporalMath::Float2 none = TemporalMath::JitterPixels(5, 0);
    CHECK(none.x == 0.0f);
    CHECK(none.y == 0.0f);
}

TEST_CASE("ApplyJitter moves every projected point by the jitter in pixels")
{
    const Math::Mat4 vp = ViewProjection(CameraPath::PresetPose(0, kBoundsMin, kBoundsMax));
    const TemporalMath::Float2 jitter{ 0.375f, -0.2f };
    const Math::Mat4 jittered = TemporalMath::ApplyJitter(vp, jitter, kWidth, kHeight);
    Lcg random;
    for (int i = 0; i < 200; ++i)
    {
        const Math::Vec3 p{ -10.0f + 20.0f * random.Next(), 0.5f + 8.0f * random.Next(), -6.0f + 12.0f * random.Next() };
        const Math::Vec4 clip = Math::Vec4(p, 1.0f) * vp;
        if (clip.w <= 0.1f)
        {
            continue;
        }
        const TemporalMath::Float2 a = Pixels(TemporalMath::ClipToUv(clip));
        const TemporalMath::Float2 b = Pixels(TemporalMath::ClipToUv(Math::Vec4(p, 1.0f) * jittered));
        CHECK(b.x - a.x == doctest::Approx(jitter.x).epsilon(1e-3));
        CHECK(b.y - a.y == doctest::Approx(jitter.y).epsilon(1e-3));
        // 깊이는 그대로다.
        CHECK((Math::Vec4(p, 1.0f) * jittered).z == doctest::Approx(clip.z).epsilon(1e-6));
    }
}

TEST_CASE("Motion vectors from depth: exactly zero for a still camera, even with jitter")
{
    const Math::Mat4 vp = ViewProjection(CameraPath::PresetPose(1, kBoundsMin, kBoundsMax));
    Lcg random;
    int checked = 0;
    for (uint64_t frame = 0; frame < 16; ++frame)
    {
        const Math::Mat4 jittered = TemporalMath::ApplyJitter(vp, TemporalMath::JitterPixels(frame, 8), kWidth, kHeight);
        const Math::Mat4 inverse = jittered.Inverse();
        for (int i = 0; i < 64; ++i)
        {
            const TemporalMath::Float2 uv{ (std::floor(random.Next() * kWidth) + 0.5f) / kWidth,
                (std::floor(random.Next() * kHeight) + 0.5f) / kHeight };
            // 배경(먼 평면, 깊이 1)도 포함한다.
            const float depth = i % 8 == 0 ? 1.0f : 0.9f + 0.0999f * random.Next();
            const TemporalMath::Float2 motion = TemporalMath::MotionFromDepth(uv, depth, inverse, vp, vp);
            CHECK(motion.x == 0.0f);
            CHECK(motion.y == 0.0f);
            ++checked;
        }
    }
    CHECK(checked == 16 * 64);
}

TEST_CASE("Motion vectors from depth reproject a surface point to where the previous camera saw it")
{
    // orbit 경로의 프레임 60 → 61, 그리고 큰 이동(presets 경로 한 구간 중간)에서.
    CameraPathSettings orbit;
    orbit.mode = CameraPathMode::Orbit;
    CameraPathSettings presets;
    presets.mode = CameraPathMode::Presets;
    struct Case
    {
        CameraPathSettings settings;
        uint64_t frame;
    };
    const Case cases[] = { { orbit, 61 }, { orbit, 200 }, { presets, 120 }, { presets, 400 } };
    Lcg random;
    for (const Case& c : cases)
    {
        const Math::Mat4 previous = ViewProjection(CameraPath::Evaluate(c.settings, 0, c.frame - 1, kBoundsMin, kBoundsMax));
        const Math::Mat4 current = ViewProjection(CameraPath::Evaluate(c.settings, 0, c.frame, kBoundsMin, kBoundsMax));
        const TemporalMath::Float2 jitter = TemporalMath::JitterPixels(c.frame, 8);
        const Math::Mat4 jittered = TemporalMath::ApplyJitter(current, jitter, kWidth, kHeight);
        const Math::Mat4 inverse = jittered.Inverse();
        int checked = 0;
        for (int i = 0; i < 400 && checked < 100; ++i)
        {
            // 화면 안에 보이는 표면 점을 하나 고른다 (지금 jitter한 카메라의 픽셀 중심을 지나는 점).
            const Math::Vec3 p{ -12.0f + 24.0f * random.Next(), 0.2f + 9.0f * random.Next(), -7.0f + 14.0f * random.Next() };
            const Math::Vec4 clip = Math::Vec4(p, 1.0f) * jittered;
            if (clip.w <= 0.5f || std::abs(clip.x) > clip.w || std::abs(clip.y) > clip.w)
            {
                continue;
            }
            const TemporalMath::Float2 uv = TemporalMath::ClipToUv(clip);
            const float depth = clip.z / clip.w;
            const TemporalMath::Float2 motion = TemporalMath::MotionFromDepth(uv, depth, inverse, current, previous);
            // 앞 프레임이 그 점을 본 uv (jitter 없음) = 지금 jitter 없는 uv − 모션 벡터.
            const TemporalMath::Float2 expectedPrevious = TemporalMath::ClipToUv(Math::Vec4(p, 1.0f) * previous);
            const TemporalMath::Float2 currentUnjittered = TemporalMath::ClipToUv(Math::Vec4(p, 1.0f) * current);
            const TemporalMath::Float2 reprojected{ currentUnjittered.x - motion.x, currentUnjittered.y - motion.y };
            // 깊이를 float로 되돌리는 오차 안 (1/100 픽셀).
            CHECK(std::abs(reprojected.x - expectedPrevious.x) * kWidth < 0.01f);
            CHECK(std::abs(reprojected.y - expectedPrevious.y) * kHeight < 0.01f);
            // jitter한 픽셀 중심에서 모션 벡터를 빼면 앞 위치에서 jitter만큼 떨어진다 (TAA의 history uv).
            const TemporalMath::Float2 historyUv{ uv.x - motion.x, uv.y - motion.y };
            CHECK((historyUv.x - expectedPrevious.x) * kWidth == doctest::Approx(jitter.x).epsilon(0.02));
            CHECK((historyUv.y - expectedPrevious.y) * kHeight == doctest::Approx(jitter.y).epsilon(0.02));
            ++checked;
        }
        CHECK(checked >= 50);
    }
}

TEST_CASE("Camera path: frame number decides the pose, frame 0 and segment starts are the presets, steps are small")
{
    CameraPathSettings orbit;
    orbit.mode = CameraPathMode::Orbit;
    const CameraPose start = CameraPath::PresetPose(2, kBoundsMin, kBoundsMax);
    const CameraPose orbit0 = CameraPath::Evaluate(orbit, 2, 0, kBoundsMin, kBoundsMax);
    CHECK(orbit0.eye.x == start.eye.x);
    CHECK(orbit0.eye.y == start.eye.y);
    CHECK(orbit0.eye.z == start.eye.z);
    CHECK(orbit0.target.x == start.target.x);
    // 한 바퀴 뒤 같은 자리, 같은 프레임 번호는 같은 값.
    const CameraPose turn = CameraPath::Evaluate(orbit, 2, orbit.periodFrames, kBoundsMin, kBoundsMax);
    CHECK(turn.eye.x == orbit0.eye.x);
    CHECK(turn.eye.z == orbit0.eye.z);
    const CameraPose a = CameraPath::Evaluate(orbit, 2, 77, kBoundsMin, kBoundsMax);
    const CameraPose b = CameraPath::Evaluate(orbit, 2, 77, kBoundsMin, kBoundsMax);
    CHECK(a.eye.x == b.eye.x);
    CHECK(a.eye.z == b.eye.z);

    CameraPathSettings presets;
    presets.mode = CameraPathMode::Presets;
    for (uint32_t segment = 0; segment < 6; ++segment)
    {
        const CameraPose pose = CameraPath::Evaluate(presets, 1, uint64_t{ segment } * presets.periodFrames, kBoundsMin, kBoundsMax);
        const CameraPose preset = CameraPath::PresetPose((1 + segment) % CameraPresets::Count(), kBoundsMin, kBoundsMax);
        CHECK(pose.eye.x == preset.eye.x);
        CHECK(pose.eye.y == preset.eye.y);
        CHECK(pose.eye.z == preset.eye.z);
        CHECK(pose.target.z == preset.target.z);
    }

    // 연속: orbit은 프레임마다 2πr/240 ≈ 1.3 cm, presets는 smoothstep이라 구간 경계에서도 끊기지 않는다 (가장 긴 구간 ≈ 21 m).
    float maxOrbitStep = 0.0f;
    float maxPresetStep = 0.0f;
    for (uint64_t frame = 1; frame < 4 * 240; ++frame)
    {
        const CameraPose o0 = CameraPath::Evaluate(orbit, 0, frame - 1, kBoundsMin, kBoundsMax);
        const CameraPose o1 = CameraPath::Evaluate(orbit, 0, frame, kBoundsMin, kBoundsMax);
        maxOrbitStep = std::max(maxOrbitStep, Math::Length(o1.eye - o0.eye));
        const CameraPose p0 = CameraPath::Evaluate(presets, 0, frame - 1, kBoundsMin, kBoundsMax);
        const CameraPose p1 = CameraPath::Evaluate(presets, 0, frame, kBoundsMin, kBoundsMax);
        maxPresetStep = std::max(maxPresetStep, Math::Length(p1.eye - p0.eye));
    }
    CHECK(maxOrbitStep < 0.014f);
    CHECK(maxOrbitStep > 0.012f);
    CHECK(maxPresetStep < 0.2f);

    // 멈춤 (M6-5): 프레임 F 뒤는 프레임 F 시점, F까지는 멈추지 않은 경로와 같다.
    CameraPathSettings held = orbit;
    held.holdFrame = 40;
    const CameraPose at40 = CameraPath::Evaluate(orbit, 0, 40, kBoundsMin, kBoundsMax);
    const CameraPose held39 = CameraPath::Evaluate(held, 0, 39, kBoundsMin, kBoundsMax);
    const CameraPose free39 = CameraPath::Evaluate(orbit, 0, 39, kBoundsMin, kBoundsMax);
    CHECK(held39.eye.x == free39.eye.x);
    CHECK(held39.eye.z == free39.eye.z);
    for (const uint64_t frame : { uint64_t{ 40 }, uint64_t{ 41 }, uint64_t{ 200 } })
    {
        const CameraPose pose = CameraPath::Evaluate(held, 0, frame, kBoundsMin, kBoundsMax);
        CHECK(pose.eye.x == at40.eye.x);
        CHECK(pose.eye.z == at40.eye.z);
    }
    // offset F + hold F: 첫 프레임부터 프레임 F 시점.
    held.frameOffset = 40;
    for (const uint64_t frame : { uint64_t{ 0 }, uint64_t{ 1 }, uint64_t{ 90 } })
    {
        const CameraPose pose = CameraPath::Evaluate(held, 0, frame, kBoundsMin, kBoundsMax);
        CHECK(pose.eye.x == at40.eye.x);
        CHECK(pose.eye.z == at40.eye.z);
    }
    CameraPathSettings shifted = orbit;
    shifted.frameOffset = 10;
    CHECK(CameraPath::Evaluate(shifted, 0, 5, kBoundsMin, kBoundsMax).eye.x == CameraPath::Evaluate(orbit, 0, 15, kBoundsMin, kBoundsMax).eye.x);
}
