// 캐스케이드 섀도우 계산 (M5-3, 결정 0038): 분할, 경계 구, 텍셀 스냅 안정화.
#include "Renderer/CascadeShadows.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
    constexpr float kPi = 3.14159265358979f;
    // Sponza 시점 프리셋과 같은 투영 (CameraPresets: 60도, near 0.1, far 100), 1920x1080.
    constexpr float kFovY = 60.0f * kPi / 180.0f;
    constexpr float kAspect = 1920.0f / 1080.0f;
    const Math::Vec3 kLight{ 0.25f, -1.0f, 0.35f }; // Main의 고정 빛 방향

    CascadeShadows::Camera MakeCamera(const Math::Vec3& eye, const Math::Vec3& target)
    {
        CascadeShadows::Camera camera;
        camera.view = Math::Mat4::LookAtLH(eye, target, Math::Vec3::UnitY());
        camera.fovY = kFovY;
        camera.aspect = kAspect;
        camera.nearZ = 0.1f;
        camera.farZ = 100.0f;
        return camera;
    }

    // 시선 깊이 d의 절두체 단면 꼭짓점 넷 (월드).
    std::vector<Math::Vec3> SliceCorners(const CascadeShadows::Camera& camera, float d)
    {
        const Math::Mat4 world = camera.view.Inverse();
        const float y = d * std::tan(0.5f * camera.fovY);
        const float x = y * camera.aspect;
        std::vector<Math::Vec3> corners;
        for (const float sx : { -1.0f, 1.0f })
        {
            for (const float sy : { -1.0f, 1.0f })
            {
                corners.push_back(world.TransformPoint({ sx * x, sy * y, d }));
            }
        }
        return corners;
    }

    double FractionalDistance(double value)
    {
        return std::fabs(value - std::round(value));
    }
}

TEST_CASE("CSM split distances blend uniform and logarithmic splits")
{
    using CascadeShadows::SplitDistance;
    CHECK(SplitDistance(0, 4, 0.1f, 40.0f, 0.75f) == 0.1f);
    CHECK(SplitDistance(4, 4, 0.1f, 40.0f, 0.75f) == 40.0f);
    // lambda 0 = 균등, 1 = 로그.
    CHECK(SplitDistance(2, 4, 0.1f, 40.0f, 0.0f) == doctest::Approx(20.05f));
    CHECK(SplitDistance(2, 4, 0.1f, 40.0f, 1.0f) == doctest::Approx(2.0f));
    float previous = 0.0f;
    for (uint32_t i = 0; i <= 4; ++i)
    {
        const float split = SplitDistance(i, 4, 0.1f, 40.0f, 0.75f);
        CHECK(split > previous);
        previous = split;
    }
}

TEST_CASE("CSM slice bounding sphere contains the slice corners")
{
    for (const float fovDegrees : { 30.0f, 60.0f, 90.0f })
    {
        for (const float aspect : { 0.5f, 1.0f, 16.0f / 9.0f, 3.0f })
        {
            for (const float sliceNear : { 0.1f, 2.0f, 15.0f })
            {
                const float sliceFar = sliceNear * 3.0f + 1.0f;
                float center = 0.0f;
                float radius = 0.0f;
                CascadeShadows::SliceBoundingSphere(fovDegrees * kPi / 180.0f, aspect, sliceNear, sliceFar, center, radius);
                const float tanHalf = std::tan(0.5f * fovDegrees * kPi / 180.0f);
                const float k = tanHalf * tanHalf * (1.0f + aspect * aspect);
                for (const float d : { sliceNear, sliceFar })
                {
                    const float dz = d - center;
                    CHECK(std::sqrt(dz * dz + d * d * k) <= radius * 1.0001f);
                }
            }
        }
    }
}

