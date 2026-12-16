#pragma once

// glTF(오른손, +Y 위, +Z 앞) → 엔진(왼손, +Y 위, +Z 앞) 변환. 같은 물리 공간을 다른 손잡이 좌표로 적는 기저 변환이다.
// S = diag(1, 1, -1)이라 하면, 점과 방향은 p' = p * S, 행렬은 M' = S * M * S다 (S의 역은 S).
// 규약 설명: SceneData.h 머리말, 테스트: tests/AssetCoordinateTests.cpp

#include "Math/Matrix.h"
#include "Math/Quat.h"
#include "Math/Vector.h"

namespace Asset
{
    constexpr Math::Vec3 ToEnginePoint(float x, float y, float z) { return {x, y, -z}; }
    constexpr Math::Vec3 ToEnginePoint(const Math::Vec3& p) { return {p.x, p.y, -p.z}; }

    // 탄젠트 (x, y, z, w). xyz는 방향이라 Z를 뒤집고, w는 부호를 뒤집는다.
    // 근거: cross(S n, S t) = det(S) * S * cross(n, t) = -S * cross(n, t).
    //   glTF의 bitangent b = cross(n, t) * w를 옮긴 S b는 cross(S n, S t) * (-w)와 같다.
    constexpr Math::Vec4 ToEngineTangent(float x, float y, float z, float w) { return {x, y, -z, -w}; }

    // 회전 R' = S R S. 회전축은 S a로 가고, 거울상이라 회전 방향이 반대가 된다: (x, y, z, w) → (-x, -y, z, w).
    constexpr Math::Quat ToEngineRotation(float x, float y, float z, float w) { return {-x, -y, z, w}; }

    // glTF 행렬(열 우선 float[16], 열 벡터 규약)을 엔진 행렬(행 우선, 행 벡터 규약)로 옮긴다.
    // 열 우선 배열을 행 우선으로 읽으면 전치가 되고, 열 벡터 규약의 전치가 곧 행 벡터 규약이다.
    // 그다음 S * M * S로 Z와 관련된 성분(행이나 열 하나만 2인 성분)의 부호를 바꾼다.
    inline Math::Mat4 ToEngineMatrix(const float columnMajor[16])
    {
        Math::Mat4 m;
        for (int r = 0; r < 4; ++r)
        {
            for (int c = 0; c < 4; ++c)
            {
                const float sign = ((r == 2) != (c == 2)) ? -1.0f : 1.0f;
                m.m[r][c] = columnMajor[r * 4 + c] * sign;
            }
        }
        return m;
    }
}
