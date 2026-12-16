// 포즈 블렌딩과 보폭 측정 (src/Anim/AnimBlend, M10-4, 결정 0078).
// - BlendPoses: 끝점, 이동·스케일 선형, 회전 짧은 경로 (q와 -q는 같은 회전), t = 0.5에서 nlerp = slerp (대칭).
// - Mannequiny(있으면): run 클립의 모델 공간 보폭이 게임의 상수 Game::AnimConstants::kRunStrideModel과 0.5 % 안에서 같다 (기준은 에셋 자체,
//   측정 방법은 MeasureStride: 발 관절 ball.l/r이 최저점 + 2 cm 안에 있는 동안 뒤로 가는 평균 속도 × 클립 길이).
//   모델의 앞이 엔진 좌표 -Z라는 것(게임의 CharacterWorld가 yaw에 π를 더하는 근거)과 run·idle이 제자리 클립이라는 것도 본다.
#include "Anim/AnimBlend.h"
#include "Asset/GltfLoader.h"
#include "Game/CharacterAnim.h"
#include "Math/Quat.h"

#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <vector>

namespace
{
    double AngleBetween(const Math::Quat& a, const Math::Quat& b)
    {
        const double d = std::min(1.0, std::fabs(static_cast<double>(Math::Dot(a, b))));
        return 2.0 * std::acos(d);
    }
}

TEST_CASE("Anim blend: end points, linear translation and scale, shortest rotation path")
{
    const Math::Quat r0 = Math::Quat::FromAxisAngle(Math::Vec3::UnitY(), 0.2f);
    const Math::Quat r1 = Math::Quat::FromAxisAngle(Math::Vec3(1.0f, 0.0f, 0.0f), 1.3f);
    const std::vector<Math::Transform> a = { Math::Transform(r0, { 1.0f, 2.0f, 3.0f }, { 1.0f, 1.0f, 1.0f }) };
    const std::vector<Math::Transform> b = { Math::Transform(r1, { 3.0f, 2.0f, -1.0f }, { 1.0f, 1.2f, 1.0f }) };
    std::vector<Math::Transform> out(1);

    Anim::BlendPoses(a, b, 0.0f, out);
    CHECK(AngleBetween(out[0].rotation, r0) < 1e-6);
    Anim::BlendPoses(a, b, 1.0f, out);
    CHECK(AngleBetween(out[0].rotation, r1) < 1e-3);
    Anim::BlendPoses(a, b, 0.25f, out);
    CHECK(out[0].translation.x == doctest::Approx(1.5f));
    CHECK(out[0].translation.z == doctest::Approx(2.0f));
    CHECK(out[0].scale.y == doctest::Approx(1.05f));

    // t = 0.5에서 nlerp와 slerp는 같은 회전이다 (두 쿼터니언의 합 방향).
    std::vector<Math::Transform> slerp(1);
    Anim::BlendPoses(a, b, 0.5f, out, Anim::RotationLerp::Nlerp);
    Anim::BlendPoses(a, b, 0.5f, slerp, Anim::RotationLerp::Slerp);
    CHECK(AngleBetween(out[0].rotation, slerp[0].rotation) < 1e-5);

    // 짧은 경로: b를 -q로 써도 결과 회전이 같다.
    std::vector<Math::Transform> negated = b;
    negated[0].rotation = -negated[0].rotation;
    std::vector<Math::Transform> other(1);
    Anim::BlendPoses(a, b, 0.3f, out);
    Anim::BlendPoses(a, negated, 0.3f, other);
    CHECK(AngleBetween(out[0].rotation, other[0].rotation) < 1e-5);
}

TEST_CASE("Anim stride: Mannequiny run stride matches the game constant (skipped without assets/external/Mannequiny)")
{
    const std::filesystem::path path = std::filesystem::path(MYENGINE_SOURCE_DIR) / "assets/external/Mannequiny/mannequiny-0.3.0.glb";
    if (!std::filesystem::exists(path))
    {
        MESSAGE("Mannequiny가 없어 건너뛴다: tools/fetch-mannequiny.ps1");
        return;
    }
    Asset::Scene scene;
    Asset::GltfLoadStats stats;
    std::string error;
    REQUIRE_MESSAGE(Asset::LoadGltfFile(path, {}, scene, stats, error), error);
    Anim::Skeleton skeleton;
    REQUIRE_MESSAGE(Anim::BuildSkeleton(scene, 0, skeleton, error), error);
    const Anim::Clip* run = nullptr;
    const Anim::Clip* idle = nullptr;
    const Anim::Clip* takeoff = nullptr;
    std::vector<Anim::Clip> clips;
    clips.reserve(scene.animations.size());
    for (const Asset::Animation& a : scene.animations)
    {
        clips.push_back(Anim::BuildClip(scene, a, skeleton));
    }
    for (const Anim::Clip& c : clips)
    {
        run = c.name == "run" ? &c : run;
        idle = c.name == "idle" ? &c : idle;
        takeoff = c.name == "air_jump_anticipation" ? &c : takeoff;
    }
    REQUIRE(run != nullptr);
    REQUIRE(idle != nullptr);
    const int32_t ballL = Anim::FindJoint(skeleton, "ball.l");
    const int32_t ballR = Anim::FindJoint(skeleton, "ball.r");
    REQUIRE(ballL >= 0);
    REQUIRE(ballR >= 0);

    const Anim::StrideSettings settings{ { static_cast<uint32_t>(ballL), static_cast<uint32_t>(ballR) }, 1.0f, 600, 0.02f };
    const Anim::StrideInfo stride = Anim::MeasureStride(skeleton, *run, settings);
    CHECK(stride.cycleSeconds == doctest::Approx(0.6f).epsilon(1e-3));
    CHECK(stride.strideLength == doctest::Approx(Game::AnimConstants::kRunStrideModel).epsilon(0.005));
    // 게임 world의 보폭은 모델 보폭 × 메시 배율 (결정 0079).
    CHECK(Game::AnimConstants::kRunStride == doctest::Approx(stride.strideLength * Game::AnimConstants::kMeshScale).epsilon(0.005));
    // 모델의 앞은 엔진 좌표 -Z (접지한 발이 +Z로 간다).
    CHECK(stride.forwardSign == -1.0f);
    // 제자리 클립: 루트 관절의 첫 키와 마지막 키가 1 mm 안.
    CHECK(stride.rootDrift < 1e-3f);
    CHECK(Anim::MeasureStride(skeleton, *idle, settings).rootDrift < 1e-3f);
    // 상태 머신의 도약 시간은 도약 클립 길이다.
    REQUIRE(takeoff != nullptr);
    CHECK(Game::AnimConstants::kTakeoffSeconds == doctest::Approx(takeoff->Duration()).epsilon(1e-3));
}
