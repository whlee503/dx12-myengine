// 디퍼드 라이팅과 톤매핑 (M5-1, 결정 0034).
//   VSFullscreen  풀스크린 삼각형 (정점 버퍼 없음)
//   PSLighting    G-buffer + 깊이 → HDR 장면 색 (렌더 타깃). --lighting-pass ps (기본). 그림자 없음 (--shadows off)
//   CSLighting    같은 계산, HDR은 UAV. --lighting-pass cs
//   PSLightingShadow{1,3,5}, CSLightingShadow{1,3,5}  캐스케이드 섀도우를 곱한다 (M5-3, 결정 0038). 숫자는 PCF 격자 한 변의
//                 비교 샘플 수 (1 = 하드웨어 2x2 비교 필터 한 번, 3 = 3x3, 5 = 5x5). --shadow-filter
//   CSRtShadowMask  RT 섀도우 마스크 (M6-3, 결정 0045): 깊이 + G-buffer 노멀로 위치를 복원해 빛 쪽으로 inline RayQuery 광선
//                 하나를 쏜다. 결과(1 = 빛을 받음)는 DeferredResources.hdrOutput 자리의 R8 UAV. --shadow-method rt
//   PSLightingShadowMask, CSLightingShadowMask  섀도우 항을 RT 마스크에서 읽는다 (ShadowResources.shadowMap = 마스크 SRV)
//   PSLightingShadowRay, CSLightingShadowRay    라이팅 안에서 바로 광선을 쏜다 (마스크 없음, --rt-shadow-pass inline 비교안)
//   PSLighting*Reflect, CSLighting*Reflect  위 진입점마다 반사 앰비언트 자리를 RT 반사로 바꾼 판 (M6-4, 결정 0046,
//                 --rt-reflection-composite lighting 비교안. 기본은 라이팅 뒤 합성 패스 RayTracingReflections.PSReflectionComposite)
//   PSTonemap     HDR → 노출(고정) → ACES 근사 → back buffer (_SRGB RTV가 sRGB로 인코딩)
//
// 루트 시그니처 (DeferredPasses::CreateRootSignature와 같다. 플래그 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED, 샘플러 없음: Load만)
//   0: 루트 CBV  b0  DeferredConstants (업로드 링, 프레임마다)
//   1: 루트 상수 b1  DeferredResources (DWORD 8개: 이 프레임 transient의 bindless 인덱스와 크기. 그래프 Compile 뒤에 정해진다)
//   2: 루트 CBV  b2  ShadowConstants (M5-3. 그림자 끔이면 셰이더가 읽지 않는다)
//   3: 루트 상수 b3  ShadowResources (DWORD 2개: 섀도우맵 배열과 RT 반사 텍스처의 bindless 인덱스)
//   4: 루트 CBV  b4  RtReflectionConstants (M6-4. *Reflect 진입점만 읽는다)
//   static sampler s0: 비교 샘플러 (LESS_EQUAL, 선형, clamp)
//   static sampler s1~s4: RT 섀도우 알파 테스트용 (MeshPass s0~s3과 같은 순서: 선형 wrap, 비등방 wrap, 선형 clamp, 점 clamp)
//
// BRDF: metal-rough (식은 BrdfCommon.hlsli). 확산 Lambert, 반사 GGX(D) + height-correlated Smith(V) + Schlick(F). 앰비언트는 고정 색 하나
// (IBL 없음): 확산 = diffuseColor × ambient, 반사 = EnvBRDFApprox(Karis 2014, 모바일 근사) × ambient. 둘 다 occlusion을 곱한다.
#include "GBufferCommon.hlsli"
#include "RayTracingCommon.hlsli"
// BRDF 식(BrdfCommon.hlsli)과 RT 반사 합성 (M6-4).
#include "RtReflectionCommon.hlsli"

struct DeferredConstants
{
    float4x4 inverseViewProjection;
    float3 cameraPosition;
    uint debugView;
    // 빛이 나아가는 방향 (월드, 정규화)과 빛 색 × 조도.
    float3 lightDirection;
    uint normalEncoding;
    float3 lightColor;
    float exposure;
    float3 ambientColor;
    uint padding0;
    float3 backgroundColor;
    uint padding1;
};

