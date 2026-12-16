#pragma once

// 수학 라이브러리 대조 테스트 공용 도구: DirectXMath 변환, 오차 척도, 고정 seed 난수.
//
// 오차 척도 Err(a, b) = |a - b| / max(1, |b|)
//   기준값 b의 크기가 1 이하이면 절대 오차, 1보다 크면 상대 오차다. 회전 행렬과 단위 쿼터니언처럼
//   크기가 1 이하인 값과, 투영 행렬이나 평행 이동처럼 큰 값을 한 척도로 비교한다.
// 허용 오차와 그 근거는 docs/decisions/0005-math-conventions.md의 "대조 테스트" 절에 있다.

#include "Math/Matrix.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/Vector.h"

#include <DirectXMath.h>
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <string>
#include <utility>

namespace MathTest
{
    // 허용 오차. float의 기계 엡실론은 1.19e-7이다.
    // TolBasic: 같은 공식을 연산 순서만 다르게 한 번 계산한 결과 (곱, 내적, 행렬 곱, 회전 행렬).
    //   크기 1 정도의 값에서 8 ulp 남짓이다.
    inline constexpr double TolBasic = 1e-6;
    // TolChained: 연산이 여러 단계 이어지거나(왕복, 합성, 역행렬), 두 구현의 알고리즘이 다른 경우
    //   (쿼터니언 회전 대 행렬 곱, std::sin 대 DirectXMath의 다항식 근사).
    inline constexpr double TolChained = 1e-5;

    // 모든 대조 테스트가 같은 입력을 쓰도록 seed를 고정한다.
    // std::uniform_real_distribution의 결과는 표준 라이브러리 구현마다 다를 수 있다 (MSVC STL 기준으로 고정).
    inline constexpr uint32_t Seed = 20261112u;
    inline constexpr int SampleCount = 10000;

    class Random
    {
    public:
        explicit Random(uint32_t seed = Seed) : m_engine(seed) {}

        float Uniform(float lo, float hi)
        {
            return std::uniform_real_distribution<float>(lo, hi)(m_engine);
        }

        Math::Vec3 Vec3(float lo, float hi)
        {
            return {Uniform(lo, hi), Uniform(lo, hi), Uniform(lo, hi)};
        }

        // 구 위에서 균등한 단위 벡터 (정규 분포 세 개를 정규화).
        Math::Vec3 UnitVec3()
        {
            std::normal_distribution<float> n(0.0f, 1.0f);
            for (;;)
            {
                const Math::Vec3 v{n(m_engine), n(m_engine), n(m_engine)};
                if (Math::LengthSquared(v) > 1e-4f)
                {
                    return Math::Normalize(v);
                }
            }
        }

        // 회전 공간에서 균등한 단위 쿼터니언 (4차원 정규 분포를 정규화).
        Math::Quat UnitQuat()
        {
            std::normal_distribution<float> n(0.0f, 1.0f);
            for (;;)
            {
                const Math::Quat q{n(m_engine), n(m_engine), n(m_engine), n(m_engine)};
                if (q.LengthSquared() > 1e-4f)
                {
                    return q.Normalized();
                }
            }
        }

        float Angle() { return Uniform(-Math::Pi, Math::Pi); }

        // 각 성분이 [lo, hi]이고 부호가 무작위인 스케일.
        Math::Vec3 Scale(float lo, float hi)
        {
            Math::Vec3 s = Vec3(lo, hi);
            if (Uniform(0.0f, 1.0f) < 0.5f) s.x = -s.x;
            if (Uniform(0.0f, 1.0f) < 0.5f) s.y = -s.y;
            if (Uniform(0.0f, 1.0f) < 0.5f) s.z = -s.z;
            return s;
        }

    private:
        std::mt19937 m_engine;
    };

    // --- DirectXMath 변환 ------------------------------------------------------
    // 행렬은 두 쪽 모두 행 벡터 규약, 행 우선 배치라 성분을 그대로 옮긴다.

    inline DirectX::XMVECTOR ToXM(const Math::Vec3& v) { return DirectX::XMVectorSet(v.x, v.y, v.z, 0.0f); }
    inline DirectX::XMVECTOR ToXM(const Math::Vec4& v) { return DirectX::XMVectorSet(v.x, v.y, v.z, v.w); }
    inline DirectX::XMVECTOR ToXM(const Math::Quat& q) { return DirectX::XMVectorSet(q.x, q.y, q.z, q.w); }

