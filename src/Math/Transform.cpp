#include "Math/Transform.h"

Math::Vec3 Math::Transform::TransformPoint(const Vec3& p) const
{
    return rotation.RotateVector(p * scale) + translation;
}

Math::Vec3 Math::Transform::TransformVector(const Vec3& v) const
{
    return rotation.RotateVector(v * scale);
}

Math::Vec3 Math::Transform::InverseTransformPoint(const Vec3& p) const
{
    return rotation.UnrotateVector(p - translation) / scale;
}

Math::Vec3 Math::Transform::InverseTransformVector(const Vec3& v) const
{
    return rotation.UnrotateVector(v) / scale;
}

Math::Mat4 Math::Transform::ToMatrix() const
{
    // Scaling(s) * R * Translation(t)를 곱하지 않고 바로 채운다. 회전 행렬의 행 i에 s_i를 곱한 것과 같다.
    Mat4 r = rotation.ToMatrix();
    const float s[3] = {scale.x, scale.y, scale.z};
    for (int i = 0; i < 3; ++i)
    {
        r.m[i][0] *= s[i];
        r.m[i][1] *= s[i];
        r.m[i][2] *= s[i];
    }
    r.m[3][0] = translation.x;
    r.m[3][1] = translation.y;
    r.m[3][2] = translation.z;
    return r;
}

Math::Transform Math::Transform::FromMatrix(const Mat4& m)
{
    Transform t;
    t.translation = {m.m[3][0], m.m[3][1], m.m[3][2]};
    const Vec3 rows[3] = {
        {m.m[0][0], m.m[0][1], m.m[0][2]},
        {m.m[1][0], m.m[1][1], m.m[1][2]},
        {m.m[2][0], m.m[2][1], m.m[2][2]},
    };
    Vec3 s{Length(rows[0]), Length(rows[1]), Length(rows[2])};
    if (s.x <= 0.0f || s.y <= 0.0f || s.z <= 0.0f)
    {
        t.scale = s;
        return t;
    }
    if (Dot(Cross(rows[0], rows[1]), rows[2]) < 0.0f)
        s.x = -s.x;
    Mat4 r;
    const float inv[3] = {1.0f / s.x, 1.0f / s.y, 1.0f / s.z};
    for (int i = 0; i < 3; ++i)
    {
        for (int c = 0; c < 3; ++c)
        {
            r.m[i][c] = m.m[i][c] * inv[i];
        }
    }
    t.rotation = Quat::FromRotationMatrix(r).Normalized();
    t.scale = s;
    return t;
}

Math::Mat4 Math::Transform::ToInverseMatrix() const
{
    // (S R T)^-1 = T^-1 R^T S^-1. R^T의 열 j에 1/s_j를 곱하고, 마지막 행은 -t를 R^T S^-1로 보낸 것이다.
    const Mat4 rt = rotation.ToMatrix().Transposed();
    const float inv[3] = {1.0f / scale.x, 1.0f / scale.y, 1.0f / scale.z};

    Mat4 r;
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < 3; ++j)
        {
            r.m[i][j] = rt.m[i][j] * inv[j];
        }
        r.m[i][3] = 0.0f;
    }
    const Vec3 t = InverseTransformPoint(Vec3::Zero());
    r.m[3][0] = t.x;
    r.m[3][1] = t.y;
    r.m[3][2] = t.z;
    r.m[3][3] = 1.0f;
    return r;
}

Math::Transform Math::Transform::Inverse() const
{
    // p = R^-1(p' - t) / s. 스케일이 균등하면 R^-1과 1/s의 순서를 바꿀 수 있어 TRS 꼴이 된다:
    //   스케일 1/s, 회전 R^-1, 평행 이동 R^-1(-t) / s
    const Quat invRotation = rotation.Conjugate();
    const Vec3 invScale = Vec3::One() / scale;
    const Vec3 invTranslation = invRotation.RotateVector(-translation) * invScale;
    return {invRotation, invTranslation, invScale};
}

Math::Transform Math::operator*(const Transform& a, const Transform& b)
{
    // p'' = Rb(Sb (Ra(Sa p) + ta)) + tb
    //     = Rb Sb Ra Sa p + Rb(Sb ta) + tb
    // Sb가 균등이면 Sb Ra = Ra Sb라서 (Rb Ra)(Sb Sa) p + ... 꼴의 TRS가 된다.
    Transform r;
    r.rotation = b.rotation * a.rotation;
    r.scale = a.scale * b.scale;
    r.translation = b.rotation.RotateVector(a.translation * b.scale) + b.translation;
    return r;
}
