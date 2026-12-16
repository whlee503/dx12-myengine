// 동적 메시 프록시(큐브)를 디퍼드 경로의 씬 패스 안에서 그린다 (M9-1, 결정 0050). 입력은 MeshVertex(위치 + 노멀, Mesh.hlsl과 같다),
// 머티리얼은 ObjectData.color 하나다 (텍스처 없음). 루트 시그니처는 메시 패스의 것이다 (MeshCommon.hlsli).
//   VSGBuffer, PSGBuffer{Oct,XyzUnorm,XyzFloat}              G-buffer 패스 (씬 draw 뒤에 instanced 한 번)
//   VSGBufferMotion, PSGBuffer{...}Motion                     --motion-vectors gbuffer: 네 번째 타깃에 오브젝트 모션
//   VSShadow                                                  캐스케이드 섀도우 깊이 (픽셀 셰이더 없음)
//   VSObjectMotion, PSObjectMotion                            --motion-vectors depth: 깊이 재투영 패스 뒤에 동적 프록시 픽셀만
//                                                             오브젝트 모션으로 덮어쓴다 (깊이 EQUAL, 결정 0051)
//
// 위치(SV_Position)는 precise로 계산한다. G-buffer 패스와 오브젝트 모션 패스가 같은 식으로 같은 깊이를 내야 EQUAL 검사를 지난다
// (드라이버가 셰이더마다 곱셈-덧셈을 다르게 합치지 못하게 한다).
#include "MeshCommon.hlsli"
#include "GBufferCommon.hlsli"
#include "MotionCommon.hlsli"

// 동적 메시의 표면 값. 비금속, 중간 거칠기 (RT 반사의 거울 경로를 타지 않는다), occlusion 1.
static const float kDynamicMeshRoughness = 0.6f;

struct VSInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    uint instanceId : SV_InstanceID;
};

struct VSOutput
{
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float4 color : COLOR;
};

struct VSOutputMotion
{
    VSOutput base;
    float4 currentClip : TEXCOORD1;
    float4 previousClip : TEXCOORD2;
};

// 지금 프레임 clip 위치 (jitter 포함 g_frame.viewProjection). G-buffer와 오브젝트 모션 패스가 같이 쓴다.
float4 DynamicClipPosition(float3 position, float4x4 world)
{
    precise const float4 worldPosition = mul(float4(position, 1.0f), world);
    precise const float4 clip = mul(worldPosition, g_frame.viewProjection);
    return clip;
}

VSOutput DynamicVertex(VSInput input, out ObjectData object, out uint objectIndex)
{
    objectIndex = g_draw.objectBase + input.instanceId;
    object = LoadObject(objectIndex);
    VSOutput output;
    output.position = DynamicClipPosition(input.position, object.world);
    // 균등 스케일만 가정한다 (ObjectData 주석).
    output.normal = mul(float4(input.normal, 0.0f), object.world).xyz;
    output.color = object.color;
    return output;
}

// 모션 벡터용 두 clip 위치 (jitter 없는 지금 행렬 × 지금 world, 앞 행렬 × 앞 world).
void MotionClips(float3 position, float4x4 world, uint objectIndex, out float4 currentClip, out float4 previousClip)
{
    const float4x4 previousWorld = LoadPreviousWorld(objectIndex);
    currentClip = mul(mul(float4(position, 1.0f), world), g_frame.motionViewProjection);
    previousClip = mul(mul(float4(position, 1.0f), previousWorld), g_frame.previousViewProjection);
}

VSOutput VSGBuffer(VSInput input)
{
    ObjectData object;
    uint objectIndex;
    return DynamicVertex(input, object, objectIndex);
}

VSOutputMotion VSGBufferMotion(VSInput input)
{
    ObjectData object;
    uint objectIndex;
    VSOutputMotion output;
    output.base = DynamicVertex(input, object, objectIndex);
    MotionClips(input.position, object.world, objectIndex, output.currentClip, output.previousClip);
    return output;
}

struct GBufferOutput
{
    float4 gbuffer0 : SV_Target0;
    float4 gbuffer1 : SV_Target1;
    float4 gbuffer2 : SV_Target2;
};

struct GBufferMotionOutput
{
    float4 gbuffer0 : SV_Target0;
    float4 gbuffer1 : SV_Target1;
    float4 gbuffer2 : SV_Target2;
    float2 velocity : SV_Target3;
};

GBufferOutput WriteGBuffer(VSOutput input, uint encoding)
{
    GBufferOutput output;
    output.gbuffer0 = float4(input.color.rgb, 1.0f);
    output.gbuffer1 = EncodeNormal(normalize(input.normal), encoding);
    output.gbuffer2 = float4(0.0f, kDynamicMeshRoughness, 0.0f, kShadingModelDefaultLit / 255.0f);
    return output;
}

GBufferMotionOutput WriteGBufferMotion(VSOutputMotion input, uint encoding)
{
    const GBufferOutput gbuffer = WriteGBuffer(input.base, encoding);
    GBufferMotionOutput output;
    output.gbuffer0 = gbuffer.gbuffer0;
    output.gbuffer1 = gbuffer.gbuffer1;
    output.gbuffer2 = gbuffer.gbuffer2;
    output.velocity = MotionFromClips(input.currentClip, input.previousClip);
    return output;
}

GBufferOutput PSGBufferOct(VSOutput input) { return WriteGBuffer(input, kNormalEncodingOct); }
GBufferOutput PSGBufferXyzUnorm(VSOutput input) { return WriteGBuffer(input, kNormalEncodingXyzUnorm); }
GBufferOutput PSGBufferXyzFloat(VSOutput input) { return WriteGBuffer(input, kNormalEncodingXyzFloat); }
GBufferMotionOutput PSGBufferOctMotion(VSOutputMotion input) { return WriteGBufferMotion(input, kNormalEncodingOct); }
GBufferMotionOutput PSGBufferXyzUnormMotion(VSOutputMotion input) { return WriteGBufferMotion(input, kNormalEncodingXyzUnorm); }
GBufferMotionOutput PSGBufferXyzFloatMotion(VSOutputMotion input) { return WriteGBufferMotion(input, kNormalEncodingXyzFloat); }

// ---- 캐스케이드 섀도우 깊이 (g_frame.viewProjection = 캐스케이드 행렬) ----------------------------------------

float4 VSShadow(VSInput input) : SV_Position
{
    const ObjectData object = LoadObject(g_draw.objectBase + input.instanceId);
    return mul(mul(float4(input.position, 1.0f), object.world), g_frame.viewProjection);
}

// ---- 오브젝트 모션 (깊이 재투영 패스 뒤, 깊이 EQUAL, 쓰기 없음) ----------------------------------------------

struct ObjectMotionOutput
{
    float4 position : SV_Position;
    float4 currentClip : TEXCOORD1;
    float4 previousClip : TEXCOORD2;
};

ObjectMotionOutput VSObjectMotion(VSInput input)
{
    const uint objectIndex = g_draw.objectBase + input.instanceId;
    const ObjectData object = LoadObject(objectIndex);
    ObjectMotionOutput output;
    output.position = DynamicClipPosition(input.position, object.world);
    MotionClips(input.position, object.world, objectIndex, output.currentClip, output.previousClip);
    return output;
}

float2 PSObjectMotion(ObjectMotionOutput input) : SV_Target
{
    return MotionFromClips(input.currentClip, input.previousClip);
}
