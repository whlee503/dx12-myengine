// 모션 벡터 패스, TAA, 모션 벡터 디버그 보기 (M5-4, 결정 0039, 0040). 정점 셰이더는 DeferredLighting.hlsl의 VSFullscreen.
//   PSMotionVectors  깊이 → 모션 벡터 (R16G16_FLOAT, uv 단위, 지금 − 앞). --motion-vectors depth
//   PSTemporalAA     장면 색 + 앞 history + 모션 벡터 + 깊이 → 새 history (HDR). 톤매핑이 새 history를 읽는다
//   PSMotionView     모션 벡터 → back buffer (--debug-view motion)
//
// 루트 시그니처 (TemporalPasses::CreateRootSignature와 같다. 플래그 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED)
//   0: 루트 CBV  b0  TemporalConstants (업로드 링, 프레임마다)
//   1: 루트 상수 b1  TemporalResources (DWORD 8개: 이 프레임 리소스의 bindless 인덱스와 크기)
//   static sampler s0: 선형 clamp (history)
#include "MotionCommon.hlsli"

struct TemporalConstants
{
    float4x4 inverseViewProjection;   // jitter 포함 지금 (깊이 → 월드)
    float4x4 viewProjection;          // jitter 없는 지금
    float4x4 previousViewProjection;  // jitter 없는 앞 프레임
    float blend;                      // 지금 프레임 비중
    uint historyValid;                // 0이면 앞 history를 읽지 않는다 (첫 프레임, 크기 변경, 씬 재로드, 카메라 끊김)
    uint clampMode;                   // 0 없음, 1 RGB min-max clamp, 2 YCoCg variance clip
    uint historyFilter;               // 0 bilinear, 1 Catmull-Rom
    uint dilate;                      // 1이면 3x3에서 가장 가까운 깊이의 모션 벡터
    uint reversedZ;                   // 깊이 reversed-Z (가까울수록 큰 값)
    float2 jitterPixels;              // 이 프레임 jitter (픽셀)
    uint lumaWeight;                  // 1이면 밝기 가중 섞기 (Karis 2014: w = 1 / (1 + luma)) (M5-5, 0040 측정 예정)
    uint reconstruction;              // 1이면 지금 프레임을 3x3 Blackman-Harris 근사로 재구성 (jitter 위치 기준) (M5-5)
    uint padding0;
    uint padding1;
};

struct TemporalResources
{
    uint depth;
    uint sceneColor;
    uint history;    // 앞 history (SRV)
    uint velocity;
    uint reserved0;
    uint reserved1;
    uint width;
    uint height;
};

ConstantBuffer<TemporalConstants> g_temporal : register(b0);
ConstantBuffer<TemporalResources> g_resources : register(b1);
SamplerState g_linearClamp : register(s0);

static const uint kClampNone = 0;
static const uint kClampMinMax = 1;
static const uint kClampVarianceClip = 2;
static const uint kHistoryFilterBilinear = 0;
static const uint kHistoryFilterCatmullRom = 1;
// variance clipping 상자의 반폭 = 표준편차 × 이 값 (Salvi 2016의 γ).
static const float kVarianceGamma = 1.0f;
// 모션 벡터 보기의 포화 범위 (픽셀). C++ TemporalPasses::kMotionViewPixels.
static const float kMotionViewPixels = 16.0f;
// 재구성 필터 무게 exp(-k d²) (UE TAA의 Blackman-Harris 근사, 소스 확인 필요). d는 픽셀 단위.
static const float kReconstructionSharpness = 2.29f;

struct FullscreenOutput
{
    float4 position : SV_Position;
};

float2 ScreenSize()
{
    return float2(g_resources.width, g_resources.height);
}

// ---- 모션 벡터 -------------------------------------------------------------------------------------------