struct DeferredResources
{
    uint gbuffer0;
    uint gbuffer1;
    uint gbuffer2;
    uint depth;
    uint hdr;        // 톤매핑이 읽는 HDR SRV
    uint hdrOutput;  // compute 라이팅이 쓰는 HDR UAV
    uint width;
    uint height;
};

ConstantBuffer<DeferredConstants> g_deferred : register(b0);
ConstantBuffer<DeferredResources> g_resources : register(b1);

// 캐스케이드 섀도우 (M5-3). C++ 판 DeferredPasses::ShadowConstants. 캐스케이드 계산은 src/Renderer/CascadeShadows.cpp.
struct ShadowConstants
{
    float4x4 cascadeViewProjection[4]; // 월드 → 섀도우 clip (직교, z [0, 1])
    float4 splitFar;                   // 캐스케이드마다 시선 깊이 끝
    float4 normalOffset;               // 캐스케이드마다 노멀 방향 오프셋 (m, 텍셀 크기에 비례)
    float3 cameraForward;
    uint cascadeCount;
    float texelSize;                   // 1 / 섀도우맵 한 변 텍셀 수
    float blendFraction;               // 캐스케이드 끝에서 다음 캐스케이드와 섞는 띠의 비율
    uint reversedZ;                    // 씬 깊이가 reversed-Z면 1 (배경 깊이 0, 0005 측정용)
    uint padding;
    // RT 섀도우 (M6-3, 결정 0045). CSM이면 읽지 않는다.
    uint tlas;                         // RaytracingAccelerationStructure SRV
    uint geometryTable;                // StructuredBuffer<RtGeometryRecord>
    uint vertexBuffer;                 // ByteAddressBuffer
    uint indexBuffer;                  // ByteAddressBuffer (R32)
    uint materialBuffer;               // StructuredBuffer<MaterialData>
    uint rayFlags;                     // TraceRayInline의 실행 시간 플래그 (컬링, FORCE_OPAQUE)
    uint frameIndex;                   // 원뿔 표본 씨앗
    float coneTan;                     // tan(태양 반각), 0이면 하드 섀도우
    float offsetPerMeter;              // 원점 노멀 오프셋 = 카메라 거리 × 이 값
    float offsetMin;                   // 오프셋 하한 (m)
    float rayMax;                      // TMax (m)
    uint rtPadding;
};

struct ShadowResources
{
    uint shadowMap;  // Texture2DArray<float> SRV
    uint reflection; // RT 반사 텍스처 SRV (M6-4, *Reflect 진입점만)
};

ConstantBuffer<ShadowConstants> g_shadow : register(b2);
ConstantBuffer<ShadowResources> g_shadowResources : register(b3);
ConstantBuffer<RtReflectionConstants> g_reflection : register(b4);
SamplerComparisonState g_shadowSampler : register(s0);
// 알파 테스트 샘플러 (M6-3). 머티리얼 samplers의 2비트 번호 순서.
SamplerState g_rtLinearWrap : register(s1);
SamplerState g_rtAnisotropicWrap : register(s2);
SamplerState g_rtLinearClamp : register(s3);
SamplerState g_rtPointClamp : register(s4);

// EvaluatePixelImpl의 shadowFilter 특수 값 (M6-3). 1, 3, 5는 CSM PCF 격자.
static const uint kShadowSourceMask = 100; // RT 마스크를 읽는다
static const uint kShadowSourceRay = 101;  // 광선을 바로 쏜다

// 디버그 보기 깊이: 거리 / 이 값 (m).
static const float kDebugDepthRange = 50.0f;

struct FullscreenOutput
{
    float4 position : SV_Position;
};

FullscreenOutput VSFullscreen(uint vertexId : SV_VertexID)
{
    // (0,0), (2,0), (0,2) uv → 화면을 덮는 삼각형 하나.
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    FullscreenOutput output;
    output.position = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    return output;
}

float3 SrgbToLinear(float3 c)
{
    return select(c <= 0.04045f, c / 12.92f, pow((c + 0.055f) / 1.055f, 2.4f));
}

