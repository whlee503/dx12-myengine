// 카메라 행렬(look-at, 원근 투영)을 DirectXMath와 대조하고 규약(왼손, 깊이 [0,1])을 확인한다.

#include "MathTestUtil.h"

using namespace DirectX;
using namespace MathTest;

TEST_CASE("Camera LookAtLH vs DirectXMath")
{
    Random rng;
    MaxError lookAtErr("LookAtLH vs XMMatrixLookAtLH", TolChained);
    MaxError eyeErr("LookAtLH: eye는 뷰 공간 원점, target은 +Z 위", TolChained);

    const Math::Vec3 up = Math::Vec3::UnitY();
    int samples = 0;
    while (samples < SampleCount)
    {
        const Math::Vec3 eye = rng.Vec3(-100.0f, 100.0f);
        const Math::Vec3 target = rng.Vec3(-100.0f, 100.0f);
        const Math::Vec3 dir = target - eye;
        // 시선이 up과 거의 평행하면 오른쪽 축이 정의되지 않는다 (두 구현 모두). 제외한다.
        if (Math::Length(dir) < 1.0f || std::fabs(Math::Dot(Math::Normalize(dir), up)) > 0.99f)
        {
            continue;
        }
        ++samples;

        const Math::Mat4 view = Math::Mat4::LookAtLH(eye, target, up);
        lookAtErr.Add(ScaledErr(view, Mat4FromXM(XMMatrixLookAtLH(ToXM(eye), ToXM(target), ToXM(up)))));

        const Math::Vec3 eyeView = view.TransformPoint(eye);
        const Math::Vec3 targetView = view.TransformPoint(target);
        // 뷰 변환은 회전한 점과 -dot(axis, eye)를 더한다. 두 항 모두 크기가 |eye|, |target| 정도라 그 크기로 나눈다.
        const double terms = Math::Length(eye) + Math::Length(target);
        eyeErr.Add(ScaledErr(eyeView, Math::Vec3::Zero(), terms));
        eyeErr.Add(ScaledErr(targetView, Math::Vec3(0.0f, 0.0f, Math::Length(dir)), terms));
    }
    lookAtErr.Check();
    eyeErr.Check();
}

TEST_CASE("Camera PerspectiveFovLH vs DirectXMath")
{
    Random rng;
    MaxError projErr("PerspectiveFovLH vs XMMatrixPerspectiveFovLH", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        const float fovY = Math::ToRadians(rng.Uniform(20.0f, 120.0f));
        const float aspect = rng.Uniform(0.5f, 3.0f);
        const float nearZ = rng.Uniform(0.01f, 1.0f);
        const float farZ = rng.Uniform(10.0f, 10000.0f);
        const Math::Mat4 proj = Math::Mat4::PerspectiveFovLH(fovY, aspect, nearZ, farZ);
        projErr.Add(Err(proj, Mat4FromXM(XMMatrixPerspectiveFovLH(fovY, aspect, nearZ, farZ))));
    }
    projErr.Check();
}

TEST_CASE("Camera OrthographicOffCenterLH vs DirectXMath")
{
    Random rng;
    MaxError orthoErr("OrthographicOffCenterLH vs XMMatrixOrthographicOffCenterLH", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        const float left = rng.Uniform(-100.0f, 50.0f);
        const float right = left + rng.Uniform(0.5f, 100.0f);
        const float bottom = rng.Uniform(-100.0f, 50.0f);
        const float top = bottom + rng.Uniform(0.5f, 100.0f);
        const float nearZ = rng.Uniform(-100.0f, 10.0f);
        const float farZ = nearZ + rng.Uniform(1.0f, 200.0f);
        const Math::Mat4 proj = Math::Mat4::OrthographicOffCenterLH(left, right, bottom, top, nearZ, farZ);
        orthoErr.Add(Err(proj, Mat4FromXM(XMMatrixOrthographicOffCenterLH(left, right, bottom, top, nearZ, farZ))));
    }
    orthoErr.Check();
}

TEST_CASE("Camera conventions left-handed depth 0 to 1")
{
    const float nearZ = 0.1f;
    const float farZ = 1000.0f;
    // 원점에서 +Z를 보는 카메라. 왼손 좌표계에서 오른쪽은 +X, 위는 +Y다.
    const Math::Mat4 view = Math::Mat4::LookAtLH(Math::Vec3::Zero(), Math::Vec3::UnitZ(), Math::Vec3::UnitY());
    const Math::Mat4 proj = Math::Mat4::PerspectiveFovLH(Math::ToRadians(90.0f), 16.0f / 9.0f, nearZ, farZ);
    const Math::Mat4 viewProj = view * proj;

    const auto toNdc = [&viewProj](const Math::Vec3& p) {
        const Math::Vec4 clip = Math::Vec4(p, 1.0f) * viewProj;
        return Math::Vec3(clip.x / clip.w, clip.y / clip.w, clip.z / clip.w);
    };

    // 깊이: near 평면이 0, far 평면이 1.
    CHECK(Err(double(toNdc({0.0f, 0.0f, nearZ}).z), 0.0) <= TolBasic);
    CHECK(Err(double(toNdc({0.0f, 0.0f, farZ}).z), 1.0) <= TolBasic);
    // 중간 깊이는 0과 1 사이이고 거리에 따라 커진다.
    const float zMid = toNdc({0.0f, 0.0f, 10.0f}).z;
    CHECK(zMid > 0.0f);
    CHECK(zMid < 1.0f);

    // 화면 방향: 오른쪽(+X)은 NDC x > 0, 위(+Y)는 NDC y > 0.
    CHECK(toNdc({1.0f, 0.0f, 5.0f}).x > 0.0f);
    CHECK(toNdc({0.0f, 1.0f, 5.0f}).y > 0.0f);

    // 카메라 뒤(-Z)의 점은 clip w < 0이다 (클리핑 대상).
    CHECK((Math::Vec4(0.0f, 0.0f, -5.0f, 1.0f) * viewProj).w < 0.0f);

    // 90도 시야각: 시야 경계(y = z)는 NDC y = 1.
    CHECK(Err(double(toNdc({0.0f, 5.0f, 5.0f}).y), 1.0) <= TolBasic);
}