float2 PSMotionVectors(FullscreenOutput input) : SV_Target
{
    const uint2 pixel = uint2(input.position.xy);
    Texture2D<float> depthTexture = ResourceDescriptorHeap[g_resources.depth];
    const float depth = depthTexture.Load(int3(pixel, 0));
    // 라이팅과 같은 위치 복원 (픽셀 중심 + jitter한 깊이 → jitter 포함 역행렬). 배경(먼 평면)도 같은 식이라 카메라가 돌면 움직인다.
    const float2 uv = (float2(pixel) + 0.5f) / ScreenSize();
    const float4 clip = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f);
    const float4 world = mul(clip, g_temporal.inverseViewProjection);
    const float4 position = float4(world.xyz / world.w, 1.0f);
    return MotionFromClips(mul(position, g_temporal.viewProjection), mul(position, g_temporal.previousViewProjection));
}

// ---- TAA -------------------------------------------------------------------------------------------------

float Luma(float3 c)
{
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

float3 RgbToYCoCg(float3 c)
{
    return float3(0.25f * c.r + 0.5f * c.g + 0.25f * c.b, 0.5f * c.r - 0.5f * c.b, -0.25f * c.r + 0.5f * c.g - 0.25f * c.b);
}

float3 YCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// history를 상자 중심 쪽으로 상자 면까지 당긴다 (Playdead INSIDE, Salvi 2016). 상자 안이면 그대로.
float3 ClipTowardCenter(float3 value, float3 center, float3 extents)
{
    const float3 offset = value - center;
    const float3 units = abs(offset / max(extents, 1e-5f));
    const float maxUnit = max(units.x, max(units.y, units.z));
    return maxUnit > 1.0f ? center + offset / maxUnit : value;
}

// Catmull-Rom 4x4를 bilinear 다섯 번으로 (모서리 넷은 뺀다. 가중치 합으로 나눈다).
float3 SampleHistoryCatmullRom(Texture2D<float4> history, float2 uv)
{
    const float2 size = ScreenSize();
    const float2 samplePosition = uv * size;
    const float2 texel1 = floor(samplePosition - 0.5f) + 0.5f;
    const float2 f = samplePosition - texel1;
    const float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f));
    const float2 w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
    const float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f));
    const float2 w3 = f * f * (-0.5f + 0.5f * f);
    const float2 w12 = w1 + w2;
    const float2 texel0 = (texel1 - 1.0f) / size;
    const float2 texel3 = (texel1 + 2.0f) / size;
    const float2 texel12 = (texel1 + w2 / w12) / size;

    float3 result = history.SampleLevel(g_linearClamp, float2(texel12.x, texel0.y), 0).rgb * (w12.x * w0.y);
    result += history.SampleLevel(g_linearClamp, float2(texel0.x, texel12.y), 0).rgb * (w0.x * w12.y);
    result += history.SampleLevel(g_linearClamp, float2(texel12.x, texel12.y), 0).rgb * (w12.x * w12.y);
    result += history.SampleLevel(g_linearClamp, float2(texel3.x, texel12.y), 0).rgb * (w3.x * w12.y);
    result += history.SampleLevel(g_linearClamp, float2(texel12.x, texel3.y), 0).rgb * (w12.x * w3.y);
    const float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return result / weight;
}

