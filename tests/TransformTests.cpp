// TRS 트랜스폼을 DirectXMath 행렬과 대조한다.

#include "MathTestUtil.h"

using namespace DirectX;
using namespace MathTest;

namespace
{
    XMMATRIX XMMatrixFromTRS(const Math::Transform& t)
    {
        // 행 벡터 규약: 스케일 -> 회전 -> 평행 이동
        return XMMatrixScaling(t.scale.x, t.scale.y, t.scale.z) *
               XMMatrixRotationQuaternion(ToXM(t.rotation)) *
               XMMatrixTranslation(t.translation.x, t.translation.y, t.translation.z);
    }

    Math::Transform RandomTransform(Random& rng, bool uniformScale)
    {
        Math::Transform t;
        t.rotation = rng.UnitQuat();
        t.translation = rng.Vec3(-100.0f, 100.0f);
        if (uniformScale)
        {
            const float s = rng.Scale(0.2f, 5.0f).x;
            t.scale = Math::Vec3(s);
        }
        else
        {
            t.scale = rng.Scale(0.2f, 5.0f);
        }
        return t;
    }
}

TEST_CASE("Transform matrix and point vs DirectXMath")
{
    Random rng;
    MaxError matrixErr("Transform ToMatrix", TolBasic);
    // 쿼터니언 회전 대 행렬 곱: 알고리즘이 다르다.
    MaxError pointErr("Transform TransformPoint (중간 항 크기로 나눔)", TolChained);
    MaxError vectorErr("Transform TransformVector (중간 항 크기로 나눔)", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Transform t = RandomTransform(rng, false);
        const Math::Vec3 p = rng.Vec3(-10.0f, 10.0f);
        const XMMATRIX xm = XMMatrixFromTRS(t);

        // 중간 항: 스케일한 점 |s||p|, 평행 이동 |t|
        const double scaled = MaxAbs(t.scale) * Math::Length(p);
        const double terms = scaled + MaxAbs(t.translation);

        matrixErr.Add(ScaledErr(t.ToMatrix(), Mat4FromXM(xm)));
        pointErr.Add(ScaledErr(t.TransformPoint(p), Vec3FromXM(XMVector3TransformCoord(ToXM(p), xm)), terms));
        vectorErr.Add(ScaledErr(t.TransformVector(p), Vec3FromXM(XMVector3TransformNormal(ToXM(p), xm)), scaled));
    }
    matrixErr.Check();
    pointErr.Check();
    vectorErr.Check();
}

TEST_CASE("Transform edge non-uniform scale inverse")
{
    Random rng;
    MaxError inverseMatrixErr("비균등: ToInverseMatrix vs XMMatrixInverse", TolChained);
    MaxError inversePointErr("비균등: InverseTransformPoint(TransformPoint(p)) == p", TolChained);
    MaxError inverseVectorErr("비균등: InverseTransformVector(TransformVector(v)) == v", TolChained);
    MaxError identityErr("비균등: ToMatrix * ToInverseMatrix == I", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Transform t = RandomTransform(rng, false);
        const Math::Vec3 p = rng.Vec3(-10.0f, 10.0f);

        XMVECTOR det;
        const Math::Mat4 xmInv = Mat4FromXM(XMMatrixInverse(&det, XMMatrixFromTRS(t)));
        inverseMatrixErr.Add(ScaledErr(t.ToInverseMatrix(), xmInv));

        // 왕복의 중간 값은 크기가 |s||p| + |t|이고, 역변환에서 가장 작은 스케일로 나뉜다.
        // 그래서 p에 남는 오차는 (|s||p| + |t|) / min|s| 에 비례한다.
        const double minScale = std::min({std::fabs(t.scale.x), std::fabs(t.scale.y), std::fabs(t.scale.z)});
        const double scaled = MaxAbs(t.scale) * Math::Length(p);
        inversePointErr.Add(ScaledErr(t.InverseTransformPoint(t.TransformPoint(p)), p, (scaled + MaxAbs(t.translation)) / minScale));
        inverseVectorErr.Add(ScaledErr(t.InverseTransformVector(t.TransformVector(p)), p, scaled / minScale));

        // 곱의 각 성분은 M의 성분과 M^-1의 성분을 곱해 더한다. 오차는 두 크기의 곱에 비례한다.
        const Math::Mat4 m = t.ToMatrix();
        const Math::Mat4 inv = t.ToInverseMatrix();
        identityErr.Add(ScaledErr(m * inv, Math::Mat4::Identity(), MaxAbs(m) * MaxAbs(inv)));
    }
    inverseMatrixErr.Check();
    inversePointErr.Check();
    inverseVectorErr.Check();
    identityErr.Check();
}

TEST_CASE("Transform uniform scale Inverse is exact TRS")
{
    Random rng;
    MaxError inverseErr("균등: Inverse().ToMatrix() vs XMMatrixInverse", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Transform t = RandomTransform(rng, true);
        XMVECTOR det;
        const Math::Mat4 xmInv = Mat4FromXM(XMMatrixInverse(&det, XMMatrixFromTRS(t)));
        inverseErr.Add(ScaledErr(t.Inverse().ToMatrix(), xmInv));
    }
    inverseErr.Check();
}

