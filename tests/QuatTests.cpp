// 쿼터니언을 DirectXMath와 대조한다.
//
// 규약 차이: 이 라이브러리의 a * b(해밀턴 곱, b 먼저 적용)는 XMQuaternionMultiply(b, a)와 같다.
// 대조할 때 인자 순서를 명시적으로 바꾼다.

#include "MathTestUtil.h"

#include <array>

using namespace DirectX;
using namespace MathTest;

namespace
{
    // double 정밀도 기준 slerp. 거의 평행한 경우 DirectXMath는 선형 보간으로 바꾸므로,
    // 정확도는 이 기준과 비교한다.
    Math::Quat ReferenceSlerp(const Math::Quat& a, const Math::Quat& b, double t)
    {
        double ax = a.x, ay = a.y, az = a.z, aw = a.w;
        double bx = b.x, by = b.y, bz = b.z, bw = b.w;
        if (ax * bx + ay * by + az * bz + aw * bw < 0.0)
        {
            bx = -bx; by = -by; bz = -bz; bw = -bw;
        }
        const double diff = std::sqrt((ax - bx) * (ax - bx) + (ay - by) * (ay - by) + (az - bz) * (az - bz) + (aw - bw) * (aw - bw));
        const double sum = std::sqrt((ax + bx) * (ax + bx) + (ay + by) * (ay + by) + (az + bz) * (az + bz) + (aw + bw) * (aw + bw));
        const double theta = 2.0 * std::atan2(diff, sum);
        double wa = 1.0 - t;
        double wb = t;
        if (theta > 1e-12)
        {
            wa = std::sin((1.0 - t) * theta) / std::sin(theta);
            wb = std::sin(t * theta) / std::sin(theta);
        }
        return {
            float(wa * ax + wb * bx),
            float(wa * ay + wb * by),
            float(wa * az + wb * bz),
            float(wa * aw + wb * bw),
        };
    }

    Math::Quat XMSlerp(const Math::Quat& a, const Math::Quat& b, float t)
    {
        return QuatFromXM(XMQuaternionSlerp(ToXM(a), ToXM(b), t));
    }
}

TEST_CASE("Quat axis-angle multiply normalize inverse vs DirectXMath")
{
    Random rng;
    MaxError axisAngleErr("Quat FromAxisAngle", TolChained);
    MaxError mulErr("Quat a * b == XMQuaternionMultiply(b, a)", TolBasic);
    MaxError composeErr("(a * b).Rotate(v) == a.Rotate(b.Rotate(v))", TolChained);
    MaxError normErr("Quat Normalized", TolBasic);
    MaxError conjErr("Quat Conjugate", 0.0);
    MaxError invErr("Quat Inverse", TolBasic);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Vec3 axis = rng.UnitVec3();
        const float angle = rng.Uniform(-2.0f * Math::Pi, 2.0f * Math::Pi);
        axisAngleErr.Add(Err(Math::Quat::FromAxisAngle(axis, angle), QuatFromXM(XMQuaternionRotationAxis(ToXM(axis), angle))));

        const Math::Quat a = rng.UnitQuat();
        const Math::Quat b = rng.UnitQuat();
        mulErr.Add(Err(a * b, QuatFromXM(XMQuaternionMultiply(ToXM(b), ToXM(a)))));

        const Math::Vec3 v = rng.Vec3(-1.0f, 1.0f);
        composeErr.Add(Err((a * b).RotateVector(v), a.RotateVector(b.RotateVector(v))));

        // 단위가 아닌 쿼터니언
        const Math::Quat n{rng.Uniform(-3.0f, 3.0f), rng.Uniform(-3.0f, 3.0f), rng.Uniform(-3.0f, 3.0f), rng.Uniform(-3.0f, 3.0f)};
        if (n.LengthSquared() > 1e-2f)
        {
            normErr.Add(Err(n.Normalized(), QuatFromXM(XMQuaternionNormalize(ToXM(n)))));
            invErr.Add(Err(n.Inverse(), QuatFromXM(XMQuaternionInverse(ToXM(n)))));
        }
        conjErr.Add(Err(n.Conjugate(), QuatFromXM(XMQuaternionConjugate(ToXM(n)))));
    }
    axisAngleErr.Check();
    mulErr.Check();
    composeErr.Check();
    normErr.Check();
    conjErr.Check();
    invErr.Check();
}

