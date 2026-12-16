#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"

namespace Math
{
    // 회전 쿼터니언. (x, y, z)가 벡터부, w가 스칼라부다. 단위 쿼터니언 q는 v' = q v q*로 벡터를 돌린다.
    //
    // 곱 규약은 해밀턴 곱이다: a * b는 "b를 먼저, 그다음 a"를 적용한다 (교과서, UE FQuat과 같다).
    // 행렬은 행 벡터 규약이라 순서가 반대다: (a * b).ToMatrix() == b.ToMatrix() * a.ToMatrix().
    // DirectXMath의 XMQuaternionMultiply(Q1, Q2)는 Q2 * Q1(해밀턴)을 돌려주므로, 이 라이브러리의
    // a * b는 XMQuaternionMultiply(b, a)와 같다. 근거: docs/decisions/0005-math-conventions.md
    struct Quat
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float w = 1.0f;

        constexpr Quat() = default;
        constexpr Quat(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}

        static constexpr Quat Identity() { return {0.0f, 0.0f, 0.0f, 1.0f}; }

        // axis 둘레로 angle(라디안)만큼 회전. axis는 내부에서 정규화한다. 길이가 0이면 항등 회전.
        // 왼손 좌표계에서 양의 각은 축 끝에서 원점을 볼 때 시계 방향이다 (Y축 +90도: +Z -> +X).
        static Quat FromAxisAngle(const Vec3& axis, float angle);

        // DirectXMath XMQuaternionRotationRollPitchYaw와 같은 순서: roll(Z) -> pitch(X) -> yaw(Y).
        // 즉 FromAxisAngle(Y, yaw) * FromAxisAngle(X, pitch) * FromAxisAngle(Z, roll).
        static Quat FromPitchYawRoll(float pitch, float yaw, float roll);

        // 회전 행렬(행 벡터 규약, 위 3x3만 읽는다)에서 쿼터니언을 만든다. 스케일이 없는 직교 행렬이어야 한다.
        // 대각합과 대각 성분 중 가장 큰 것을 골라 나누는 값이 0에 가까워지는 것을 피한다 (Shepperd 방법).
        static Quat FromRotationMatrix(const Mat4& rotation);

        // 행 벡터 규약의 회전 행렬. v * ToMatrix() == RotateVector(v).
        Mat4 ToMatrix() const;

        // FromPitchYawRoll의 역. 결과 범위: pitch [-pi/2, pi/2], yaw, roll [-pi, pi].
        // 짐벌락(pitch = ±90도)에서는 yaw와 roll이 하나로 묶여 값이 유일하지 않다. 이때도 돌려준 세 각으로
        // 다시 만든 회전은 원래 회전과 같다 (yaw를 먼저 정한 뒤 roll을 나머지 회전에서 구한다).
        void ToPitchYawRoll(float& pitch, float& yaw, float& roll) const;

        // 단위 쿼터니언을 가정한다.
        Vec3 RotateVector(const Vec3& v) const;
        // 역회전. 단위 쿼터니언을 가정한다.
        Vec3 UnrotateVector(const Vec3& v) const;

        constexpr Quat Conjugate() const { return {-x, -y, -z, w}; }
        // 길이가 0이면 항등 쿼터니언을 돌려준다.
        Quat Inverse() const;
        // 길이가 0에 가까우면(제곱이 1e-30 이하) 항등 쿼터니언을 돌려준다.
        Quat Normalized() const;

        float Length() const;
        constexpr float LengthSquared() const { return x * x + y * y + z * z + w * w; }
    };

    constexpr Quat operator*(const Quat& a, const Quat& b)
    {
        return {
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
        };
    }

    constexpr Quat operator-(const Quat& q) { return {-q.x, -q.y, -q.z, -q.w}; }

    constexpr float Dot(const Quat& a, const Quat& b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    }

    // 구면 선형 보간. 두 단위 쿼터니언 사이의 짧은 경로를 따른다 (Dot < 0이면 b의 부호를 뒤집는다).
    // 두 쿼터니언 사이 각은 2 * atan2(|a - b|, |a + b|)로 구한다. acos(Dot)보다 거의 평행한 경우에 정확하다.
    // 각이 아주 작으면(sin < 1e-6) 정규화한 선형 보간으로 대신한다.
    Quat Slerp(const Quat& a, const Quat& b, float t);
}
