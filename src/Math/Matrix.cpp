#include "Math/Matrix.h"

#include <cmath>

Math::Mat4 Math::operator*(const Mat4& a, const Mat4& b)
{
    Mat4 r;
    for (int i = 0; i < 4; ++i)
    {
        for (int j = 0; j < 4; ++j)
        {
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
        }
    }
    return r;
}

Math::Mat4 Math::Mat4::Transposed() const
{
    Mat4 r;
    for (int i = 0; i < 4; ++i)
    {
        for (int j = 0; j < 4; ++j)
        {
            r.m[i][j] = m[j][i];
        }
    }
    return r;
}

namespace
{
    // 위 두 행(0, 1)과 아래 두 행(2, 3)에서 뽑은 2x2 소행렬식.
    // s*는 행 0, 1의 열 쌍, c*는 행 2, 3의 열 쌍이다. 4x4 행렬식과 여인수를 이 12개로 만든다
    // (Laplace 전개를 두 행 단위로 묶은 형태).
    struct Minors2x2
    {
        float s0, s1, s2, s3, s4, s5;
        float c0, c1, c2, c3, c4, c5;
    };

    Minors2x2 ComputeMinors(const float (&m)[4][4])
    {
        Minors2x2 r{};
        r.s0 = m[0][0] * m[1][1] - m[1][0] * m[0][1];
        r.s1 = m[0][0] * m[1][2] - m[1][0] * m[0][2];
        r.s2 = m[0][0] * m[1][3] - m[1][0] * m[0][3];
        r.s3 = m[0][1] * m[1][2] - m[1][1] * m[0][2];
        r.s4 = m[0][1] * m[1][3] - m[1][1] * m[0][3];
        r.s5 = m[0][2] * m[1][3] - m[1][2] * m[0][3];

        r.c0 = m[2][0] * m[3][1] - m[3][0] * m[2][1];
        r.c1 = m[2][0] * m[3][2] - m[3][0] * m[2][2];
        r.c2 = m[2][0] * m[3][3] - m[3][0] * m[2][3];
        r.c3 = m[2][1] * m[3][2] - m[3][1] * m[2][2];
        r.c4 = m[2][1] * m[3][3] - m[3][1] * m[2][3];
        r.c5 = m[2][2] * m[3][3] - m[3][2] * m[2][3];
        return r;
    }

    float DeterminantFromMinors(const Minors2x2& k)
    {
        return k.s0 * k.c5 - k.s1 * k.c4 + k.s2 * k.c3 + k.s3 * k.c2 - k.s4 * k.c1 + k.s5 * k.c0;
    }
}

float Math::Mat4::Determinant() const
{
    return DeterminantFromMinors(ComputeMinors(m));
}