TEST_CASE("Quat left-handed Y 90deg maps +Z to +X")
{
    const Math::Quat q = Math::Quat::FromAxisAngle(Math::Vec3::UnitY(), Math::HalfPi);
    const Math::Vec3 v = q.RotateVector(Math::Vec3::UnitZ());
    CHECK(Err(v, Math::Vec3::UnitX()) <= TolBasic);
    // 같은 결과를 DirectXMath의 회전 행렬도 낸다.
    CHECK(Err(v, Vec3FromXM(XMVector3TransformNormal(ToXM(Math::Vec3::UnitZ()), XMMatrixRotationY(Math::HalfPi)))) <= TolBasic);
}

TEST_CASE("Quat rotate and matrix conversion vs DirectXMath")
{
    Random rng;
    MaxError rotateErr("Quat RotateVector (DirectXMath는 q v q^-1 곱 두 번)", TolChained);
    MaxError unrotateErr("Quat UnrotateVector(RotateVector(v)) == v", TolChained);
    MaxError toMatrixErr("Quat ToMatrix", TolBasic);
    MaxError matrixRotateErr("v * q.ToMatrix() == q.RotateVector(v)", TolChained);
    MaxError matrixOrderErr("(a * b).ToMatrix() == b.ToMatrix() * a.ToMatrix()", TolChained);
    MaxError fromMatrixErr("Quat FromRotationMatrix (부호 무시)", TolBasic);
    MaxError roundTripErr("FromRotationMatrix(q.ToMatrix()) == ±q", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Quat q = rng.UnitQuat();
        const Math::Quat p = rng.UnitQuat();
        const Math::Vec3 v = rng.Vec3(-1.0f, 1.0f);

        rotateErr.Add(Err(q.RotateVector(v), Vec3FromXM(XMVector3Rotate(ToXM(v), ToXM(q)))));
        unrotateErr.Add(Err(q.UnrotateVector(q.RotateVector(v)), v));

        const Math::Mat4 m = q.ToMatrix();
        toMatrixErr.Add(Err(m, Mat4FromXM(XMMatrixRotationQuaternion(ToXM(q)))));
        matrixRotateErr.Add(Err(m.TransformVector(v), q.RotateVector(v)));
        matrixOrderErr.Add(Err((q * p).ToMatrix(), p.ToMatrix() * q.ToMatrix()));

        const Math::Mat4 xmMatrix = Mat4FromXM(XMMatrixRotationQuaternion(ToXM(q)));
        fromMatrixErr.Add(RotationErr(Math::Quat::FromRotationMatrix(xmMatrix), QuatFromXM(XMQuaternionRotationMatrix(ToXM(xmMatrix)))));
        roundTripErr.Add(RotationErr(Math::Quat::FromRotationMatrix(m), q));
    }
    rotateErr.Check();
    unrotateErr.Check();
    toMatrixErr.Check();
    matrixRotateErr.Check();
    matrixOrderErr.Check();
    fromMatrixErr.Check();
    roundTripErr.Check();
}

