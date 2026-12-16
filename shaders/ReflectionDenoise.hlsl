// RT 반사 디노이즈 (M6-5, 결정 0047). 반사 텍스처(RtReflection, RtReflectionCommon.hlsli)와 같은 해상도(화면 >> resolutionShift)에서 돈다.
//   CSReflectionTemporal  지금 반사(1 spp) + 앞 history → 새 history. 앞 위치는 카메라 모션 벡터(표면, 0039와 같은 식) 또는 반사 속
//                         가상 위치(표면 + 시선 × hit 거리). history 텍셀마다 앞 프레임의 기하 노멀·카메라 거리(aux)로 지금 표면과
//                         같은 면인지(평면 거리, 노멀) 보고 bilinear 무게를 다시 나눈다. 누적 비중 1 / min(history 길이, N),
//                         history는 지금 3x3 YCoCg 평균 ± γσ 상자로 자른다. 결과 a = history 길이 (0 = 광선 없음).
//   CSReflectionSpatial   à-trous 3x3 (간격 step): 깊이(기하 노멀 평면 거리)·셰이딩 노멀 가중, 이웃 무게에 roughness 몫을 곱한다.
//
// 텍스처
//   반사 (입력, RGBA16F): rgb = 들어오는 빛, a = hit 거리 (0 = 광선 없음, miss = rayMax).
//   history 색 (RGBA16F): rgb = 누적한 빛, a = history 길이 (1..N, 0 = 광선 없음). 라이팅은 a > 0을 "광선 있음"으로 읽는다.
//   history aux (R32_UINT): 기하 노멀(깊이 미분) octahedral 8+8비트 + 카메라 거리 f16. 0 = 기하 없음.
//
// 루트 시그니처 (DenoisePasses::CreateRootSignature와 같다. 플래그 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED)
//   0: 루트 CBV  b0  DenoiseConstants (업로드 링, 프레임마다)
//   1: 루트 상수 b1  DenoiseResources (DWORD 12개)
//   static sampler 없음 (history는 Load로 네 텍셀을 읽어 무게를 직접 나눈다)
#include "GBufferCommon.hlsli"
#include "BrdfCommon.hlsli"

struct DenoiseConstants
{
    float4x4 inverseViewProjection;         // 지금, jitter 포함 (라이팅과 같은 위치 복원)
    float4x4 previousViewProjection;        // 앞, jitter 없음 (모션 벡터 0039와 같은 행렬)
    float4x4 previousInverseViewProjection; // 앞, jitter 없음의 역 (history 텍셀의 앞 시선)
    float3 cameraPosition;
    uint historyValid;
    float3 previousCameraPosition;          // previousViewProjection에서 얻은 값 (DenoiseMath::CameraPositionFromViewProjection)
    uint flags;                             // kDenoiseFlag*
    uint normalEncoding;
    uint reversedZ;
    uint resolutionShift;                   // 반사 텍스처 = 화면 >> 이 값
    uint maxHistoryFrames;                  // 누적 비중의 하한 1 / N
    float maxRoughness;                     // 반사 문턱 (spatial 이웃 무게 = roughness / 이 값)
    uint overrideMode;                      // RtReflectionOverride (반사 패스와 같은 roughness를 본다)
    float overrideRoughness;
    float pixelAngle;                       // 화면 픽셀 하나의 각 (rad)
    float planeThreshold;                   // history 텍셀의 앞 위치가 지금 면에서 (카메라 거리 × 이 값)보다 멀면 다른 면
    float normalThreshold;                  // 기하 노멀 cos가 이 값보다 작으면 다른 면
    float clampGamma;                       // history 상자 = 평균 ± γσ
    float spatialPlaneSigma;                // spatial 평면 거리 무게의 폭 (화면 픽셀 크기 × step의 배수)
    float spatialNormalPower;               // spatial 셰이딩 노멀 무게 = cos^이 값
    uint width;                             // 화면 크기
    uint height;
    uint padding0;
};

