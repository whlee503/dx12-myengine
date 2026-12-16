#pragma once

// G-buffer 노멀 인코딩의 C++ 판 (결정 0033). 셰이더 판(shaders/DeferredCommon.hlsli의 OctEncode/OctDecode)과 같은 식이다.
// 렌더러는 이 파일을 쓰지 않는다. tests/GBufferEncodingTests.cpp가 레이아웃 후보의 노멀 정밀도 오차를 잰다.
// D3D12에 의존하지 않는다.

#include <cmath>
#include <cstdint>
#include <cstring>

namespace GBufferEncoding
{
    struct Float2
    {
        float x = 0.0f;
        float y = 0.0f;
    };

    struct Float3
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    inline float SignNotZero(float v) { return v >= 0.0f ? 1.0f : -1.0f; }

    inline Float3 Normalize(Float3 v)
    {
        const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        return { v.x / length, v.y / length, v.z / length };
    }

    // octahedral (Cigolle et al. 2014, "A Survey of Efficient Representations for Independent Unit Vectors").
    // 단위 벡터 → [0, 1]^2.
    inline Float2 OctEncode(Float3 n)
    {
        const float l1 = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
        float x = n.x / l1;
        float y = n.y / l1;
        if (n.z < 0.0f)
        {
            const float wx = (1.0f - std::fabs(y)) * SignNotZero(x);
            const float wy = (1.0f - std::fabs(x)) * SignNotZero(y);
            x = wx;
            y = wy;
        }
        return { x * 0.5f + 0.5f, y * 0.5f + 0.5f };
    }

    // [0, 1]^2 → 단위 벡터.
    inline Float3 OctDecode(Float2 e)
    {
        const float fx = e.x * 2.0f - 1.0f;
        const float fy = e.y * 2.0f - 1.0f;
        Float3 n{ fx, fy, 1.0f - std::fabs(fx) - std::fabs(fy) };
        const float t = std::fmin(std::fmax(-n.z, 0.0f), 1.0f);
        n.x += n.x >= 0.0f ? -t : t;
        n.y += n.y >= 0.0f ? -t : t;
        return Normalize(n);
    }

    // D3D의 FLOAT → UNORM 변환: [0, 1]로 자르고 2^bits - 1을 곱해 가장 가까운 정수(동률은 짝수)로 반올림한다. 다시 FLOAT로.
    inline float QuantizeUnorm(float v, uint32_t bits)
    {
        const float scale = static_cast<float>((1u << bits) - 1u);
        const float clamped = std::fmin(std::fmax(v, 0.0f), 1.0f);
        return std::nearbyint(clamped * scale) / scale;
    }

    // float32 → float16 (가장 가까운 짝수 반올림) → float32. 정규 범위 [-1, 1]만 쓴다 (비정규 수는 0 근처에서만 나오고 그대로 다룬다).
    inline float QuantizeHalf(float v)
    {
        if (v == 0.0f)
        {
            return v;
        }
        int exponent = 0;
        const float mantissa = std::frexp(std::fabs(v), &exponent); // |v| = mantissa * 2^exponent, mantissa in [0.5, 1)
        // half는 가수 10비트 + 숨은 1비트: [0.5, 1) 구간에서 2^-11 간격. 비정규(지수 -14 아래)는 고정 간격 2^-24.
        const int step = exponent - 11 < -24 ? -24 : exponent - 11;
        const float quantum = std::ldexp(1.0f, step);
        const float magnitude = std::nearbyint(mantissa * std::ldexp(1.0f, exponent - step)) * quantum;
        return v < 0.0f ? -magnitude : magnitude;
    }

    // 두 단위 벡터 사이 각 (도). acos는 1 근처에서 부정확하므로 atan2(|a x b|, a . b)로 구한다.
    inline double AngleDegrees(Float3 a, Float3 b)
    {
        const double cx = static_cast<double>(a.y) * b.z - static_cast<double>(a.z) * b.y;
        const double cy = static_cast<double>(a.z) * b.x - static_cast<double>(a.x) * b.z;
        const double cz = static_cast<double>(a.x) * b.y - static_cast<double>(a.y) * b.x;
        const double cross = std::sqrt(cx * cx + cy * cy + cz * cz);
        const double dot = static_cast<double>(a.x) * b.x + static_cast<double>(a.y) * b.y + static_cast<double>(a.z) * b.z;
        return std::atan2(cross, dot) * 180.0 / 3.14159265358979323846;
    }
}