TEST_CASE("Quat edge 180deg rotation")
{
    Random rng;
    MaxError rotateErr("180도: RotateVector vs DirectXMath", TolChained);
    MaxError axisErr("180도: 축은 그대로, 수직 성분은 반대", TolChained);
    MaxError matrixErr("180도: ToMatrix vs DirectXMath", TolBasic);
    MaxError fromMatrixErr("180도 근처: FromRotationMatrix(XM 행렬) == ±q", TolChained);
    MaxError xmFromMatrixErr("180도 근처: FromRotationMatrix vs DirectXMath (부호 무시)", TolBasic);

    // 180도에서 행렬의 대각합은 -1이고 w = 0이다. w로 나누는 공식은 여기서 무너진다.
    const std::array<float, 5> offsets = {0.0f, 1e-6f, 1e-4f, 1e-2f, -1e-3f};
    for (int i = 0; i < SampleCount / 10; ++i)
    {
        const Math::Vec3 axis = rng.UnitVec3();
        for (const float offset : offsets)
        {
            const float angle = Math::Pi + offset;
            const Math::Quat q = Math::Quat::FromAxisAngle(axis, angle);
            const Math::Vec3 v = rng.Vec3(-1.0f, 1.0f);

            if (offset == 0.0f)
            {
                rotateErr.Add(Err(q.RotateVector(v), Vec3FromXM(XMVector3Rotate(ToXM(v), ToXM(q)))));
                matrixErr.Add(Err(q.ToMatrix(), Mat4FromXM(XMMatrixRotationQuaternion(ToXM(q)))));

                // v = 평행 성분 + 수직 성분. 180도 회전은 평행 성분을 두고 수직 성분을 뒤집는다.
                const Math::Vec3 parallel = axis * Math::Dot(v, axis);
                const Math::Vec3 expected = parallel - (v - parallel);
                axisErr.Add(Err(q.RotateVector(v), expected));
            }

            const Math::Mat4 m = Mat4FromXM(XMMatrixRotationAxis(ToXM(axis), angle));
            fromMatrixErr.Add(RotationErr(Math::Quat::FromRotationMatrix(m), q));
            xmFromMatrixErr.Add(RotationErr(Math::Quat::FromRotationMatrix(m), QuatFromXM(XMQuaternionRotationMatrix(ToXM(m)))));
        }
    }
    rotateErr.Check();
    axisErr.Check();
    matrixErr.Check();
    fromMatrixErr.Check();
    xmFromMatrixErr.Check();
}

TEST_CASE("Quat slerp vs DirectXMath and double reference")
{
    Random rng;
    MaxError xmErr("Slerp vs DirectXMath", TolChained);
    MaxError refErr("Slerp vs double 기준", TolChained);
    MaxError endpointErr("Slerp t=0, t=1 끝점", TolBasic);

    for (int i = 0; i < SampleCount; ++i)
    {
        const Math::Quat a = rng.UnitQuat();
        const Math::Quat b = rng.UnitQuat();
        const float t = rng.Uniform(0.0f, 1.0f);
        const Math::Quat s = Math::Slerp(a, b, t);
        xmErr.Add(Err(s, XMSlerp(a, b, t)));
        refErr.Add(Err(s, ReferenceSlerp(a, b, t)));

        endpointErr.Add(Err(Math::Slerp(a, b, 0.0f), a));
        endpointErr.Add(RotationErr(Math::Slerp(a, b, 1.0f), b));
    }
    xmErr.Check();
    refErr.Check();
    endpointErr.Check();
}

TEST_CASE("Quat edge slerp nearly parallel or opposite")
{
    Random rng;
    MaxError parallelRefErr("거의 평행: Slerp vs double 기준", TolBasic);
    MaxError parallelXmErr("거의 평행: Slerp vs DirectXMath", TolChained);
    MaxError oppositeRefErr("거의 반대(-b): Slerp vs double 기준", TolBasic);
    MaxError oppositeXmErr("거의 반대(-b): Slerp vs DirectXMath", TolChained);
    MaxError unitErr("거의 평행/반대: |Slerp| == 1", TolBasic);
    MaxError exactOppositeErr("정확히 반대(b = -a): 같은 회전", TolBasic);

    // 두 쿼터니언 사이 회전각. DirectXMath는 cos > 1 - 1e-5 (약 0.0045 rad)부터 선형 보간으로 바꾼다.
    const std::array<float, 7> angles = {1e-1f, 1e-2f, 4e-3f, 1e-3f, 1e-4f, 1e-6f, 0.0f};
    for (int i = 0; i < SampleCount / 10; ++i)
    {
        const Math::Quat a = rng.UnitQuat();
        const Math::Vec3 axis = rng.UnitVec3();
        const float t = rng.Uniform(0.0f, 1.0f);
        for (const float angle : angles)
        {
            const Math::Quat b = (Math::Quat::FromAxisAngle(axis, angle) * a).Normalized();

            const Math::Quat s = Math::Slerp(a, b, t);
            parallelRefErr.Add(Err(s, ReferenceSlerp(a, b, t)));
            parallelXmErr.Add(Err(s, XMSlerp(a, b, t)));
            unitErr.Add(Err(double(s.Length()), 1.0));

            // -b는 b와 같은 회전이다. 짧은 경로를 고르면 결과가 위와 같아야 한다.
            const Math::Quat o = Math::Slerp(a, -b, t);
            oppositeRefErr.Add(Err(o, ReferenceSlerp(a, -b, t)));
            oppositeXmErr.Add(Err(o, XMSlerp(a, -b, t)));
            unitErr.Add(Err(double(o.Length()), 1.0));
        }

        exactOppositeErr.Add(RotationErr(Math::Slerp(a, -a, t), a));
    }
    parallelRefErr.Check();
    parallelXmErr.Check();
    oppositeRefErr.Check();
    oppositeXmErr.Check();
    unitErr.Check();
    exactOppositeErr.Check();
}