struct DenoiseResources
{
    uint depth;
    uint gbuffer1;      // 셰이딩 노멀
    uint gbuffer2;      // metallic, roughness
    uint input;         // temporal: 반사 텍스처, spatial: 앞 단계 결과 (SRV)
    uint historyColor;  // temporal: 앞 history 색 (SRV)
    uint historyAux;    // temporal: 앞 history aux, spatial: 이번 프레임 aux (SRV)
    uint outputColor;   // UAV
    uint outputAux;     // UAV (temporal만)
    uint step;          // spatial 간격 (텍셀)
    uint padding0;
    uint padding1;
    uint padding2;
};

static const uint kDenoiseFlagHitReprojection = 1u << 0; // 가상 위치로 먼저 읽고, 맞지 않으면 표면으로
static const uint kDenoiseFlagClamp = 1u << 1;           // history를 지금 이웃 상자로 자른다

static const uint kOverrideFloor = 1;
static const uint kOverrideAll = 2;

ConstantBuffer<DenoiseConstants> g_constants : register(b0);
ConstantBuffer<DenoiseResources> g_resources : register(b1);

uint2 ScreenSize()
{
    return uint2(g_constants.width, g_constants.height);
}

uint2 TextureSize()
{
    const uint shift = g_constants.resolutionShift;
    return (ScreenSize() + (1u << shift) - 1u) >> shift;
}

// 반사 텍셀 → 광선을 쏜 화면 픽셀 (CSRtReflections와 같은 식).
uint2 TexelToPixel(uint2 texel)
{
    return min(texel << g_constants.resolutionShift, ScreenSize() - 1u);
}

float3 Reconstruct(uint2 pixel, float depth)
{
    const float2 uv = (float2(pixel) + 0.5f) / float2(ScreenSize());
    const float4 world = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), g_constants.inverseViewProjection);
    return world.xyz / world.w;
}

bool IsBackground(float depth)
{
    return g_constants.reversedZ != 0 ? depth <= 0.0f : depth >= 1.0f;
}

float LoadDepth(int2 pixel)
{
    Texture2D<float> depthTexture = ResourceDescriptorHeap[g_resources.depth];
    return depthTexture.Load(int3(clamp(pixel, int2(0, 0), int2(ScreenSize()) - 1), 0));
}

// 깊이 미분으로 만든 기하 노멀 (카메라 쪽). 가로·세로에서 깊이 차가 작은 쪽 이웃을 골라 물체 경계를 넘지 않는다.
// 노멀 맵이 흔드는 셰이딩 노멀과 달리 평면에서 일정해 history의 같은 면 판정과 spatial 평면 거리에 쓴다.
float3 GeometricNormal(int2 pixel, float depth, float3 position, float3 fallback)
{
    const float dl = LoadDepth(pixel - int2(1, 0));
    const float dr = LoadDepth(pixel + int2(1, 0));
    const float du = LoadDepth(pixel - int2(0, 1));
    const float dd = LoadDepth(pixel + int2(0, 1));
    const bool right = abs(dr - depth) < abs(depth - dl);
    const bool down = abs(dd - depth) < abs(depth - du);
    const int2 px = pixel + int2(right ? 1 : -1, 0);
    const int2 py = pixel + int2(0, down ? 1 : -1);
    const float3 ddx = (Reconstruct(uint2(clamp(px, int2(0, 0), int2(ScreenSize()) - 1)), right ? dr : dl) - position) * (right ? 1.0f : -1.0f);
    const float3 ddy = (Reconstruct(uint2(clamp(py, int2(0, 0), int2(ScreenSize()) - 1)), down ? dd : du) - position) * (down ? 1.0f : -1.0f);
    float3 n = cross(ddy, ddx);
    const float lengthSquared = dot(n, n);
    if (!(lengthSquared > 1e-20f) || IsBackground(right ? dr : dl) || IsBackground(down ? dd : du))
    {
        return fallback;
    }
    n *= rsqrt(lengthSquared);
    return dot(n, g_constants.cameraPosition - position) >= 0.0f ? n : -n;
}

