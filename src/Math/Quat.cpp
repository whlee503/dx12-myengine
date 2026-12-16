#include "Math/Quat.h"

#include <cmath>

Math::Quat Math::Quat::FromAxisAngle(const Vec3& axis, float angle)
{
    const Vec3 n = Normalize(axis);
    if (Math::LengthSquared(n) == 0.0f)
    {
        return Identity();
    }
    const float half = 0.5f * angle;
    const float s = std::sin(half);
    return {n.x * s, n.y * s, n.z * s, std::cos(half)};
}

Math::Quat Math::Quat::FromPitchYawRoll(float pitch, float yaw, float roll)
{
    const Quat qPitch = FromAxisAngle(Vec3::UnitX(), pitch);
    const Quat qYaw = FromAxisAngle(Vec3::UnitY(), yaw);
    const Quat qRoll = FromAxisAngle(Vec3::UnitZ(), roll);
    // 해밀턴 곱은 오른쪽부터 적용된다: roll -> pitch -> yaw.
    return qYaw * qPitch * qRoll;
}

Math::Mat4 Math::Quat::ToMatrix() const
{
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    // 열 벡터 규약의 회전 행렬 R의 전치. 행 i가 R의 열 i, 즉 기저 벡터 e_i를 돌린 결과다.
    return {
        {1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz), 2.0f * (xz - wy), 0.0f},
        {2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx), 0.0f},
        {2.0f * (xz + wy), 2.0f * (yz - wx), 1.0f - 2.0f * (xx + yy), 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
    };
}

Math::Quat Math::Quat::FromRotationMatrix(const Mat4& rotation)
{
    // 수식은 열 벡터 규약의 R로 쓴다. 행 벡터 규약의 행렬은 R의 전치이므로 R(i, j) = m[j][i].
    const auto r = [&rotation](int i, int j) { return rotation.m[j][i]; };

    const float r00 = r(0, 0), r11 = r(1, 1), r22 = r(2, 2);
    const float trace = r00 + r11 + r22;

    // 4w^2 = 1 + trace, 4x^2 = 1 + r00 - r11 - r22, ... 중 가장 큰 것으로 나눈다.
    // 그 값은 1 이상이라 나누기가 안정적이다. 180도 회전(trace = -1)에서 w로 나누는 것을 피한다.
    Quat q;
    if (trace >= r00 && trace >= r11 && trace >= r22)
    {
        const float s = 2.0f * std::sqrt(1.0f + trace); // 4w
        q.w = 0.25f * s;
        q.x = (r(2, 1) - r(1, 2)) / s;
        q.y = (r(0, 2) - r(2, 0)) / s;
        q.z = (r(1, 0) - r(0, 1)) / s;
    }
    else if (r00 >= r11 && r00 >= r22)
    {
        const float s = 2.0f * std::sqrt(1.0f + r00 - r11 - r22); // 4x
        q.w = (r(2, 1) - r(1, 2)) / s;
        q.x = 0.25f * s;
        q.y = (r(0, 1) + r(1, 0)) / s;
        q.z = (r(0, 2) + r(2, 0)) / s;
    }
    else if (r11 >= r22)
    {
        const float s = 2.0f * std::sqrt(1.0f + r11 - r00 - r22); // 4y
        q.w = (r(0, 2) - r(2, 0)) / s;
        q.x = (r(0, 1) + r(1, 0)) / s;
        q.y = 0.25f * s;
        q.z = (r(1, 2) + r(2, 1)) / s;
    }
    else
    {
        const float s = 2.0f * std::sqrt(1.0f + r22 - r00 - r11); // 4z
        q.w = (r(1, 0) - r(0, 1)) / s;
        q.x = (r(0, 2) + r(2, 0)) / s;
        q.y = (r(1, 2) + r(2, 1)) / s;
        q.z = 0.25f * s;
    }
    return q;
}