TEST_CASE("Quat pitch yaw roll vs DirectXMath and round trip")
{
    Random rng;
    MaxError fromErr("FromPitchYawRoll vs XMQuaternionRotationRollPitchYaw", TolChained);
    MaxError roundTripErr("ToPitchYawRoll -> FromPitchYawRoll == ±q", TolChained);
    MaxError angleErr("ToPitchYawRoll 각 (짐벌락 아님)", TolChained);

    for (int i = 0; i < SampleCount; ++i)
    {
        const float pitch = rng.Uniform(-0.49f * Math::Pi, 0.49f * Math::Pi);
        const float yaw = rng.Angle();
        const float roll = rng.Angle();

        const Math::Quat q = Math::Quat::FromPitchYawRoll(pitch, yaw, roll);
        fromErr.Add(Err(q, QuatFromXM(XMQuaternionRotationRollPitchYaw(pitch, yaw, roll))));

        float p2 = 0.0f, y2 = 0.0f, r2 = 0.0f;
        q.ToPitchYawRoll(p2, y2, r2);
        roundTripErr.Add(RotationErr(Math::Quat::FromPitchYawRoll(p2, y2, r2), q));
        // pitch가 ±0.49 pi 안이면 각이 유일하다. 단, ±pi 근처의 yaw, roll은 2 pi 차이가 날 수 있다.
        const auto angleDiff = [](float a, float b) {
            const double d = std::remainder(double(a) - double(b), 2.0 * 3.14159265358979323846);
            return std::fabs(d);
        };
        angleErr.Add(std::max({angleDiff(p2, pitch), angleDiff(y2, yaw), angleDiff(r2, roll)}));
    }
    fromErr.Check();
    roundTripErr.Check();
    angleErr.Check();
}

TEST_CASE("Quat edge pitch yaw roll near gimbal lock")
{
    Random rng;
    MaxError fromErr("짐벌락 근처: FromPitchYawRoll vs DirectXMath", TolChained);
    MaxError roundTripErr("짐벌락 근처: 왕복 회전 == ±q", TolChained);
    MaxError pitchErr("짐벌락 근처: pitch 복원", TolChained);

    // pitch = ±90도에서 yaw와 roll이 같은 축(월드 Y와 겹친 로컬 Z)을 돌린다.
    const std::array<float, 8> pitchesDeg = {90.0f, -90.0f, 89.999f, -89.999f, 89.99f, 89.9f, 89.0f, -89.9f};
    for (int i = 0; i < SampleCount / 10; ++i)
    {
        const float yaw = rng.Angle();
        const float roll = rng.Angle();
        for (const float deg : pitchesDeg)
        {
            const float pitch = Math::ToRadians(deg);
            const Math::Quat q = Math::Quat::FromPitchYawRoll(pitch, yaw, roll);
            fromErr.Add(Err(q, QuatFromXM(XMQuaternionRotationRollPitchYaw(pitch, yaw, roll))));

            float p2 = 0.0f, y2 = 0.0f, r2 = 0.0f;
            q.ToPitchYawRoll(p2, y2, r2);
            roundTripErr.Add(RotationErr(Math::Quat::FromPitchYawRoll(p2, y2, r2), q));
            pitchErr.Add(std::fabs(double(p2) - double(pitch)));
        }
    }
    fromErr.Check();
    roundTripErr.Check();
    pitchErr.Check();
}

