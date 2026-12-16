#pragma once

#include "Math/MathCommon.h"

#include <cmath>

namespace Math
{
    struct Vec3
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;

        constexpr Vec3() = default;
        constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
        constexpr explicit Vec3(float s) : x(s), y(s), z(s) {}

        static constexpr Vec3 Zero() { return {0.0f, 0.0f, 0.0f}; }
        static constexpr Vec3 One() { return {1.0f, 1.0f, 1.0f}; }
        static constexpr Vec3 UnitX() { return {1.0f, 0.0f, 0.0f}; }
        static constexpr Vec3 UnitY() { return {0.0f, 1.0f, 0.0f}; }
        static constexpr Vec3 UnitZ() { return {0.0f, 0.0f, 1.0f}; }

        constexpr Vec3& operator+=(const Vec3& v) { x += v.x; y += v.y; z += v.z; return *this; }
        constexpr Vec3& operator-=(const Vec3& v) { x -= v.x; y -= v.y; z -= v.z; return *this; }
        constexpr Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
    };

    constexpr Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    constexpr Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    constexpr Vec3 operator-(const Vec3& v) { return {-v.x, -v.y, -v.z}; }
    constexpr Vec3 operator*(const Vec3& v, float s) { return {v.x * s, v.y * s, v.z * s}; }
    constexpr Vec3 operator*(float s, const Vec3& v) { return {v.x * s, v.y * s, v.z * s}; }
    constexpr Vec3 operator/(const Vec3& v, float s) { return {v.x / s, v.y / s, v.z / s}; }

    // 성분별 곱과 나눗셈. 스케일 적용에 쓴다.
    constexpr Vec3 operator*(const Vec3& a, const Vec3& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
    constexpr Vec3 operator/(const Vec3& a, const Vec3& b) { return {a.x / b.x, a.y / b.y, a.z / b.z}; }

    constexpr float Dot(const Vec3& a, const Vec3& b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    // 성분 공식은 좌표계의 손잡이와 무관하다. 왼손 좌표계에서는 Cross(X, Y) = Z가 왼손 법칙 방향이다.
    constexpr Vec3 Cross(const Vec3& a, const Vec3& b)
    {
        return {
            a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x,
        };
    }

    constexpr float LengthSquared(const Vec3& v) { return Dot(v, v); }
    inline float Length(const Vec3& v) { return std::sqrt(Dot(v, v)); }

    // 길이가 0에 가까우면(제곱이 1e-30 이하) 영벡터를 돌려준다.
    inline Vec3 Normalize(const Vec3& v)
    {
        const float lengthSq = Dot(v, v);
        if (lengthSq <= 1e-30f)
        {
            return Vec3::Zero();
        }
        return v * (1.0f / std::sqrt(lengthSq));
    }

    struct Vec4
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float w = 0.0f;

        constexpr Vec4() = default;
        constexpr Vec4(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
        constexpr Vec4(const Vec3& v, float w_) : x(v.x), y(v.y), z(v.z), w(w_) {}

        constexpr Vec3 Xyz() const { return {x, y, z}; }
    };

    constexpr Vec4 operator+(const Vec4& a, const Vec4& b) { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
    constexpr Vec4 operator-(const Vec4& a, const Vec4& b) { return {a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; }
    constexpr Vec4 operator-(const Vec4& v) { return {-v.x, -v.y, -v.z, -v.w}; }
    constexpr Vec4 operator*(const Vec4& v, float s) { return {v.x * s, v.y * s, v.z * s, v.w * s}; }
    constexpr Vec4 operator*(float s, const Vec4& v) { return {v.x * s, v.y * s, v.z * s, v.w * s}; }

    constexpr float Dot(const Vec4& a, const Vec4& b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    }
}
