// RT 반사 공용 (M6-4, 결정 0046). 반사 패스·합성 패스(RayTracingReflections.hlsl)와 라이팅 안 합성(DeferredLighting.hlsl의
// PSLighting*Reflect, --rt-reflection-composite lighting)이 같이 쓴다. C++ 판 RayTracingPasses::ReflectionConstants.
//
// 반사 텍스처 (RtReflection, RGBA16F, 전체 또는 절반 해상도): rgb = 반사 방향에서 들어오는 빛 (hit 셰이딩 또는 miss의 하늘 색),
// a = hit 거리 (m, miss면 rayMax). a = 0이면 광선을 쏘지 않은 픽셀이다 (배경, roughness가 문턱 이상). M6-5 디노이즈의 입력이다.
//
// 합성: 라이팅의 반사 앰비언트 EnvBRDF × ambient × occlusion에서 ambient 자리를 반사로 바꾼다 (roughness 가중으로 섞음).
// EnvBRDFApprox가 fresnel(F0, NoV)과 roughness를 이미 담고 있다.
#ifndef RT_REFLECTION_COMMON_HLSLI
#define RT_REFLECTION_COMMON_HLSLI

#include "BrdfCommon.hlsli"

struct RtReflectionConstants
{
    float4x4 inverseViewProjection; // jitter 포함 (라이팅과 같은 위치 복원)
    float3 cameraPosition;
    uint frameIndex;                // GGX 표본 씨앗
    float3 lightDirection;          // 빛이 나아가는 방향 (월드, 정규화)
    uint normalEncoding;
    float3 lightColor;              // 색 × 조도
    uint flags;                     // kRtReflectionFlag*
    float3 ambientColor;
    float maxRoughness;             // perceptual roughness가 이 값 이상이면 광선 없이 앰비언트
    float3 backgroundColor;         // miss = 하늘 (디퍼드 배경과 같은 값)
    float roughnessFade;            // maxRoughness 아래 이 폭에서 반사 가중이 1 → 0
    uint tlas;                      // RaytracingAccelerationStructure SRV
    uint geometryTable;             // StructuredBuffer<RtGeometryRecord>
    uint vertexBuffer;              // ByteAddressBuffer
    uint indexBuffer;               // ByteAddressBuffer (R32)
    uint materialBuffer;            // StructuredBuffer<MaterialData>
    uint rayFlags;                  // 반사·섀도우 광선의 실행 시간 플래그 (알파 테스트 끔이면 FORCE_OPAQUE)
    float offsetPerMeter;           // 원점 노멀 오프셋 = 카메라(+ 광선) 거리 × 이 값 (화면 픽셀 크기의 배수, 0045와 같은 식)
    float offsetMin;                // 오프셋 하한 (m)
    float rayMax;                   // TMax (m)
    float pixelSpreadAngle;         // ray cone: 화면 픽셀 하나의 각 (rad) = 2 tan(fovY / 2) / 높이
    uint overrideMode;              // kRtReflectionOverride* (확인용 디버그)
    float overrideRoughness;
    float overrideMetallic;
    uint debugView;                 // kDebugView* (반사 보기는 합성 패스가 덮어쓴다)
    uint resolutionShift;           // 반사 텍스처 = 화면 >> 이 값 (0 전체, 1 절반)
    uint reversedZ;                 // 씬 깊이가 reversed-Z면 1
    // 동적 인스턴스 hit (M9-5 결정 0064, M10-3 결정 0075). InstanceID 비트 23이 켜진 인스턴스: 하위 23비트가 동적 인스턴스 표 번호다.
    uint dynamicInstanceBuffer;     // ByteAddressBuffer (업로드 링): RtDynamicInstance 표와 그 프레임 오브젝트 배열이 들어 있다
    uint dynamicInstanceOffset;     // 표의 바이트 오프셋 (RtDynamicInstance 32 B)
    uint dynamicPadding0;
    uint dynamicPadding1;
    uint dynamicPadding2;
    uint3 dynamicPadding;
};

static const uint kRtReflectionFlagGgx = 1u << 0;        // GGX VNDF 표본 1 spp (아니면 거울 방향)
static const uint kRtReflectionFlagRayCone = 1u << 1;    // hit 텍스처 밉을 ray cone으로 (아니면 밉 0)
static const uint kRtReflectionFlagHitShadows = 1u << 2; // hit 지점에서 빛 쪽 섀도우 광선 (아니면 그림자 없음)

static const uint kRtReflectionOverrideNone = 0;
static const uint kRtReflectionOverrideFloor = 1; // 위를 향한 면 (노멀 y > 0.9)
static const uint kRtReflectionOverrideAll = 2;

static const uint kDebugViewReflection = 13; // DebugView::Reflection

// 확인용 머티리얼 덮어쓰기. 반사 항(광선 방향, 반사 가중, EnvBRDF)에만 쓴다. 직접광과 확산은 G-buffer 값 그대로다.
void RtReflectionOverride(RtReflectionConstants c, float3 normal, inout float metallic, inout float perceptualRoughness)
{
    const bool apply = c.overrideMode == kRtReflectionOverrideAll || (c.overrideMode == kRtReflectionOverrideFloor && normal.y > 0.9f);
    if (apply)
    {
        metallic = c.overrideMetallic;
        perceptualRoughness = max(c.overrideRoughness, kMinRoughness);
    }
}

// 반사 가중 (1 = 반사만, 0 = 앰비언트만). 반사 패스는 이 값이 0보다 클 때만 광선을 쏜다.
float RtReflectionWeight(RtReflectionConstants c, float perceptualRoughness)
{
    return saturate((c.maxRoughness - perceptualRoughness) / max(c.roughnessFade, 1e-4f));
}

// 반사 앰비언트 자리의 값. reflection은 이 픽셀의 반사 텍스처 값 (a <= 0이면 광선이 없던 픽셀 → 앰비언트).
// perceptualRoughness는 라이팅과 같이 kMinRoughness로 자른 값. 덮어쓰기가 없고 가중이 0이면 라이팅의
// EnvBRDFApprox(f0, roughness, NoV) × ambient × occlusion과 같은 값이다.
float3 RtReflectionSpecular(RtReflectionConstants c, float4 reflection, float3 baseColor, float metallic, float perceptualRoughness,
    float3 normal, float NoV, float occlusion)
{
    float m = metallic;
    float r = perceptualRoughness;
    RtReflectionOverride(c, normal, m, r);
    const float3 f0 = lerp(0.04f.xxx, baseColor, m);
    const float weight = reflection.a > 0.0f ? RtReflectionWeight(c, r) : 0.0f;
    const float3 incoming = weight > 0.0f ? lerp(c.ambientColor, reflection.rgb, weight) : c.ambientColor;
    return EnvBRDFApprox(f0, r, NoV) * incoming * occlusion;
}

#endif
