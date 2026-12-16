// RT 반사 디노이즈의 식 (M6-5, 결정 0047): 앞 카메라 위치, 반사 속 가상 위치 reprojection, history 텍셀 좌표, 누적 비중, history 버리기.
#include "App/CameraPresets.h"
#include "Renderer/DenoiseMath.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <string>

namespace
{
    constexpr uint32_t kWidth = 1920;
    constexpr uint32_t kHeight = 1080;
    constexpr float kAspect = static_cast<float>(kWidth) / static_cast<float>(kHeight);

    Math::Mat4 ViewProjection(const Math::Vec3& eye, const Math::Vec3& target, bool reversedZ)
    {
        return CameraPresets::ViewProjection(CameraPresets::SetupLookAt(eye, target, kAspect), reversedZ);
    }

    TemporalMath::Float2 Project(const Math::Vec3& p, const Math::Mat4& viewProjection)
    {
        return TemporalMath::ClipToUv(Math::Vec4(p, 1.0f) * viewProjection);
    }

    float Magnitude(const Math::Vec3& v)
    {
        return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    }

    // 높이 0의 바닥(위를 향함)에서 카메라 → 물체 거울상 선이 바닥을 지나는 점 (반사가 보이는 표면 점).
    Math::Vec3 FloorReflectionPoint(const Math::Vec3& camera, const Math::Vec3& object)
    {
        const Math::Vec3 image{ object.x, -object.y, object.z };
        const float t = camera.y / (camera.y - image.y);
        return camera + (image - camera) * t;
    }
}

TEST_CASE("Camera position from a view-projection matrix (standard and reversed-Z)")
{
    const Math::Vec3 eyes[] = { { 0.0f, 1.6f, 0.0f }, { -9.5f, 2.2f, 3.1f }, { 12.0f, 7.5f, -6.0f } };
    for (const bool reversedZ : { false, true })
    {
        for (const Math::Vec3& eye : eyes)
        {
            const Math::Mat4 vp = ViewProjection(eye, Math::Vec3{ 1.0f, 1.0f, 0.5f }, reversedZ);
            const Math::Vec3 camera = DenoiseMath::CameraPositionFromViewProjection(vp);
            CHECK(camera.x == doctest::Approx(eye.x).epsilon(1e-4));
            CHECK(camera.y == doctest::Approx(eye.y).epsilon(1e-4));
            CHECK(camera.z == doctest::Approx(eye.z).epsilon(1e-4));
        }
    }
}

TEST_CASE("Virtual position reprojects a floor reflection to where the previous camera saw it; the surface point does not")
{
    // 바닥 거울에 비친 물체 Q. 지금 카메라는 표면 점 S에서 Q의 반사를 본다 (hit 거리 = |S − Q|).
    // 앞 카메라는 같은 반사를 다른 표면 점 S'에서 보았다. 가상 위치(Q의 거울상)를 앞 행렬로 투영하면 S'의 uv다.
    const Math::Vec3 object{ 2.0f, 3.0f, 6.0f };
    const Math::Vec3 target{ 2.0f, 0.0f, 6.0f };
    const Math::Vec3 previousEye{ -1.0f, 1.7f, -2.0f };
    const Math::Vec3 currentEye{ -0.6f, 1.8f, -1.7f }; // 한 프레임에 약 0.5 m (빠른 이동)
    const Math::Mat4 previous = ViewProjection(previousEye, target, false);
    const Math::Mat4 current = ViewProjection(currentEye, target, false);

    const Math::Vec3 surface = FloorReflectionPoint(currentEye, object);
    CHECK(surface.y == doctest::Approx(0.0f).epsilon(1e-6));
    const float hitDistance = Magnitude(object - surface);
    const Math::Vec3 virtualPosition = DenoiseMath::VirtualPosition(surface, currentEye, hitDistance);
    // 가상 위치 = 거울상.
    CHECK(virtualPosition.x == doctest::Approx(object.x).epsilon(1e-4));
    CHECK(virtualPosition.y == doctest::Approx(-object.y).epsilon(1e-4));
    CHECK(virtualPosition.z == doctest::Approx(object.z).epsilon(1e-4));

    const TemporalMath::Float2 expected = Project(FloorReflectionPoint(previousEye, object), previous);
    const TemporalMath::Float2 byVirtual = Project(virtualPosition, previous);
    const TemporalMath::Float2 bySurface = Project(surface, previous);
    CHECK(std::abs(byVirtual.x - expected.x) * kWidth < 0.01f);
    CHECK(std::abs(byVirtual.y - expected.y) * kHeight < 0.01f);
    // 표면 모션 벡터는 이 반사를 수 픽셀 넘게 다른 곳에서 읽는다 (반사의 시차: 끌림의 원인).
    const float surfaceErrorPixels = std::hypot((bySurface.x - expected.x) * kWidth, (bySurface.y - expected.y) * kHeight);
    CHECK(surfaceErrorPixels > 5.0f);
    // 정지 카메라면 두 방법 모두 지금 uv 그대로다.
    const TemporalMath::Float2 now = Project(surface, current);
    const TemporalMath::Float2 stillVirtual = Project(virtualPosition, current);
    CHECK(std::abs(stillVirtual.x - now.x) * kWidth < 0.01f);
    CHECK(std::abs(stillVirtual.y - now.y) * kHeight < 0.01f);
}

