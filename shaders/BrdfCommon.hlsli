// metal-rough BRDF 식 (결정 0034). 디퍼드 라이팅(DeferredLighting.hlsl)과 RT 반사의 hit 셰이딩·합성(RayTracingReflections.hlsl, M6-4)이
// 같이 쓴다. M6-4에서 DeferredLighting.hlsl에서 옮겼다 (식은 그대로).
#ifndef BRDF_COMMON_HLSLI
#define BRDF_COMMON_HLSLI

static const float kPi = 3.14159265358979f;
// roughness 하한 (perceptual). 0이면 GGX가 델타가 되어 하이라이트가 사라지거나 넘친다 (Filament와 같은 값).
static const float kMinRoughness = 0.045f;

float D_GGX(float NoH, float alpha)
{
    const float a2 = alpha * alpha;
    const float d = (NoH * a2 - NoH) * NoH + 1.0f;
    return a2 / (kPi * d * d);
}

// height-correlated Smith G2 / (4 NoL NoV) (Heitz 2014).
float V_SmithGGXCorrelated(float NoV, float NoL, float alpha)
{
    const float a2 = alpha * alpha;
    const float lambdaV = NoL * sqrt((NoV - NoV * a2) * NoV + a2);
    const float lambdaL = NoV * sqrt((NoL - NoL * a2) * NoL + a2);
    return 0.5f / (lambdaV + lambdaL);
}

float3 F_Schlick(float3 f0, float VoH)
{
    const float f = pow(1.0f - VoH, 5.0f);
    return f0 + (1.0f - f0) * f;
}

// 고정 환경광의 반사 적분 근사 (Karis 2014, "Physically Based Shading on Mobile").
float3 EnvBRDFApprox(float3 f0, float roughness, float NoV)
{
    const float4 c0 = float4(-1.0f, -0.0275f, -0.572f, 0.022f);
    const float4 c1 = float4(1.0f, 0.0425f, 1.04f, -0.04f);
    const float4 r = roughness * c0 + c1;
    const float a004 = min(r.x * r.x, exp2(-9.28f * NoV)) * r.x + r.y;
    const float2 ab = float2(-1.04f, 1.04f) * a004 + r.zw;
    return f0 * ab.x + ab.y;
}

#endif
