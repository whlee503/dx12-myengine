#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"

#include <cstdint>

// TAA jitter와 모션 벡터 계산 (M5-4, 결정 0039, 0040). D3D12와 무관해 단위 테스트가 그대로 쓴다 (tests/TemporalTests.cpp).
// 셰이더 쪽 같은 식: shaders/MotionCommon.hlsli (ClipToUv, MotionFromClips), shaders/TemporalAA.hlsl (PSMotionVectors).
//
// 규약 (결정 0005): 행 벡터, clip = p * viewProjection, NDC y 위, uv (0,0)은 왼쪽 위.
// 모션 벡터 = 지금 uv − 이전 uv (지터 없는 두 행렬로 계산). 이전 위치는 uv − 모션 벡터다.
namespace TemporalMath
{
    struct Float2
    {
        float x = 0.0f;
        float y = 0.0f;
    };

    // 기수 base의 Halton 수열 index번째 값 (index 1부터, [0, 1)).
    inline float Halton(uint32_t index, uint32_t base)
    {
        float fraction = 1.0f;
        float result = 0.0f;
        while (index > 0)
        {
            fraction /= static_cast<float>(base);
            result += fraction * static_cast<float>(index % base);
            index /= base;
        }
        return result;
    }

    // 프레임 번호의 서브픽셀 jitter (픽셀 단위, [-0.5, 0.5)). Halton(2, 3)의 1..length번째를 돈다. length 0이면 (0, 0).
    // x는 오른쪽, y는 아래쪽 (픽셀 좌표).
    inline Float2 JitterPixels(uint64_t frameIndex, uint32_t length)
    {
        if (length == 0)
        {
            return {};
        }
        const uint32_t index = static_cast<uint32_t>(frameIndex % length) + 1;
        return { Halton(index, 2) - 0.5f, Halton(index, 3) - 0.5f };
    }

    // viewProjection 뒤에 clip 공간 평행 이동을 곱한다: 화면에서 jitter 픽셀만큼 옮긴다 (clip.xy += offset × clip.w).
    inline Math::Mat4 ApplyJitter(const Math::Mat4& viewProjection, Float2 jitterPixels, uint32_t width, uint32_t height)
    {
        Math::Mat4 translate;
        translate.m[3][0] = 2.0f * jitterPixels.x / static_cast<float>(width);
        translate.m[3][1] = -2.0f * jitterPixels.y / static_cast<float>(height);
        return viewProjection * translate;
    }

    inline Float2 ClipToUv(const Math::Vec4& clip)
    {
        const float x = clip.x / clip.w;
        const float y = clip.y / clip.w;
        return { x * 0.5f + 0.5f, 0.5f - y * 0.5f };
    }

    // 월드 위치 하나의 모션 벡터 (uv). 두 행렬이 비트까지 같으면 정확히 0이다 (같은 식을 같은 값에 쓴다).
    inline Float2 MotionFromWorld(const Math::Vec3& position, const Math::Mat4& viewProjection, const Math::Mat4& previousViewProjection)
    {
        const Math::Vec4 p(position.x, position.y, position.z, 1.0f);
        const Float2 current = ClipToUv(p * viewProjection);
        const Float2 previous = ClipToUv(p * previousViewProjection);
        return { current.x - previous.x, current.y - previous.y };
    }

    // 깊이 재투영 (PSMotionVectors와 같은 식): 픽셀 중심 uv와 깊이를 jitter한 역행렬로 월드 위치로 되돌리고, 지터 없는 두 행렬로 투영한다.
    inline Float2 MotionFromDepth(Float2 uv, float depth, const Math::Mat4& inverseJitteredViewProjection, const Math::Mat4& viewProjection,
        const Math::Mat4& previousViewProjection)
    {
        const Math::Vec4 clip(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f);
        const Math::Vec4 world = clip * inverseJitteredViewProjection;
        const Math::Vec3 position(world.x / world.w, world.y / world.w, world.z / world.w);
        return MotionFromWorld(position, viewProjection, previousViewProjection);
    }
}