uint PackAux(float3 normal, float distance)
{
    const uint2 e = uint2(saturate(OctEncode(normal)) * 255.0f + 0.5f);
    return e.x | (e.y << 8) | (f32tof16(distance) << 16);
}

void UnpackAux(uint aux, out float3 normal, out float distance)
{
    normal = OctDecode(float2(aux & 0xFFu, (aux >> 8) & 0xFFu) / 255.0f);
    distance = f16tof32(aux >> 16);
}

float3 RgbToYCoCg(float3 c)
{
    return float3(0.25f * c.r + 0.5f * c.g + 0.25f * c.b, 0.5f * c.r - 0.5f * c.b, -0.25f * c.r + 0.5f * c.g - 0.25f * c.b);
}

float3 YCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// DenoiseMath::HistoryTexelPosition과 같은 식.
float2 HistoryTexelPosition(float2 uv)
{
    return (uv * float2(ScreenSize()) - 0.5f) / float(1u << g_constants.resolutionShift);
}

// DenoiseMath::AccumulationAlpha와 같은 식.
float AccumulationAlpha(float historyLength)
{
    return 1.0f / clamp(historyLength, 1.0f, float(max(g_constants.maxHistoryFrames, 1u)));
}

float2 ProjectPrevious(float3 position, out bool inFront)
{
    const float4 clip = mul(float4(position, 1.0f), g_constants.previousViewProjection);
    inFront = clip.w > 1e-4f;
    const float2 ndc = clip.xy / clip.w;
    return float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
}

// history 텍셀(앞 프레임)이 본 점: 앞 카메라에서 그 텍셀 중심의 시선 방향으로 저장한 거리만큼.
float3 PreviousPosition(int2 texel, float distance)
{
    const float2 pixel = float2(texel << g_constants.resolutionShift) + 0.5f;
    const float2 uv = pixel / float2(ScreenSize());
    const float4 world = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.5f, 1.0f), g_constants.previousInverseViewProjection);
    const float3 direction = normalize(world.xyz / world.w - g_constants.previousCameraPosition);
    return g_constants.previousCameraPosition + direction * distance;
}

// 앞 uv에서 history를 읽는다. 네 텍셀 중 지금 표면과 같은 면(평면 거리, 기하 노멀)이고 광선이 있던 것만 bilinear 무게로.
bool SampleHistory(float2 uv, float3 position, float3 normal, float cameraDistance, out float4 history)
{
    history = 0.0f;
    if (any(uv < 0.0f) || any(uv > 1.0f))
    {
        return false;
    }
    Texture2D<float4> historyColor = ResourceDescriptorHeap[g_resources.historyColor];
    Texture2D<uint> historyAux = ResourceDescriptorHeap[g_resources.historyAux];
    const int2 size = int2(TextureSize());
    const float2 texelPosition = HistoryTexelPosition(uv);
    const int2 base = int2(floor(texelPosition));
    const float2 f = texelPosition - float2(base);
    const float planeLimit = g_constants.planeThreshold * cameraDistance;
    float4 sum = 0.0f;
    float weightSum = 0.0f;
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        const int2 offset = int2(i & 1, i >> 1);
        const int2 texel = base + offset;
        if (any(texel < 0) || any(texel >= size))
        {
            continue;
        }
        const float weight = (offset.x != 0 ? f.x : 1.0f - f.x) * (offset.y != 0 ? f.y : 1.0f - f.y);
        if (weight <= 0.0f)
        {
            continue;
        }
        const float4 color = historyColor.Load(int3(texel, 0));
        const uint aux = historyAux.Load(int3(texel, 0));
        if (color.a <= 0.0f || aux == 0u)
        {
            continue;
        }
        float3 previousNormal;
        float previousDistance;
        UnpackAux(aux, previousNormal, previousDistance);
        const float3 previousPosition = PreviousPosition(texel, previousDistance);
        if (abs(dot(normal, previousPosition - position)) > planeLimit || dot(normal, previousNormal) < g_constants.normalThreshold)
        {
            continue;
        }
        sum += color * weight;
        weightSum += weight;
    }
    // 무게가 너무 작은 텍셀 하나로 history를 이어 가면 그 텍셀의 값이 그대로 번진다.
    if (weightSum < 0.05f)
    {
        return false;
    }
    history = sum / weightSum;
    return true;
}