bool Math::Mat4::TryInverse(Mat4& out) const
{
    const Minors2x2 k = ComputeMinors(m);
    const float det = DeterminantFromMinors(k);
    if (std::fabs(det) <= 1e-30f)
    {
        return false;
    }
    const float inv = 1.0f / det;

    // 역행렬 = 여인수 행렬의 전치 / det. r[i][j] = C[j][i] / det.
    Mat4 r;
    r.m[0][0] = (m[1][1] * k.c5 - m[1][2] * k.c4 + m[1][3] * k.c3) * inv;
    r.m[0][1] = (-m[0][1] * k.c5 + m[0][2] * k.c4 - m[0][3] * k.c3) * inv;
    r.m[0][2] = (m[3][1] * k.s5 - m[3][2] * k.s4 + m[3][3] * k.s3) * inv;
    r.m[0][3] = (-m[2][1] * k.s5 + m[2][2] * k.s4 - m[2][3] * k.s3) * inv;

    r.m[1][0] = (-m[1][0] * k.c5 + m[1][2] * k.c2 - m[1][3] * k.c1) * inv;
    r.m[1][1] = (m[0][0] * k.c5 - m[0][2] * k.c2 + m[0][3] * k.c1) * inv;
    r.m[1][2] = (-m[3][0] * k.s5 + m[3][2] * k.s2 - m[3][3] * k.s1) * inv;
    r.m[1][3] = (m[2][0] * k.s5 - m[2][2] * k.s2 + m[2][3] * k.s1) * inv;

    r.m[2][0] = (m[1][0] * k.c4 - m[1][1] * k.c2 + m[1][3] * k.c0) * inv;
    r.m[2][1] = (-m[0][0] * k.c4 + m[0][1] * k.c2 - m[0][3] * k.c0) * inv;
    r.m[2][2] = (m[3][0] * k.s4 - m[3][1] * k.s2 + m[3][3] * k.s0) * inv;
    r.m[2][3] = (-m[2][0] * k.s4 + m[2][1] * k.s2 - m[2][3] * k.s0) * inv;

    r.m[3][0] = (-m[1][0] * k.c3 + m[1][1] * k.c1 - m[1][2] * k.c0) * inv;
    r.m[3][1] = (m[0][0] * k.c3 - m[0][1] * k.c1 + m[0][2] * k.c0) * inv;
    r.m[3][2] = (-m[3][0] * k.s3 + m[3][1] * k.s1 - m[3][2] * k.s0) * inv;
    r.m[3][3] = (m[2][0] * k.s3 - m[2][1] * k.s1 + m[2][2] * k.s0) * inv;

    out = r;
    return true;
}

Math::Mat4 Math::Mat4::Inverse() const
{
    Mat4 r;
    if (!TryInverse(r))
    {
        return Identity();
    }
    return r;
}

Math::Mat4 Math::Mat4::LookToLH(const Vec3& eye, const Vec3& direction, const Vec3& up)
{
    // 뷰 공간의 축(오른쪽 x, 위 y, 앞 z)을 월드에서 구한다. 뷰 행렬은 카메라 월드 행렬의 역이고,
    // 회전 부분이 직교 행렬이므로 역은 전치다. 그래서 축이 행이 아니라 열로 들어간다.
    const Vec3 zAxis = Normalize(direction);
    const Vec3 xAxis = Normalize(Cross(up, zAxis));
    const Vec3 yAxis = Cross(zAxis, xAxis);

    return {
        {xAxis.x, yAxis.x, zAxis.x, 0.0f},
        {xAxis.y, yAxis.y, zAxis.y, 0.0f},
        {xAxis.z, yAxis.z, zAxis.z, 0.0f},
        {-Dot(xAxis, eye), -Dot(yAxis, eye), -Dot(zAxis, eye), 1.0f},
    };
}

Math::Mat4 Math::Mat4::LookAtLH(const Vec3& eye, const Vec3& target, const Vec3& up)
{
    return LookToLH(eye, target - eye, up);
}

Math::Mat4 Math::Mat4::OrthographicOffCenterLH(float left, float right, float bottom, float top, float nearZ, float farZ)
{
    const float width = 1.0f / (right - left);
    const float height = 1.0f / (top - bottom);
    const float range = 1.0f / (farZ - nearZ);
    return {
        {width + width, 0.0f, 0.0f, 0.0f},
        {0.0f, height + height, 0.0f, 0.0f},
        {0.0f, 0.0f, range, 0.0f},
        {-(left + right) * width, -(top + bottom) * height, -range * nearZ, 1.0f},
    };
}

Math::Mat4 Math::Mat4::PerspectiveFovLH(float fovY, float aspect, float nearZ, float farZ)
{
    // clip.w = view.z, clip.z = view.z * range - near * range
    // 그래서 z_ndc = range * (1 - near / view.z): view.z = near에서 0, far에서 1.
    const float yScale = 1.0f / std::tan(0.5f * fovY);
    const float xScale = yScale / aspect;
    const float range = farZ / (farZ - nearZ);

    return {
        {xScale, 0.0f, 0.0f, 0.0f},
        {0.0f, yScale, 0.0f, 0.0f},
        {0.0f, 0.0f, range, 1.0f},
        {0.0f, 0.0f, -range * nearZ, 0.0f},
    };
}