TEST_CASE("CSM cascades cover their view slices inside the border")
{
    CascadeShadows::Settings settings;
    const CascadeShadows::Camera camera = MakeCamera({ 9.0f, 1.5f, 0.3f }, { -12.0f, 2.7f, 0.3f });
    const CascadeShadows::Result result = CascadeShadows::Compute(settings, camera, kLight);
    REQUIRE(result.count == 4);
    CHECK(result.maxDistance == 40.0f);
    const float border = CascadeShadows::kBorderTexels / static_cast<float>(settings.mapSize);
    for (uint32_t i = 0; i < result.count; ++i)
    {
        const CascadeShadows::Cascade& cascade = result.cascades[i];
        for (const float d : { cascade.splitNear, 0.5f * (cascade.splitNear + cascade.splitFar), cascade.splitFar })
        {
            for (const Math::Vec3& corner : SliceCorners(camera, d))
            {
                const Math::Vec4 clip = Math::Vec4(corner, 1.0f) * cascade.viewProjection;
                // 직교 투영이라 w = 1. NDC [-1, 1]를 섀도우 uv [0, 1]로 보면 테두리 텍셀 안쪽이다.
                CHECK(clip.w == doctest::Approx(1.0f));
                const float u = clip.x * 0.5f + 0.5f;
                const float v = -clip.y * 0.5f + 0.5f;
                CHECK(u >= border * 0.99f);
                CHECK(u <= 1.0f - border * 0.99f);
                CHECK(v >= border * 0.99f);
                CHECK(v <= 1.0f - border * 0.99f);
                CHECK(clip.z >= 0.0f);
                CHECK(clip.z <= 1.0f);
            }
        }
    }
}

TEST_CASE("CSM stabilization: radius is constant and the origin moves by whole texels while the camera moves")
{
    // 카메라를 조금씩(텍셀보다 작게, 텍셀의 정수배가 아니게) 옮기고 돌린다.
    CascadeShadows::Settings settings;
    const Math::Vec3 step{ 0.0137f, 0.0021f, -0.0093f };
    const auto run = [&](bool stabilize, double& maxFraction, double& maxStepFraction, bool& radiusConstant)
    {
        settings.stabilize = stabilize;
        maxFraction = 0.0;
        maxStepFraction = 0.0;
        radiusConstant = true;
        CascadeShadows::Result previous{};
        for (int frame = 0; frame < 200; ++frame)
        {
            const float yaw = 0.002f * static_cast<float>(frame);
            const Math::Vec3 eye = Math::Vec3(9.0f, 1.5f, 0.3f) + step * static_cast<float>(frame);
            const Math::Vec3 target = eye + Math::Vec3(-std::cos(yaw), 0.05f, std::sin(yaw));
            const CascadeShadows::Result result = CascadeShadows::Compute(settings, MakeCamera(eye, target), kLight);
            for (uint32_t i = 0; i < result.count; ++i)
            {
                const CascadeShadows::Cascade& cascade = result.cascades[i];
                maxFraction = std::max({ maxFraction, FractionalDistance(cascade.originTexelX), FractionalDistance(cascade.originTexelY) });
                if (frame > 0)
                {
                    const CascadeShadows::Cascade& before = previous.cascades[i];
                    radiusConstant = radiusConstant && cascade.radius == before.radius && cascade.texelWorldSize == before.texelWorldSize;
                    maxStepFraction = std::max({ maxStepFraction, FractionalDistance(cascade.originTexelX - before.originTexelX),
                        FractionalDistance(cascade.originTexelY - before.originTexelY) });
                }
            }
            previous = result;
        }
    };

    double fraction = 0.0;
    double stepFraction = 0.0;
    bool radiusConstant = false;
    run(true, fraction, stepFraction, radiusConstant);
    INFO("stabilized: max |origin - round(origin)| = ", fraction, " texels, max step fraction = ", stepFraction);
    CHECK(radiusConstant);
    CHECK(fraction < 0.01);
    CHECK(stepFraction < 0.01);

    // 대조군: 스냅을 끄면 원점이 텍셀 사이로 움직인다 (검사가 실제로 구분한다).
    run(false, fraction, stepFraction, radiusConstant);
    INFO("unstabilized: max |origin - round(origin)| = ", fraction, " texels, max step fraction = ", stepFraction);
    CHECK(radiusConstant); // 반지름은 구 경계라 스냅과 상관없이 일정하다
    CHECK(stepFraction > 0.1);
}