// 채널 값을 back buffer 8비트 값 = 값 × 255로 보이게 한다 (_SRGB RTV가 다시 인코딩한다).
float3 RawChannel(float3 value)
{
    return SrgbToLinear(saturate(value));
}

// 캐스케이드 하나의 그림자 (1 = 빛을 받음). filterSize는 PCF 격자 한 변 (1, 3, 5, 상수로 특수화한다).
float SampleCascade(uint cascade, float3 position, float3 normal, uint filterSize)
{
    // 노멀 방향 오프셋: 받는 면을 텍셀 크기에 비례해 빛 쪽으로 밀어 자기 그림자(여드름)를 없앤다.
    const float3 offsetPosition = position + normal * g_shadow.normalOffset[cascade];
    const float4 clip = mul(float4(offsetPosition, 1.0f), g_shadow.cascadeViewProjection[cascade]);
    const float2 uv = clip.xy * float2(0.5f, -0.5f) + 0.5f;
    const float depth = clip.z;
    Texture2DArray<float> shadowMap = ResourceDescriptorHeap[g_shadowResources.shadowMap];
    if (filterSize <= 1)
    {
        return shadowMap.SampleCmpLevelZero(g_shadowSampler, float3(uv, cascade), depth);
    }
    const int radius = int(filterSize / 2);
    float sum = 0.0f;
    [unroll]
    for (int y = -radius; y <= radius; ++y)
    {
        [unroll]
        for (int x = -radius; x <= radius; ++x)
        {
            sum += shadowMap.SampleCmpLevelZero(g_shadowSampler, float3(uv + float2(x, y) * g_shadow.texelSize, cascade), depth);
        }
    }
    return sum / float(filterSize * filterSize);
}

// 시선 깊이로 캐스케이드를 고르고, 캐스케이드 끝의 띠에서 다음 캐스케이드와 섞는다. 마지막 캐스케이드 끝(그림자 거리)에서는
// 그림자를 1로 사라지게 한다. cascadeBlend는 디버그 보기용: 정수부가 캐스케이드, 소수부가 다음 캐스케이드 쪽 비율.
float ShadowFactor(float3 position, float3 normal, uint filterSize, out float cascadeBlend)
{
    const float viewDepth = dot(position - g_deferred.cameraPosition, g_shadow.cameraForward);
    const uint count = g_shadow.cascadeCount;
    uint cascade = count;
    for (uint i = 0; i < count; ++i)
    {
        if (viewDepth < g_shadow.splitFar[i])
        {
            cascade = i;
            break;
        }
    }
    cascadeBlend = float(cascade);
    if (cascade >= count)
    {
        return 1.0f; // 그림자 거리 밖
    }
    float shadow = SampleCascade(cascade, position, normal, filterSize);
    const float splitNear = cascade == 0 ? 0.0f : g_shadow.splitFar[cascade - 1];
    const float band = g_shadow.blendFraction * (g_shadow.splitFar[cascade] - splitNear);
    // 1 = 띠 밖(이 캐스케이드만), 0 = 캐스케이드 끝.
    const float keep = saturate((g_shadow.splitFar[cascade] - viewDepth) / band);
    if (keep < 1.0f)
    {
        const float next = cascade + 1 < count ? SampleCascade(cascade + 1, position, normal, filterSize) : 1.0f;
        shadow = lerp(next, shadow, keep);
        cascadeBlend += 1.0f - keep;
    }
    return shadow;
}

// RT 섀도우 (M6-3, 결정 0045) ------------------------------------------------------------------------------------------

// 알파 테스트용 베이스 컬러 샘플. compute와 광선 hit에는 미분이 없어 밉 0을 읽는다 (래스터 그림자와 달리 거리에 따른 밉이 없다).
float4 SampleRtTexture(uint index, uint samplerSlot, float2 uv)
{
    Texture2D<float4> texture = ResourceDescriptorHeap[NonUniformResourceIndex(index)];
    switch (samplerSlot)
    {
    case 1: return texture.SampleLevel(g_rtAnisotropicWrap, uv, 0.0f);
    case 2: return texture.SampleLevel(g_rtLinearClamp, uv, 0.0f);
    case 3: return texture.SampleLevel(g_rtPointClamp, uv, 0.0f);
    default: return texture.SampleLevel(g_rtLinearWrap, uv, 0.0f);
    }
}