    inline DirectX::XMMATRIX ToXM(const Math::Mat4& m)
    {
        DirectX::XMFLOAT4X4 f;
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                f.m[i][j] = m.m[i][j];
            }
        }
        return DirectX::XMLoadFloat4x4(&f);
    }

    inline Math::Vec3 Vec3FromXM(DirectX::FXMVECTOR v)
    {
        DirectX::XMFLOAT3 f;
        DirectX::XMStoreFloat3(&f, v);
        return {f.x, f.y, f.z};
    }

    inline Math::Vec4 Vec4FromXM(DirectX::FXMVECTOR v)
    {
        DirectX::XMFLOAT4 f;
        DirectX::XMStoreFloat4(&f, v);
        return {f.x, f.y, f.z, f.w};
    }

    inline Math::Quat QuatFromXM(DirectX::FXMVECTOR v)
    {
        const Math::Vec4 f = Vec4FromXM(v);
        return {f.x, f.y, f.z, f.w};
    }

    inline Math::Mat4 Mat4FromXM(DirectX::FXMMATRIX m)
    {
        DirectX::XMFLOAT4X4 f;
        DirectX::XMStoreFloat4x4(&f, m);
        Math::Mat4 r;
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                r.m[i][j] = f.m[i][j];
            }
        }
        return r;
    }

    // --- 오차 척도 ---------------------------------------------------------------

    inline double Err(double a, double b)
    {
        return std::fabs(a - b) / std::max(1.0, std::fabs(b));
    }

    inline double Err(const Math::Vec3& a, const Math::Vec3& b)
    {
        return std::max({Err(a.x, b.x), Err(a.y, b.y), Err(a.z, b.z)});
    }

    inline double Err(const Math::Vec4& a, const Math::Vec4& b)
    {
        return std::max({Err(a.x, b.x), Err(a.y, b.y), Err(a.z, b.z), Err(a.w, b.w)});
    }

    inline double Err(const Math::Quat& a, const Math::Quat& b)
    {
        return std::max({Err(a.x, b.x), Err(a.y, b.y), Err(a.z, b.z), Err(a.w, b.w)});
    }

    // q와 -q는 같은 회전이다. 부호를 맞춘 뒤 비교한다.
    inline double RotationErr(const Math::Quat& a, const Math::Quat& b)
    {
        return std::min(Err(a, b), Err(-a, b));
    }

    inline double Err(const Math::Mat4& a, const Math::Mat4& b)
    {
        double e = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                e = std::max(e, Err(a.m[i][j], b.m[i][j]));
            }
        }
        return e;
    }

    // --- 크기로 나눈 오차 ---------------------------------------------------------
    // ScaledErr(a, b, scale) = max|a - b| / max(1, scale)
    //   float 연산의 반올림 오차는 결과가 아니라 계산 중간 항의 크기에 비례한다. 큰 항끼리 상쇄되어
    //   결과 성분이 작아지면(예: 평행 이동 100과 회전된 점 -99.9의 합) 성분별 상대 오차는 커지지만
    //   정상이다. 그런 비교는 중간 항의 크기(scale)로 나눈다. scale은 호출하는 쪽이 계산식에서 정한다.

    inline double MaxAbs(const Math::Vec3& v)
    {
        return std::max({std::fabs(double(v.x)), std::fabs(double(v.y)), std::fabs(double(v.z))});
    }

    inline double MaxAbs(const Math::Mat4& m)
    {
        double r = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                r = std::max(r, std::fabs(double(m.m[i][j])));
            }
        }
        return r;
    }

    inline double ScaledErr(const Math::Vec3& a, const Math::Vec3& b, double scale)
    {
        return MaxAbs(a - b) / std::max(1.0, scale);
    }

    inline double ScaledErr(const Math::Mat4& a, const Math::Mat4& b, double scale)
    {
        double diff = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                diff = std::max(diff, std::fabs(double(a.m[i][j]) - double(b.m[i][j])));
            }
        }
        return diff / std::max(1.0, scale);
    }

    // 행렬 전체 크기(max|b|)로 나눈다. 역행렬처럼 성분 크기가 크게 다른 결과는 작은 성분의
    // 절대 오차도 큰 성분 크기에 비례한다.
    inline double ScaledErr(const Math::Mat4& a, const Math::Mat4& b)
    {
        return ScaledErr(a, b, MaxAbs(b));
    }

    // 표본 전체의 최대 오차를 모아 허용 오차와 비교하고, 관측값을 출력한다.
    // 출력(MESSAGE)은 허용 오차를 정한 근거로 결정 기록에 옮긴다.
    class MaxError
    {
    public:
        MaxError(std::string name, double tolerance) : m_name(std::move(name)), m_tolerance(tolerance) {}

        void Add(double e)
        {
            // NaN도 실패로 잡는다.
            if (!(e <= m_max))
            {
                m_max = std::isnan(e) ? INFINITY : e;
            }
            ++m_count;
        }

        void Check() const
        {
            MESSAGE("[err] " << m_name << ": max " << m_max << " (tol " << m_tolerance << ", n=" << m_count << ")");
            CHECK(m_count > 0);
            CHECK(m_max <= m_tolerance);
        }

    private:
        std::string m_name;
        double m_tolerance;
        double m_max = 0.0;
        int m_count = 0;
    };
}
