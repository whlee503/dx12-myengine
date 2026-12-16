// 벡터와 4x4 행렬을 DirectXMath와 대조한다.

#include "MathTestUtil.h"

using namespace DirectX;
using namespace MathTest;

TEST_CASE("Vec3 basic ops vs DirectXMath")
{
    Random rng;
    MaxError dotErr("Vec3 Dot", TolBasic);
    MaxError crossErr("Vec3 Cross", TolBasic);
    MaxError normErr("Vec3 Normalize", TolBasic);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Vec3 a = rng.Vec3(-1.0f, 1.0f);
        const Math::Vec3 b = rng.Vec3(-1.0f, 1.0f);

        dotErr.Add(Err(Math::Dot(a, b), XMVectorGetX(XMVector3Dot(ToXM(a), ToXM(b)))));
        crossErr.Add(Err(Math::Cross(a, b), Vec3FromXM(XMVector3Cross(ToXM(a), ToXM(b)))));
        if (Math::LengthSquared(a) > 1e-4f)
        {
            normErr.Add(Err(Math::Normalize(a), Vec3FromXM(XMVector3Normalize(ToXM(a)))));
        }
    }
    dotErr.Check();
    crossErr.Check();
    normErr.Check();

    // 영벡터 정규화는 영벡터를 돌려준다 (NaN이 아니다).
    const Math::Vec3 zero = Math::Normalize(Math::Vec3::Zero());
    CHECK(zero.x == 0.0f);
    CHECK(zero.y == 0.0f);
    CHECK(zero.z == 0.0f);
}

TEST_CASE("Vec3 Cross X Y is Z")
{
    const Math::Vec3 z = Math::Cross(Math::Vec3::UnitX(), Math::Vec3::UnitY());
    CHECK(z.x == 0.0f);
    CHECK(z.y == 0.0f);
    CHECK(z.z == 1.0f);
}

namespace
{
    Math::Mat4 RandomMatrix(Random& rng, float lo, float hi)
    {
        Math::Mat4 m;
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                m.m[i][j] = rng.Uniform(lo, hi);
            }
        }
        return m;
    }
}

TEST_CASE("Mat4 multiply transpose transform vs DirectXMath")
{
    Random rng;
    MaxError mulErr("Mat4 * Mat4", TolBasic);
    MaxError transposeErr("Mat4 Transposed", 0.0);
    MaxError vecErr("Vec4 * Mat4", TolBasic);
    MaxError pointErr("Mat4 TransformPoint", TolBasic);
    MaxError vectorErr("Mat4 TransformVector", TolBasic);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Mat4 a = RandomMatrix(rng, -1.0f, 1.0f);
        const Math::Mat4 b = RandomMatrix(rng, -1.0f, 1.0f);
        const Math::Vec4 v{rng.Uniform(-1.0f, 1.0f), rng.Uniform(-1.0f, 1.0f), rng.Uniform(-1.0f, 1.0f), rng.Uniform(-1.0f, 1.0f)};

        // 두 쪽 모두 행 벡터 규약이라 곱 순서를 그대로 쓴다.
        mulErr.Add(ScaledErr(a * b, Mat4FromXM(XMMatrixMultiply(ToXM(a), ToXM(b)))));
        transposeErr.Add(Err(a.Transposed(), Mat4FromXM(XMMatrixTranspose(ToXM(a)))));
        vecErr.Add(Err(v * a, Vec4FromXM(XMVector4Transform(ToXM(v), ToXM(a)))));

        const Math::Vec3 p = v.Xyz();
        // XMVector3TransformCoord는 w로 나누므로, 아핀 행렬(마지막 열 0, 0, 0, 1)에서 비교한다.
        Math::Mat4 affine = a;
        affine.m[0][3] = affine.m[1][3] = affine.m[2][3] = 0.0f;
        affine.m[3][3] = 1.0f;
        pointErr.Add(Err(affine.TransformPoint(p), Vec3FromXM(XMVector3TransformCoord(ToXM(p), ToXM(affine)))));
        vectorErr.Add(Err(a.TransformVector(p), Vec3FromXM(XMVector3TransformNormal(ToXM(p), ToXM(a)))));
    }
    mulErr.Check();
    transposeErr.Check();
    vecErr.Check();
    pointErr.Check();
    vectorErr.Check();
}

TEST_CASE("Mat4 determinant inverse vs DirectXMath")
{
    Random rng;
    MaxError detErr("Mat4 Determinant (Hadamard 상한으로 나눔)", TolBasic);
    MaxError invErr("Mat4 Inverse", TolChained);
    MaxError identityErr("M * M^-1 - I", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        // 대각 우세 행렬: 조건수가 작아(대략 10 이하) 역행렬 오차를 float 정밀도로 비교할 수 있다.
        Math::Mat4 m = RandomMatrix(rng, -1.0f, 1.0f);
        for (int k = 0; k < 4; ++k)
        {
            m.m[k][k] += (m.m[k][k] >= 0.0f ? 4.0f : -4.0f);
        }

        // 행렬식은 항끼리 상쇄되면 상대 오차가 커진다. 행 길이의 곱(Hadamard 상한)으로 나눠 잰다.
        double hadamard = 1.0;
        for (int r = 0; r < 4; ++r)
        {
            const Math::Vec4 row = m.Row(r);
            hadamard *= std::sqrt(double(Math::Dot(row, row)));
        }
        const double det = m.Determinant();
        const double xmDet = XMVectorGetX(XMMatrixDeterminant(ToXM(m)));
        detErr.Add(std::fabs(det - xmDet) / hadamard);

        Math::Mat4 inv;
        REQUIRE(m.TryInverse(inv));
        XMVECTOR xmDetV;
        const Math::Mat4 xmInv = Mat4FromXM(XMMatrixInverse(&xmDetV, ToXM(m)));
        invErr.Add(ScaledErr(inv, xmInv));
        identityErr.Add(Err(m * inv, Math::Mat4::Identity()));
    }
    detErr.Check();
    invErr.Check();
    identityErr.Check();
}

TEST_CASE("Mat4 singular has no inverse")
{
    // 세 번째 행이 첫 두 행의 합이다 (rank 3).
    const Math::Mat4 singular{
        {1.0f, 2.0f, 3.0f, 0.0f},
        {4.0f, 5.0f, 6.0f, 0.0f},
        {5.0f, 7.0f, 9.0f, 0.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    };
    Math::Mat4 out = Math::Mat4::Translation({7.0f, 7.0f, 7.0f});
    CHECK_FALSE(singular.TryInverse(out));
    // 실패하면 out을 바꾸지 않는다.
    CHECK(out.m[3][0] == 7.0f);
    CHECK(Err(singular.Inverse(), Math::Mat4::Identity()) == 0.0);
}