// non-opaque(알파 테스트) 후보 삼각형을 가림체로 받아들이나. G-buffer의 clip(a - cutoff)와 같은 기준.
bool RtAlphaTestPasses(uint geometry, uint primitive, float2 barycentrics)
{
    RtSceneBuffers buffers;
    buffers.geometryTable = g_shadow.geometryTable;
    buffers.vertexBuffer = g_shadow.vertexBuffer;
    buffers.indexBuffer = g_shadow.indexBuffer;
    buffers.materialBuffer = g_shadow.materialBuffer;
    const RtGeometryRecord record = RtLoadGeometry(buffers, geometry);
    const MaterialData material = RtLoadMaterial(buffers, record.materialIndex);
    float alpha = material.baseColorFactor.a;
    if (material.baseColorTexture != kRtInvalidIndex)
    {
        const float2 uv = RtHitUv(buffers, record, primitive, barycentrics);
        alpha *= SampleRtTexture(material.baseColorTexture, material.samplers & 3u, uv).a;
    }
    return alpha >= material.alphaCutoff;
}

// 빛 쪽으로 광선 하나. 1 = 빛을 받음. normal은 G-buffer 셰이딩 노멀 (양면 뒷면은 이미 뒤집혀 있다).
float TraceShadowRay(float3 position, float3 normal, uint2 pixel)
{
    const float3 L = -g_deferred.lightDirection;
    // 빛을 등진 면(셰이딩 NoL <= 0)도 광선을 쏜다. 셰이딩 노멀은 노멀 맵 무늬를 따라 흔들리므로 여기서 0을 쓰면 마스크에 노멀 맵
    // 무늬가 찍힌다 (마스크는 가시성만 담아야 디노이즈 M6-5가 거를 수 있다, 결정 0045). 직접광은 라이팅의 NoL이 0으로 만든다.
    // 원점 오프셋: 깊이로 복원한 위치의 오차와 삼각형 면 사이를 넘도록 노멀 방향으로 민다. 픽셀 크기에 비례 (거리 × 픽셀 각).
    const float distance = length(position - g_deferred.cameraPosition);
    const float offset = max(g_shadow.offsetMin, distance * g_shadow.offsetPerMeter);
    float3 direction = L;
    if (g_shadow.coneTan > 0.0f)
    {
        // 태양 원반 안의 방향 하나 (원반 균등 표본을 L에 수직인 평면에 놓고 정규화. 작은 각에서 원뿔 균등과 같다).
        const float2 u = RtRandom2(pixel, g_shadow.frameIndex);
        const float r = sqrt(u.x) * g_shadow.coneTan;
        const float phi = 2.0f * kPi * u.y;
        const float3 t = normalize(cross(L, abs(L.y) < 0.99f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f)));
        const float3 b = cross(L, t);
        direction = normalize(L + (t * cos(phi) + b * sin(phi)) * r);
    }

    RayDesc ray;
    ray.Origin = position + normal * offset;
    ray.Direction = direction;
    ray.TMin = 0.0f;
    ray.TMax = g_shadow.rayMax;
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_shadow.tlas];
    // 가림 여부만 본다: 처음 받아들인 hit에서 끝낸다. 불투명(OPAQUE geometry)은 후보 루프에 오지 않고 바로 commit된다.
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(tlas, g_shadow.rayFlags, 0xFF, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE
            && RtAlphaTestPasses(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                query.CandidateTriangleBarycentrics()))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    return query.CommittedStatus() == COMMITTED_NOTHING ? 1.0f : 0.0f;
}

float3 CascadeColor(float cascadeBlend)
{
    static const float3 kColors[5] = { float3(1.0f, 0.25f, 0.25f), float3(0.25f, 1.0f, 0.25f), float3(0.3f, 0.45f, 1.0f),
        float3(1.0f, 0.9f, 0.2f), float3(0.5f, 0.5f, 0.5f) };
    const uint index = min(uint(cascadeBlend), 4u);
    return lerp(kColors[index], kColors[min(index + 1, 4u)], frac(cascadeBlend));
}