TEST_CASE("Transform limit non-uniform Inverse is not TRS")
{
    // 문서화한 한계를 고정한다. 이 테스트가 실패하면(오차가 작아지면) 문서의 설명이 틀린 것이다.
    const Math::Transform t{Math::Quat::FromAxisAngle(Math::Vec3::UnitZ(), Math::ToRadians(45.0f)), {1.0f, 2.0f, 3.0f}, {1.0f, 3.0f, 1.0f}};
    XMVECTOR det;
    const Math::Mat4 exact = Mat4FromXM(XMMatrixInverse(&det, XMMatrixFromTRS(t)));
    CHECK(ScaledErr(t.Inverse().ToMatrix(), exact) > 0.1);
    // 정확한 역은 행렬과 점 함수로 얻는다.
    CHECK(ScaledErr(t.ToInverseMatrix(), exact) <= TolChained);
}

TEST_CASE("Transform compose vs matrix product")
{
    Random rng;
    MaxError composeErr("a(비균등) * b(균등) vs Ma * Mb", TolChained);
    MaxError pointErr("(a * b).TransformPoint(p) == b.TransformPoint(a.TransformPoint(p))", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Transform a = RandomTransform(rng, false);
        const Math::Transform b = RandomTransform(rng, true);
        const Math::Vec3 p = rng.Vec3(-10.0f, 10.0f);

        const Math::Mat4 xm = Mat4FromXM(XMMatrixMultiply(XMMatrixFromTRS(a), XMMatrixFromTRS(b)));
        composeErr.Add(ScaledErr((a * b).ToMatrix(), xm));
        // 중간 항: a를 적용한 점의 크기 |sa||p| + |ta|에 b의 스케일을 곱하고 b의 평행 이동을 더한 것
        const double afterA = MaxAbs(a.scale) * Math::Length(p) + MaxAbs(a.translation);
        const double terms = MaxAbs(b.scale) * afterA + MaxAbs(b.translation);
        pointErr.Add(ScaledErr((a * b).TransformPoint(p), b.TransformPoint(a.TransformPoint(p)), terms));
    }
    composeErr.Check();
    pointErr.Check();

    // b가 비균등 스케일이고 a에 회전이 있으면 전단이 생겨 TRS 합성이 맞지 않는다 (문서화한 한계).
    const Math::Transform rotated{Math::Quat::FromAxisAngle(Math::Vec3::UnitZ(), Math::ToRadians(45.0f)), Math::Vec3::Zero()};
    const Math::Transform stretched{Math::Quat::Identity(), Math::Vec3::Zero(), {1.0f, 3.0f, 1.0f}};
    const Math::Mat4 exact = rotated.ToMatrix() * stretched.ToMatrix();
    CHECK(ScaledErr((rotated * stretched).ToMatrix(), exact) > 0.1);
}

TEST_CASE("Transform FromMatrix round trip and vs XMMatrixDecompose")
{
    Random rng;
    // 행 길이(sqrt), 정규화, 쿼터니언 추출로 여러 단계다.
    MaxError roundTripErr("FromMatrix(M).ToMatrix() == M (음수 스케일 포함)", TolChained);
    MaxError scaleErr("FromMatrix scale vs XMMatrixDecompose (양수 스케일)", TolChained);
    MaxError rotationErr("FromMatrix rotation vs XMMatrixDecompose (양수 스케일)", TolChained);
    MaxError translationErr("FromMatrix translation", TolBasic);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Transform t = RandomTransform(rng, false);
        const Math::Mat4 m = t.ToMatrix();
        const Math::Transform back = Math::Transform::FromMatrix(m);
        roundTripErr.Add(ScaledErr(back.ToMatrix(), m, MaxAbs(t.scale) + MaxAbs(t.translation)));
        translationErr.Add(Err(back.translation, t.translation));

        Math::Transform positive = t;
        positive.scale = {std::fabs(t.scale.x), std::fabs(t.scale.y), std::fabs(t.scale.z)};
        XMVECTOR xs = XMVectorZero(), xr = XMVectorZero(), xt = XMVectorZero();
        REQUIRE(XMMatrixDecompose(&xs, &xr, &xt, ToXM(positive.ToMatrix())));
        const Math::Transform p = Math::Transform::FromMatrix(positive.ToMatrix());
        scaleErr.Add(Err(p.scale, Vec3FromXM(xs)));
        rotationErr.Add(RotationErr(p.rotation, QuatFromXM(xr)));
    }
    roundTripErr.Check();
    scaleErr.Check();
    rotationErr.Check();
    translationErr.Check();

    // 행렬식이 음수면 scale.x가 음수다.
    const Math::Transform mirrored{Math::Quat::FromAxisAngle(Math::Vec3::UnitY(), 0.5f), {1, 2, 3}, {2.0f, -1.0f, 1.0f}};
    const Math::Transform back = Math::Transform::FromMatrix(mirrored.ToMatrix());
    CHECK(back.scale.x < 0.0f);
    CHECK(ScaledErr(back.ToMatrix(), mirrored.ToMatrix()) <= TolChained);
}