float4 PSTemporalAA(FullscreenOutput input) : SV_Target
{
    const int2 pixel = int2(input.position.xy);
    const int2 last = int2(g_resources.width, g_resources.height) - 1;
    Texture2D<float4> sceneColor = ResourceDescriptorHeap[g_resources.sceneColor];
    Texture2D<float> depthTexture = ResourceDescriptorHeap[g_resources.depth];
    Texture2D<float2> velocity = ResourceDescriptorHeap[g_resources.velocity];

    const float3 current = sceneColor.Load(int3(pixel, 0)).rgb;
    const bool clip = g_temporal.clampMode == kClampVarianceClip;

    // 3x3 이웃: 색 범위(RGB min-max 또는 YCoCg 평균·분산)와 가장 가까운 깊이.
    float3 minimum = 1e30f;
    float3 maximum = -1e30f;
    float3 moment1 = 0.0f;
    float3 moment2 = 0.0f;
    int2 closest = pixel;
    float closestDepth = depthTexture.Load(int3(pixel, 0));
    // 재구성 (M5-5): 이웃 샘플마다 이 픽셀 중심(jitter 없는 자리)과의 거리 d = offset - jitter로 무게를 준다.
    // 부호는 재어서 골랐다 (offset + jitter, y만 뒤집은 둘보다 기준과의 PSNR이 0.1~0.8 dB 높다, 결정 0040).
    float3 reconstructed = 0.0f;
    float reconstructedWeight = 0.0f;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 p = clamp(pixel + int2(x, y), int2(0, 0), last);
            const float3 c = sceneColor.Load(int3(p, 0)).rgb;
            const float3 v = clip ? RgbToYCoCg(c) : c;
            minimum = min(minimum, v);
            maximum = max(maximum, v);
            moment1 += v;
            moment2 += v * v;
            if (g_temporal.reconstruction != 0)
            {
                const float2 d = float2(x, y) - g_temporal.jitterPixels;
                const float w = exp(-kReconstructionSharpness * dot(d, d));
                reconstructed += c * w;
                reconstructedWeight += w;
            }
            if (g_temporal.dilate != 0)
            {
                const float d = depthTexture.Load(int3(p, 0));
                const bool closer = g_temporal.reversedZ != 0 ? d > closestDepth : d < closestDepth;
                if (closer)
                {
                    closestDepth = d;
                    closest = p;
                }
            }
        }
    }

    const float3 filtered = g_temporal.reconstruction != 0 ? reconstructed / reconstructedWeight : current;
    const float2 motion = velocity.Load(int3(closest, 0));
    const float2 uv = (float2(pixel) + 0.5f) / ScreenSize();
    const float2 historyUv = uv - motion;
    if (g_temporal.historyValid == 0 || any(historyUv < 0.0f) || any(historyUv > 1.0f))
    {
        return float4(current, 1.0f);
    }

    Texture2D<float4> historyTexture = ResourceDescriptorHeap[g_resources.history];
    float3 history = g_temporal.historyFilter == kHistoryFilterCatmullRom
        ? SampleHistoryCatmullRom(historyTexture, historyUv)
        : historyTexture.SampleLevel(g_linearClamp, historyUv, 0).rgb;
    // Catmull-Rom의 음수 로브. R11G11B10F에는 음수가 없다.
    history = max(history, 0.0f);

    if (g_temporal.clampMode == kClampMinMax)
    {
        history = clamp(history, minimum, maximum);
    }
    else if (clip)
    {
        const float3 mean = moment1 / 9.0f;
        const float3 sigma = sqrt(max(moment2 / 9.0f - mean * mean, 0.0f));
        history = YCoCgToRgb(ClipTowardCenter(RgbToYCoCg(history), mean, sigma * kVarianceGamma));
    }

    float3 result;
    if (g_temporal.lumaWeight != 0)
    {
        // 밝은 샘플(반딧불)이 평균을 끌지 않게 무게를 1 / (1 + 밝기)로 준다 (Karis 2014).
        const float historyWeight = (1.0f - g_temporal.blend) / (1.0f + Luma(history));
        const float currentWeight = g_temporal.blend / (1.0f + Luma(filtered));
        result = (history * historyWeight + filtered * currentWeight) / max(historyWeight + currentWeight, 1e-6f);
    }
    else
    {
        result = lerp(history, filtered, g_temporal.blend);
    }
    if (any(isnan(result)) || any(isinf(result)))
    {
        result = current;
    }
    return float4(max(result, 0.0f), 1.0f);
}

// ---- 모션 벡터 디버그 보기 -----------------------------------------------------------------------------------

float3 SrgbToLinear(float3 c)
{
    return select(c <= 0.04045f, c / 12.92f, pow((c + 0.055f) / 1.055f, 2.4f));
}

float4 PSMotionView(FullscreenOutput input) : SV_Target
{
    Texture2D<float2> velocity = ResourceDescriptorHeap[g_resources.velocity];
    const float2 motion = velocity.Load(int3(input.position.xy, 0));
    const float2 pixels = motion * ScreenSize();
    // back buffer 8비트 값 = 값 × 255 (_SRGB RTV가 다시 인코딩한다, DeferredLighting.hlsl의 RawChannel과 같은 방식).
    const float3 value = float3(saturate(0.5f + pixels / (2.0f * kMotionViewPixels)), all(motion == 0.0f) ? 1.0f : 0.0f);
    return float4(SrgbToLinear(value), 1.0f);
}