namespace
{
    // 비교용: 흔히 쓰는 단순 추출. pitch = asin(-R12), yaw와 roll을 각각 R의 성분 두 개에서 구한다.
    // 이 라이브러리의 ToPitchYawRoll이 왜 다른 방법을 쓰는지 보이기 위한 것이다.
    void NaiveToPitchYawRoll(const Math::Quat& q, float& pitch, float& yaw, float& roll)
    {
        const float r02 = 2.0f * (q.x * q.z + q.w * q.y);
        const float r22 = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
        const float r12 = 2.0f * (q.y * q.z - q.w * q.x);
        const float r10 = 2.0f * (q.x * q.y + q.w * q.z);
        const float r11 = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
        pitch = std::asin(std::clamp(-r12, -1.0f, 1.0f));
        yaw = std::atan2(r02, r22);
        roll = std::atan2(r10, r11);
    }
}

TEST_CASE("Quat design evidence naive alternatives")
{
    // 설계 근거 측정(결정 0005). 비교 대상은 허용 오차로 판정하지 않고 관측값만 남긴다 (tol 1).
    // 이 라이브러리 쪽은 위 테스트들이 허용 오차로 판정한다.
    Random rng;
    const std::array<float, 4> pitchesDeg = {90.0f, 89.999f, 89.99f, 89.9f};
    for (const float deg : pitchesDeg)
    {
        MaxError ours("짐벌락 " + std::to_string(deg) + "도: 이 라이브러리 왕복 회전 오차", TolChained);
        MaxError naive("짐벌락 " + std::to_string(deg) + "도: 단순 추출(asin, roll 따로) 왕복 회전 오차 (참고)", 1.0);
        for (int i = 0; i < SampleCount / 10; ++i)
        {
            const Math::Quat q = Math::Quat::FromPitchYawRoll(Math::ToRadians(deg), rng.Angle(), rng.Angle());
            float p = 0.0f, y = 0.0f, r = 0.0f;
            q.ToPitchYawRoll(p, y, r);
            ours.Add(RotationErr(Math::Quat::FromPitchYawRoll(p, y, r), q));
            NaiveToPitchYawRoll(q, p, y, r);
            naive.Add(RotationErr(Math::Quat::FromPitchYawRoll(p, y, r), q));
        }
        ours.Check();
        naive.Check();
    }

    // 거의 평행한 slerp: DirectXMath(acos 대신 atan2, cos > 1 - 1e-5에서 선형 보간)와 이 라이브러리를
    // double 기준과 비교한다.
    const std::array<float, 4> angles = {1e-2f, 4e-3f, 1e-3f, 1e-4f};
    for (const float angle : angles)
    {
        MaxError ours("slerp 각 " + std::to_string(angle) + ": 이 라이브러리 vs double 기준", TolBasic);
        MaxError xm("slerp 각 " + std::to_string(angle) + ": DirectXMath vs double 기준 (참고)", 1.0);
        for (int i = 0; i < SampleCount / 10; ++i)
        {
            const Math::Quat a = rng.UnitQuat();
            const Math::Quat b = (Math::Quat::FromAxisAngle(rng.UnitVec3(), angle) * a).Normalized();
            const float t = rng.Uniform(0.0f, 1.0f);
            const Math::Quat ref = ReferenceSlerp(a, b, t);
            ours.Add(Err(Math::Slerp(a, b, t), ref));
            xm.Add(Err(XMSlerp(a, b, t), ref));
        }
        ours.Check();
        xm.Check();
    }
}