// shadowFilter 0이면 그림자 없음 (M5-1 경로 그대로). 상수 인자로 불러 진입점마다 특수화한다.
// reflection이 참이면 반사 앰비언트 자리를 RT 반사 텍스처로 바꾼다 (M6-4). 거짓이면 M6-3까지의 식 그대로다.
float3 EvaluatePixelImpl(uint2 pixel, uint shadowFilter, bool reflection)
{
    Texture2D<float> depthTexture = ResourceDescriptorHeap[g_resources.depth];
    const float depth = depthTexture.Load(int3(pixel, 0));
    const uint debugView = g_deferred.debugView;
    // 기하가 없는 픽셀 (깊이 clear 값). reversed-Z(0005 측정용)는 그림자 켬 진입점에서만 받는다.
    const bool background = shadowFilter == 0 ? depth >= 1.0f : (g_shadow.reversedZ != 0 ? depth <= 0.0f : depth >= 1.0f);
    if (background)
    {
        // 기하가 없는 픽셀 (깊이 clear 값).
        return debugView == kDebugViewNone ? g_deferred.backgroundColor : 0.0f;
    }

    Texture2D<float4> gbuffer0 = ResourceDescriptorHeap[g_resources.gbuffer0];
    Texture2D<float4> gbuffer1 = ResourceDescriptorHeap[g_resources.gbuffer1];
    Texture2D<float4> gbuffer2 = ResourceDescriptorHeap[g_resources.gbuffer2];
    const float4 g0 = gbuffer0.Load(int3(pixel, 0));
    const float4 g1 = gbuffer1.Load(int3(pixel, 0));
    const float4 g2 = gbuffer2.Load(int3(pixel, 0));
    const float3 baseColor = g0.rgb;
    const float occlusion = g0.a;
    const float3 normal = DecodeNormal(g1, g_deferred.normalEncoding);
    const float metallic = g2.r;
    const float perceptualRoughness = max(g2.g, kMinRoughness);

    // 픽셀 중심의 NDC와 깊이로 월드 위치를 복원한다 (행 벡터 규약, 결정 0005).
    const float2 uv = (float2(pixel) + 0.5f) / float2(g_resources.width, g_resources.height);
    const float4 clip = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f);
    const float4 world = mul(clip, g_deferred.inverseViewProjection);
    const float3 position = world.xyz / world.w;
    const float3 toCamera = g_deferred.cameraPosition - position;

    switch (debugView)
    {
    case kDebugViewBaseColor: return baseColor;
    case kDebugViewNormal: return RawChannel(normal * 0.5f + 0.5f);
    case kDebugViewMetallic: return RawChannel(metallic.xxx);
    case kDebugViewRoughness: return RawChannel(g2.g.xxx);
    case kDebugViewOcclusion: return RawChannel(occlusion.xxx);
    case kDebugViewDepth: return RawChannel((length(toCamera) / kDebugDepthRange).xxx);
    default: break;
    }

    // 캐스케이드 섀도우 (M5-3). 그림자 끔(shadowFilter 0)이면 1이고 아래 곱은 상수 접기로 사라진다.
    float shadow = 1.0f;
    if (shadowFilter != 0)
    {
        // 노멀 오프셋은 기하 노멀이 맞지만 G-buffer에는 셰이딩 노멀(노멀 맵 적용)뿐이다.
        float cascadeBlend = 0.0f;
        if (shadowFilter == kShadowSourceMask)
        {
            Texture2D<float> mask = ResourceDescriptorHeap[g_shadowResources.shadowMap];
            shadow = mask.Load(int3(pixel, 0));
        }
        else if (shadowFilter == kShadowSourceRay)
        {
            shadow = TraceShadowRay(position, normal, pixel);
        }
        else
        {
            shadow = ShadowFactor(position, normal, shadowFilter, cascadeBlend);
        }
        if (debugView == kDebugViewCascade)
        {
            return RawChannel(CascadeColor(cascadeBlend) * (0.25f + 0.75f * shadow));
        }
        if (debugView == kDebugViewShadow)
        {
            return RawChannel(shadow.xxx);
        }
    }

    const float3 V = normalize(toCamera);
    const float3 L = -g_deferred.lightDirection;
    const float3 H = normalize(V + L);
    // NoV 0 근처는 V 항이 커진다. 화면에 보이는 면이라도 노멀 맵 때문에 음수가 될 수 있어 작은 값으로 자른다.
    const float NoV = max(dot(normal, V), 1e-4f);
    const float NoL = saturate(dot(normal, L));
    const float NoH = saturate(dot(normal, H));
    const float VoH = saturate(dot(V, H));
    const float alpha = perceptualRoughness * perceptualRoughness;

    const float3 f0 = lerp(0.04f.xxx, baseColor, metallic);
    const float3 diffuseColor = baseColor * (1.0f - metallic);

    const float3 F = F_Schlick(f0, VoH);
    const float3 specularDirect = D_GGX(NoH, alpha) * V_SmithGGXCorrelated(NoV, NoL, alpha) * F;
    const float3 diffuseDirect = diffuseColor / kPi;
    const float3 radiance = g_deferred.lightColor * NoL * shadow;

    const float3 ambientDiffuse = diffuseColor * g_deferred.ambientColor * occlusion;
    float3 ambientSpecular = EnvBRDFApprox(f0, perceptualRoughness, NoV) * g_deferred.ambientColor * occlusion;
    if (reflection)
    {
        Texture2D<float4> reflectionTexture = ResourceDescriptorHeap[g_shadowResources.reflection];
        const float4 reflected = reflectionTexture.Load(int3(pixel >> g_reflection.resolutionShift, 0));
        ambientSpecular = RtReflectionSpecular(g_reflection, reflected, baseColor, metallic, perceptualRoughness, normal, NoV, occlusion);
    }

    const float3 diffuse = diffuseDirect * radiance + ambientDiffuse;
    const float3 specular = specularDirect * radiance + ambientSpecular;
    if (debugView == kDebugViewDiffuse)
    {
        return diffuse;
    }
    if (debugView == kDebugViewSpecular)
    {
        return specular;
    }
    return diffuse + specular;
}

