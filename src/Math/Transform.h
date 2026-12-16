#pragma once

#include "Math/Matrix.h"
#include "Math/Quat.h"
#include "Math/Vector.h"

namespace Math
{
    // 스케일, 회전, 평행 이동(TRS). 점에 스케일 -> 회전 -> 평행 이동 순서로 적용한다.
    //   p' = rotation.RotateVector(p * scale) + translation
    //   ToMatrix() = Scaling(scale) * rotation.ToMatrix() * Translation(translation)  (행 벡터 규약)
    //
    // TRS 꼴은 합성과 역에 닫혀 있지 않다. 비균등 스케일 뒤에 회전이 오면 전단(shear)이 생겨 TRS로
    // 표현할 수 없다. 그래서 다음 두 연산은 조건이 붙는다.
    // - a * b: b의 스케일이 균등할 때 정확하다.
    // - Inverse(): 스케일이 균등할 때 정확하다.
    // 비균등 스케일에서 정확한 역이 필요하면 ToInverseMatrix(), InverseTransformPoint()를 쓴다.
    struct Transform
    {
        Quat rotation = Quat::Identity();
        Vec3 translation = Vec3::Zero();
        Vec3 scale = Vec3::One();

        constexpr Transform() = default;
        constexpr Transform(const Quat& rotation_, const Vec3& translation_, const Vec3& scale_ = Vec3::One())
            : rotation(rotation_), translation(translation_), scale(scale_)
        {
        }

        static constexpr Transform Identity() { return Transform{}; }

        // TRS 행렬(행 벡터, Scaling * R * Translation)을 다시 TRS로 나눈다. 위 3x3의 행 i는 scale_i * 회전 행 i다.
        // 행렬식이 음수면 scale.x를 음수로 둔다. 스케일 성분이 0이면 회전은 항등이다.
        // 전단이 있는 행렬(비균등 스케일 뒤 회전의 합성)은 TRS로 표현되지 않아 근사다 (ToMatrix로 되돌려도 같지 않다).
        static Transform FromMatrix(const Mat4& m);

        Vec3 TransformPoint(const Vec3& p) const;
        Vec3 TransformVector(const Vec3& v) const;

        // 스케일이 비균등해도 정확하다. 스케일 성분이 0이면 결과가 정의되지 않는다.
        Vec3 InverseTransformPoint(const Vec3& p) const;
        Vec3 InverseTransformVector(const Vec3& v) const;

        Mat4 ToMatrix() const;
        // ToMatrix()의 역행렬. Translation(-t) * R^T * Scaling(1 / s)로 만들어 비균등 스케일에서도 정확하다.
        Mat4 ToInverseMatrix() const;

        // 스케일이 균등할 때만 정확한 역 트랜스폼. 위 설명 참조.
        Transform Inverse() const;
    };

    // a를 먼저, 그다음 b를 적용한다 (행렬 곱 a.ToMatrix() * b.ToMatrix()와 같은 순서, UE FTransform과 같다).
    // b의 스케일이 균등할 때 정확하다.
    Transform operator*(const Transform& a, const Transform& b);
}