[numthreads(8, 8, 1)]
void CSReflectionTemporal(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= TextureSize()))
    {
        return;
    }
    RWTexture2D<float4> outputColor = ResourceDescriptorHeap[g_resources.outputColor];
    RWTexture2D<uint> outputAux = ResourceDescriptorHeap[g_resources.outputAux];
    Texture2D<float4> input = ResourceDescriptorHeap[g_resources.input];
    const float4 current = input.Load(int3(id.xy, 0));
    if (current.a <= 0.0f)
    {
        outputColor[id.xy] = 0.0f; // 광선 없음 (배경, 거친 면): 라이팅은 앰비언트
        outputAux[id.xy] = 0u;
        return;
    }

    const uint2 pixel = TexelToPixel(id.xy);
    const float depth = LoadDepth(int2(pixel));
    const float3 position = Reconstruct(pixel, depth);
    const float3 toSurface = position - g_constants.cameraPosition;
    const float cameraDistance = length(toSurface);
    Texture2D<float4> gbuffer1 = ResourceDescriptorHeap[g_resources.gbuffer1];
    const float3 shadingNormal = DecodeNormal(gbuffer1.Load(int3(pixel, 0)), g_constants.normalEncoding);
    const float3 normal = GeometricNormal(int2(pixel), depth, position, shadingNormal);

    // 지금 3x3 이웃의 YCoCg 평균·분산 (광선이 있는 텍셀만).
    float3 m1 = 0.0f;
    float3 m2 = 0.0f;
    float count = 0.0f;
    const int2 size = int2(TextureSize());
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 q = int2(id.xy) + int2(x, y);
            if (any(q < 0) || any(q >= size))
            {
                continue;
            }
            const float4 c = input.Load(int3(q, 0));
            if (c.a <= 0.0f)
            {
                continue;
            }
            const float3 v = RgbToYCoCg(c.rgb);
            m1 += v;
            m2 += v * v;
            count += 1.0f;
        }
    }

    float4 history = 0.0f;
    bool valid = false;
    if (g_constants.historyValid != 0)
    {
        bool inFront;
        if ((g_constants.flags & kDenoiseFlagHitReprojection) != 0)
        {
            // 반사 속 가상 위치 (DenoiseMath::VirtualPosition). 평면 거울이면 반사된 물체의 거울상이다.
            const float3 virtualPosition = position + toSurface / cameraDistance * current.a;
            const float2 uv = ProjectPrevious(virtualPosition, inFront);
            valid = inFront && SampleHistory(uv, position, normal, cameraDistance, history);
        }
        if (!valid)
        {
            const float2 uv = ProjectPrevious(position, inFront); // 표면 모션 벡터 (0039와 같은 식)
            valid = inFront && SampleHistory(uv, position, normal, cameraDistance, history);
        }
    }

    float historyLength = 1.0f;
    float3 color = current.rgb;
    if (valid)
    {
        float3 previous = history.rgb;
        if ((g_constants.flags & kDenoiseFlagClamp) != 0 && count >= 3.0f)
        {
            const float3 mean = m1 / count;
            const float3 sigma = sqrt(max(m2 / count - mean * mean, 0.0f));
            const float3 extent = g_constants.clampGamma * sigma;
            previous = YCoCgToRgb(clamp(RgbToYCoCg(previous), mean - extent, mean + extent));
        }
        historyLength = history.a + 1.0f;
        color = lerp(previous, current.rgb, AccumulationAlpha(historyLength));
    }
    outputColor[id.xy] = float4(color, min(historyLength, float(max(g_constants.maxHistoryFrames, 1u))));
    outputAux[id.xy] = PackAux(normal, cameraDistance);
}