float4 LightingPixel(FullscreenOutput input, uint shadowFilter, bool reflection = false)
{
    return float4(EvaluatePixelImpl(uint2(input.position.xy), shadowFilter, reflection), 1.0f);
}

void LightingCompute(uint3 id, uint shadowFilter, bool reflection = false)
{
    if (id.x >= g_resources.width || id.y >= g_resources.height)
    {
        return;
    }
    RWTexture2D<float4> output = ResourceDescriptorHeap[g_resources.hdrOutput];
    output[id.xy] = float4(EvaluatePixelImpl(id.xy, shadowFilter, reflection), 1.0f);
}

float4 PSLighting(FullscreenOutput input) : SV_Target { return LightingPixel(input, 0); }
float4 PSLightingShadow1(FullscreenOutput input) : SV_Target { return LightingPixel(input, 1); }
float4 PSLightingShadow3(FullscreenOutput input) : SV_Target { return LightingPixel(input, 3); }
float4 PSLightingShadow5(FullscreenOutput input) : SV_Target { return LightingPixel(input, 5); }

[numthreads(8, 8, 1)] void CSLighting(uint3 id : SV_DispatchThreadID) { LightingCompute(id, 0); }
[numthreads(8, 8, 1)] void CSLightingShadow1(uint3 id : SV_DispatchThreadID) { LightingCompute(id, 1); }
[numthreads(8, 8, 1)] void CSLightingShadow3(uint3 id : SV_DispatchThreadID) { LightingCompute(id, 3); }
[numthreads(8, 8, 1)] void CSLightingShadow5(uint3 id : SV_DispatchThreadID) { LightingCompute(id, 5); }

float4 PSLightingShadowMask(FullscreenOutput input) : SV_Target { return LightingPixel(input, kShadowSourceMask); }
float4 PSLightingShadowRay(FullscreenOutput input) : SV_Target { return LightingPixel(input, kShadowSourceRay); }
[numthreads(8, 8, 1)] void CSLightingShadowMask(uint3 id : SV_DispatchThreadID) { LightingCompute(id, kShadowSourceMask); }
[numthreads(8, 8, 1)] void CSLightingShadowRay(uint3 id : SV_DispatchThreadID) { LightingCompute(id, kShadowSourceRay); }

