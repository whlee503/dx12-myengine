// 모션 벡터 식 (M5-4, 결정 0039). C++ 판: src/Renderer/TemporalMath.h (같은 식, 단위 테스트).
// 모션 벡터 = 지금 uv − 앞 프레임 uv, jitter 없는 두 viewProjection으로 계산한다. 앞 위치는 uv − 모션 벡터다.
// 규약 (결정 0005): 행 벡터, NDC y 위, uv (0,0)은 왼쪽 위.

#ifndef MOTION_COMMON_HLSLI
#define MOTION_COMMON_HLSLI

float2 ClipToUv(float4 clip)
{
    const float2 ndc = clip.xy / clip.w;
    return float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
}

// 두 clip 위치가 비트까지 같으면 정확히 0이다 (정지 카메라 확인, 결정 0039).
float2 MotionFromClips(float4 currentClip, float4 previousClip)
{
    return ClipToUv(currentClip) - ClipToUv(previousClip);
}

#endif
