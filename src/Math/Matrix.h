#pragma once

#include "Math/Vector.h"

namespace Math
{
    // 4x4 행렬. 행 벡터 규약(v' = v * M)과 행 우선 배치(m[행][열])를 쓴다.
    // - 평행 이동은 마지막 행 m[3][0..2]에 있다.
    // - A * B는 "A를 먼저, 그다음 B"를 적용한다. 예: world * view * projection.
    // - 메모리 배치는 DirectXMath의 XMFLOAT4X4와 같다.
    // - HLSL에는 전치하지 않고 그대로 올린다. 셰이더는 행 우선 패킹(DXC -Zpr)으로
    //   컴파일하고 mul(v, M)으로 곱한다. 근거: docs/decisions/0005-math-conventions.md
    struct Mat4
    {
        float m[4][4] = {
            {1.0f, 0.0f, 0.0f, 0.0f},
            {0.0f, 1.0f, 0.0f, 0.0f},
            {0.0f, 0.0f, 1.0f, 0.0f},
            {0.0f, 0.0f, 0.0f, 1.0f},
        };

        constexpr Mat4() = default;
        constexpr Mat4(const Vec4& row0, const Vec4& row1, const Vec4& row2, const Vec4& row3)
            : m{
                  {row0.x, row0.y, row0.z, row0.w},
                  {row1.x, row1.y, row1.z, row1.w},
                  {row2.x, row2.y, row2.z, row2.w},
                  {row3.x, row3.y, row3.z, row3.w},
              }
        {
        }

        static constexpr Mat4 Identity() { return Mat4{}; }

        static constexpr Mat4 Translation(const Vec3& t)
        {
            return {
                {1.0f, 0.0f, 0.0f, 0.0f},
                {0.0f, 1.0f, 0.0f, 0.0f},
                {0.0f, 0.0f, 1.0f, 0.0f},
                {t.x, t.y, t.z, 1.0f},
            };
        }

        static constexpr Mat4 Scaling(const Vec3& s)
        {
            return {
                {s.x, 0.0f, 0.0f, 0.0f},
                {0.0f, s.y, 0.0f, 0.0f},
                {0.0f, 0.0f, s.z, 0.0f},
                {0.0f, 0.0f, 0.0f, 1.0f},
            };
        }

        // 왼손 좌표계 뷰 행렬. 카메라가 eye에서 target을 본다. 뷰 공간에서 카메라는 +Z를 본다.
        // eye와 target이 같거나 시선이 up과 평행하면 결과가 정의되지 않는다.
        static Mat4 LookAtLH(const Vec3& eye, const Vec3& target, const Vec3& up);
        static Mat4 LookToLH(const Vec3& eye, const Vec3& direction, const Vec3& up);

        // 왼손 좌표계 원근 투영. 뷰 공간 z가 nearZ이면 깊이 0, farZ이면 깊이 1이 된다.
        // fovY는 세로 시야각(라디안), aspect는 너비/높이.
        static Mat4 PerspectiveFovLH(float fovY, float aspect, float nearZ, float farZ);
        // 직교 투영 (왼손, 깊이 [0, 1], nearZ → 0). DirectXMath XMMatrixOrthographicOffCenterLH와 같다 (섀도우맵, M5-3).
        static Mat4 OrthographicOffCenterLH(float left, float right, float bottom, float top, float nearZ, float farZ);

        constexpr Vec4 Row(int i) const { return {m[i][0], m[i][1], m[i][2], m[i][3]}; }

        Mat4 Transposed() const;
        float Determinant() const;

        // 일반 4x4 역행렬 (여인수 전개). 행렬식의 절댓값이 1e-30 이하이면 false를 돌려주고 out을 바꾸지 않는다.
        bool TryInverse(Mat4& out) const;
        // 역행렬이 없으면 단위 행렬을 돌려준다.
        Mat4 Inverse() const;

        // v * M에서 w=1로 놓는다. 결과의 w는 버린다 (아핀 행렬용).
        constexpr Vec3 TransformPoint(const Vec3& p) const
        {
            return {
                p.x * m[0][0] + p.y * m[1][0] + p.z * m[2][0] + m[3][0],
                p.x * m[0][1] + p.y * m[1][1] + p.z * m[2][1] + m[3][1],
                p.x * m[0][2] + p.y * m[1][2] + p.z * m[2][2] + m[3][2],
            };
        }

        // v * M에서 w=0으로 놓는다. 평행 이동을 무시한다.
        constexpr Vec3 TransformVector(const Vec3& v) const
        {
            return {
                v.x * m[0][0] + v.y * m[1][0] + v.z * m[2][0],
                v.x * m[0][1] + v.y * m[1][1] + v.z * m[2][1],
                v.x * m[0][2] + v.y * m[1][2] + v.z * m[2][2],
            };
        }
    };

    constexpr Vec4 operator*(const Vec4& v, const Mat4& a)
    {
        return {
            v.x * a.m[0][0] + v.y * a.m[1][0] + v.z * a.m[2][0] + v.w * a.m[3][0],
            v.x * a.m[0][1] + v.y * a.m[1][1] + v.z * a.m[2][1] + v.w * a.m[3][1],
            v.x * a.m[0][2] + v.y * a.m[1][2] + v.z * a.m[2][2] + v.w * a.m[3][2],
            v.x * a.m[0][3] + v.y * a.m[1][3] + v.z * a.m[2][3] + v.w * a.m[3][3],
        };
    }

    Mat4 operator*(const Mat4& a, const Mat4& b);
}