float PerceptualRoughness(uint2 pixel, float3 shadingNormal)
{
    Texture2D<float4> gbuffer2 = ResourceDescriptorHeap[g_resources.gbuffer2];
    float roughness = max(gbuffer2.Load(int3(pixel, 0)).g, kMinRoughness);
    const uint mode = g_constants.overrideMode;
    if (mode == kOverrideAll || (mode == kOverrideFloor && shadingNormal.y > 0.9f))
    {
        roughness = max(g_constants.overrideRoughness, kMinRoughness); // RtReflectionOverride와 같은 기준
    }
    return roughness;
}

[numthreads(8, 8, 1)]
void CSReflectionSpatial(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= TextureSize()))
    {
        return;
    }
    RWTexture2D<float4> output = ResourceDescriptorHeap[g_resources.outputColor];
    Texture2D<float4> input = ResourceDescriptorHeap[g_resources.input];
    const float4 center = input.Load(int3(id.xy, 0));
    if (center.a <= 0.0f)
    {
        output[id.xy] = 0.0f;
        return;
    }
    Texture2D<uint> auxTexture = ResourceDescriptorHeap[g_resources.historyAux];
    Texture2D<float4> gbuffer1 = ResourceDescriptorHeap[g_resources.gbuffer1];
    const uint2 pixel = TexelToPixel(id.xy);
    const float3 position = Reconstruct(pixel, LoadDepth(int2(pixel)));
    float3 normal;
    float cameraDistance;
    UnpackAux(auxTexture.Load(int3(id.xy, 0)), normal, cameraDistance);
    const float3 shadingNormal = DecodeNormal(gbuffer1.Load(int3(pixel, 0)), g_constants.normalEncoding);
    // 이웃 몫: 거울에 가까운 면은 거의 거르지 않는다 (GGX 노이즈의 크기가 roughness를 따른다).
    const float share = saturate(PerceptualRoughness(pixel, shadingNormal) / max(g_constants.maxRoughness, 1e-3f));
    const int step = int(g_resources.step);
    const float planeScale = 1.0f / max(g_constants.spatialPlaneSigma * cameraDistance * g_constants.pixelAngle
        * float(1u << g_constants.resolutionShift) * float(step), 1e-6f);
    const int2 size = int2(TextureSize());
    const float kernel[3] = { 0.25f, 0.5f, 0.25f };
    float3 sum = center.rgb * 0.25f;
    float weightSum = 0.25f;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0)
            {
                continue;
            }
            const int2 q = int2(id.xy) + int2(x, y) * step;
            if (any(q < 0) || any(q >= size))
            {
                continue;
            }
            const float4 c = input.Load(int3(q, 0));
            if (c.a <= 0.0f)
            {
                continue;
            }
            const uint2 qPixel = TexelToPixel(uint2(q));
            const float3 qPosition = Reconstruct(qPixel, LoadDepth(int2(qPixel)));
            const float3 qNormal = DecodeNormal(gbuffer1.Load(int3(qPixel, 0)), g_constants.normalEncoding);
            const float wPlane = exp(-abs(dot(normal, qPosition - position)) * planeScale);
            const float wNormal = pow(saturate(dot(shadingNormal, qNormal)), g_constants.spatialNormalPower);
            const float w = kernel[x + 1] * kernel[y + 1] * share * wPlane * wNormal;
            sum += c.rgb * w;
            weightSum += w;
        }
    }
    output[id.xy] = float4(sum / weightSum, center.a);
}