void Math::Quat::ToPitchYawRoll(float& pitch, float& yaw, float& roll) const
{
    // 열 벡터 규약에서 R = Ry(yaw) * Rx(pitch) * Rz(roll)를 전개하면
    //   R02 = sin(yaw) cos(pitch),  R22 = cos(yaw) cos(pitch),  R12 = -sin(pitch)
    // 이다. 필요한 성분만 쿼터니언에서 바로 구한다.
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    const float r00 = 1.0f - 2.0f * (yy + zz);
    const float r01 = 2.0f * (xy - wz);
    const float r02 = 2.0f * (xz + wy);
    const float r12 = 2.0f * (yz - wx);
    const float r20 = 2.0f * (xz - wy);
    const float r21 = 2.0f * (yz + wx);
    const float r22 = 1.0f - 2.0f * (xx + yy);

    // asin(-R12)는 |R12| -> 1에서 기울기가 무한대라 오차를 키운다. cos(pitch)를 따로 구해 atan2로 얻는다.
    const float cosPitch = std::sqrt(r02 * r02 + r22 * r22);
    pitch = std::atan2(-r12, cosPitch);
    yaw = std::atan2(r02, r22);

    // roll을 R의 작은 성분(R10, R11 = cos(pitch) * ...)에서 구하면 짐벌락 근처에서 오차가 커지고,
    // yaw와 따로 구한 오차가 서로 맞지 않는다. 대신 이미 정한 yaw를 R에서 걷어 낸
    // Ry(yaw)^T * R = Rx(pitch) * Rz(roll)의 첫 행 (cos(roll), -sin(roll), 0)에서 구한다.
    // 이 성분은 크기가 1이라 짐벌락에서도 정확하고, yaw의 오차를 roll이 그대로 보상한다.
    const float sy = std::sin(yaw);
    const float cy = std::cos(yaw);
    roll = std::atan2(sy * r21 - cy * r01, cy * r00 - sy * r20);
}

Math::Vec3 Math::Quat::RotateVector(const Vec3& v) const
{
    // q v q*를 전개한 형태: t = 2 (u x v), v' = v + w t + u x t (u = 벡터부).
    const Vec3 u{x, y, z};
    const Vec3 t = 2.0f * Cross(u, v);
    return v + w * t + Cross(u, t);
}

Math::Vec3 Math::Quat::UnrotateVector(const Vec3& v) const
{
    return Conjugate().RotateVector(v);
}

float Math::Quat::Length() const
{
    return std::sqrt(LengthSquared());
}

Math::Quat Math::Quat::Normalized() const
{
    const float lengthSq = LengthSquared();
    if (lengthSq <= 1e-30f)
    {
        return Identity();
    }
    const float inv = 1.0f / std::sqrt(lengthSq);
    return {x * inv, y * inv, z * inv, w * inv};
}

Math::Quat Math::Quat::Inverse() const
{
    const float lengthSq = LengthSquared();
    if (lengthSq <= 1e-30f)
    {
        return Identity();
    }
    const float inv = 1.0f / lengthSq;
    return {-x * inv, -y * inv, -z * inv, w * inv};
}

Math::Quat Math::Slerp(const Quat& a, const Quat& b, float t)
{
    // q와 -q는 같은 회전이다. 4차원에서 더 가까운 쪽을 골라 짧은 경로로 보간한다.
    const Quat e = Dot(a, b) < 0.0f ? -b : b;

    const float dx = a.x - e.x, dy = a.y - e.y, dz = a.z - e.z, dw = a.w - e.w;
    const float sx = a.x + e.x, sy = a.y + e.y, sz = a.z + e.z, sw = a.w + e.w;
    const float diff = std::sqrt(dx * dx + dy * dy + dz * dz + dw * dw); // 2 sin(theta / 2)
    const float sum = std::sqrt(sx * sx + sy * sy + sz * sz + sw * sw);  // 2 cos(theta / 2)
    const float theta = 2.0f * std::atan2(diff, sum);
    const float sinTheta = std::sin(theta);

    float wa = 1.0f - t;
    float wb = t;
    const bool useLinear = sinTheta < 1e-6f;
    if (!useLinear)
    {
        wa = std::sin((1.0f - t) * theta) / sinTheta;
        wb = std::sin(t * theta) / sinTheta;
    }

    const Quat r{
        wa * a.x + wb * e.x,
        wa * a.y + wb * e.y,
        wa * a.z + wb * e.z,
        wa * a.w + wb * e.w,
    };
    return useLinear ? r.Normalized() : r;
}