// 라이팅 안 반사 합성 (M6-4, --rt-reflection-composite lighting).
float4 PSLightingReflect(FullscreenOutput input) : SV_Target { return LightingPixel(input, 0, true); }
float4 PSLightingShadow1Reflect(FullscreenOutput input) : SV_Target { return LightingPixel(input, 1, true); }
float4 PSLightingShadow3Reflect(FullscreenOutput input) : SV_Target { return LightingPixel(input, 3, true); }
float4 PSLightingShadow5Reflect(FullscreenOutput input) : SV_Target { return LightingPixel(input, 5, true); }
float4 PSLightingShadowMaskReflect(FullscreenOutput input) : SV_Target { return LightingPixel(input, kShadowSourceMask, true); }
float4 PSLightingShadowRayReflect(FullscreenOutput input) : SV_Target { return LightingPixel(input, kShadowSourceRay, true); }
[numthreads(8, 8, 1)] void CSLightingReflect(uint3 id : SV_DispatchThreadID) { LightingCompute(id, 0, true); }
[numthreads(8, 8, 1)] void CSLightingShadow1Reflect(uint3 id : SV_DispatchThreadID) { LightingCompute(id, 1, true); }
[numthreads(8, 8, 1)] void CSLightingShadow3Reflect(uint3 id : SV_DispatchThreadID) { LightingCompute(id, 3, true); }
[numthreads(8, 8, 1)] void CSLightingShadow5Reflect(uint3 id : SV_DispatchThreadID) { LightingCompute(id, 5, true); }
[numthreads(8, 8, 1)] void CSLightingShadowMaskReflect(uint3 id : SV_DispatchThreadID) { LightingCompute(id, kShadowSourceMask, true); }
[numthreads(8, 8, 1)] void CSLightingShadowRayReflect(uint3 id : SV_DispatchThreadID) { LightingCompute(id, kShadowSourceRay, true); }

// RT 섀도우 마스크 패스 (M6-3). 라이팅과 같은 루트 시그니처: 깊이·G-buffer 노멀은 DeferredResources, 마스크 UAV는 hdrOutput 자리.
[numthreads(8, 8, 1)]
void CSRtShadowMask(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_resources.width || id.y >= g_resources.height)
    {
        return;
    }
    RWTexture2D<unorm float> mask = ResourceDescriptorHeap[g_resources.hdrOutput];
    Texture2D<float> depthTexture = ResourceDescriptorHeap[g_resources.depth];
    const float depth = depthTexture.Load(int3(id.xy, 0));
    const bool background = g_shadow.reversedZ != 0 ? depth <= 0.0f : depth >= 1.0f;
    if (background)
    {
        mask[id.xy] = 1.0f;
        return;
    }
    Texture2D<float4> gbuffer1 = ResourceDescriptorHeap[g_resources.gbuffer1];
    const float3 normal = DecodeNormal(gbuffer1.Load(int3(id.xy, 0)), g_deferred.normalEncoding);
    // 라이팅과 같은 위치 복원 (픽셀 중심 NDC + 깊이 → jitter 포함 역 viewProjection). reversed-Z도 역행렬이 그대로 맞다.
    const float2 uv = (float2(id.xy) + 0.5f) / float2(g_resources.width, g_resources.height);
    const float4 world = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), g_deferred.inverseViewProjection);
    mask[id.xy] = TraceShadowRay(world.xyz / world.w, normal, id.xy);
}

// ACES 근사 (Narkowicz 2015). 입력은 노출을 곱한 장면 선형 값, 출력은 [0, 1] 표시 선형 값.
float3 TonemapAces(float3 x)
{
    const float a = 2.51f;
    const float b = 0.03f;
    const float c = 2.43f;
    const float d = 0.59f;
    const float e = 0.14f;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float4 PSTonemap(FullscreenOutput input) : SV_Target
{
    Texture2D<float4> hdr = ResourceDescriptorHeap[g_resources.hdr];
    const float3 color = hdr.Load(int3(input.position.xy, 0)).rgb;
    const uint debugView = g_deferred.debugView;
    if (debugView != kDebugViewNone && debugView <= kDebugViewLastRawChannel)
    {
        return float4(color, 1.0f);
    }
    return float4(TonemapAces(color * g_deferred.exposure), 1.0f);
}