TEST_CASE("History texel position: a still camera lands exactly on its own texel at full and half resolution")
{
    for (const uint32_t shift : { 0u, 1u })
    {
        for (const uint32_t texel : { 0u, 1u, 7u, 479u })
        {
            const uint32_t pixel = texel << shift; // CSRtReflections가 쏜 화면 픽셀
            const TemporalMath::Float2 uv{ (static_cast<float>(pixel) + 0.5f) / kWidth, (static_cast<float>(pixel) + 0.5f) / kHeight };
            const TemporalMath::Float2 position = DenoiseMath::HistoryTexelPosition(uv, kWidth, kHeight, shift);
            CHECK(position.x == doctest::Approx(static_cast<float>(texel)).epsilon(1e-5));
            CHECK(position.y == doctest::Approx(static_cast<float>(texel)).epsilon(1e-5));
        }
    }
    // 절반 해상도에서 화면 한 픽셀 이동은 history 반 텍셀이다.
    const TemporalMath::Float2 moved = DenoiseMath::HistoryTexelPosition({ 11.5f / kWidth, 10.5f / kHeight }, kWidth, kHeight, 1);
    CHECK(moved.x == doctest::Approx(5.5f));
    CHECK(moved.y == doctest::Approx(5.0f));
}

TEST_CASE("Accumulation alpha averages the first N frames, then is an exponential average of weight 1/N")
{
    // 같은 값을 반복해 넣는 대신 0과 1을 번갈아 넣으면 처음 n프레임은 평균과 같다.
    float history = 0.0f;
    float length = 0.0f;
    double sum = 0.0;
    for (int frame = 1; frame <= 16; ++frame)
    {
        const float value = static_cast<float>(frame % 2);
        length += 1.0f;
        const float alpha = DenoiseMath::AccumulationAlpha(length, 16);
        history += (value - history) * alpha;
        sum += value;
        CHECK(history == doctest::Approx(sum / frame).epsilon(1e-5));
    }
    CHECK(DenoiseMath::AccumulationAlpha(1.0f, 16) == 1.0f);   // history 없음: 지금 값 그대로
    CHECK(DenoiseMath::AccumulationAlpha(40.0f, 16) == doctest::Approx(1.0f / 16.0f));
    CHECK(DenoiseMath::AccumulationAlpha(3.0f, 0) == 1.0f);    // 0은 1프레임 (누적 없음)
    CHECK(DenoiseMath::AccumulationAlpha(0.0f, 8) == 1.0f);    // 길이 0은 1로 본다
}

TEST_CASE("History reset reasons: created, not written, camera cut, settings changed")
{
    using DenoiseMath::ResetReason;
    CHECK(DenoiseMath::HistoryResetReason(false, true, false, false) == ResetReason::Created);
    CHECK(DenoiseMath::HistoryResetReason(true, false, false, false) == ResetReason::NotWritten);
    CHECK(DenoiseMath::HistoryResetReason(true, true, true, false) == ResetReason::CameraCut);
    CHECK(DenoiseMath::HistoryResetReason(true, true, false, true) == ResetReason::SettingsChanged);
    CHECK(DenoiseMath::HistoryResetReason(true, true, false, false) == ResetReason::None);
    // 먼저 걸리는 이유를 남긴다 (새로 만들었으면 다른 이유는 보지 않는다).
    CHECK(DenoiseMath::HistoryResetReason(false, false, true, true) == ResetReason::Created);
    CHECK(std::string(DenoiseMath::ResetReasonName(ResetReason::CameraCut)) == "camera cut");
}
