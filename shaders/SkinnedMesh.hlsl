// 스킨드 프록시를 디퍼드 경로의 씬 패스 안에서 그린다 (M10-2, 결정 0072, 0073). 입력은 스킨드 정점 풀(GpuSkinning, Asset::Vertex 48 B,
// compute 스키닝 결과)이고 머티리얼은 씬과 같은 MaterialData(SceneCommon.hlsli)다. 루트 시그니처는 메시 패스의 것이다.
//   VSGBuffer                   G-buffer 패스. 픽셀 셰이더는 씬의 GBuffer.PS{Opaque|Masked}{인코딩}
//   VSGBufferMotion             --motion-vectors gbuffer: 픽셀 셰이더는 GBuffer.PS{...}Motion
//   VSObjectMotion              --motion-vectors depth: 깊이 재투영 패스 뒤에 스킨드 프록시 픽셀만 오브젝트 모션으로 덮어쓴다
//                               (깊이 EQUAL, 결정 0051). 픽셀 셰이더는 MeshDeferred.PSObjectMotion
// 섀도우 깊이는 씬의 ShadowDepth.VSShadow를 그대로 쓴다 (같은 정점 배치, objectBase가 스킨드 오브젝트 배열 자리).
//
// 오브젝트 모션 (결정 0073): 지금 위치는 이 프레임 풀, 앞 위치는 앞 프레임 풀의 같은 자리(정점 입력 슬롯 1, POSITION1)다. 앞 위치가
// 없는 프록시(생성·cut·앞 프레임에 스키닝하지 않음)는 C++이 슬롯 1에 지금 풀을 묶는다. 앞 world는 LoadPreviousWorld.
//
// 위치(SV_Position)는 precise로 계산한다. G-buffer 패스와 오브젝트 모션 패스가 같은 풀 바이트를 같은 식으로 변환해야 깊이가 비트
// 단위로 같아 EQUAL 검사를 지난다 (씬의 SceneVertex는 precise가 아니므로 쓰지 않는다).
#include "SceneCommon.hlsli"

struct SkinnedInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv : TEXCOORD0;
};

struct SkinnedMotionInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv : TEXCOORD0;
    float3 previousPosition : POSITION1; // 슬롯 1: 앞 프레임 풀 (stride 48, 위치만 읽는다)
};

// GBuffer.hlsl VSOutputMotion과 같은 배치 (픽셀 셰이더 입력).
struct VSOutputMotion
{
    VSOutput base;
    float4 currentClip : TEXCOORD1;
    float4 previousClip : TEXCOORD2;
};

// MeshDeferred.hlsl ObjectMotionOutput과 같은 배치.
struct ObjectMotionOutput
{
    float4 position : SV_Position;
    float4 currentClip : TEXCOORD1;
    float4 previousClip : TEXCOORD2;
};

// 지금 프레임 clip 위치 (jitter 포함). G-buffer와 오브젝트 모션 패스가 같이 쓴다.
float4 SkinnedClipPosition(float3 position, float4x4 world)
{
    precise const float4 worldPosition = mul(float4(position, 1.0f), world);
    precise const float4 clip = mul(worldPosition, g_frame.viewProjection);
    return clip;
}

VSOutput SkinnedVertex(float3 position, float3 normal, float4 tangent, float2 uv, float4x4 world)
{
    VSOutput output;
    output.position = SkinnedClipPosition(position, world);
    // 프록시 world는 균등 스케일만 가정한다 (ObjectData 주석). 관절의 비균등 스케일은 스키닝이 역전치로 처리했다.
    output.normal = mul(float4(normal, 0.0f), world).xyz;
    output.tangent = float4(mul(float4(tangent.xyz, 0.0f), world).xyz, tangent.w);
    output.uv = uv;
    return output;
}

// 모션 벡터용 두 clip 위치: jitter 없는 지금 행렬 × 지금 world × 지금 위치, 앞 행렬 × 앞 world × 앞 위치.
void SkinnedMotionClips(float3 position, float3 previousPosition, float4x4 world, out float4 currentClip, out float4 previousClip)
{
    const float4x4 previousWorld = LoadPreviousWorld(g_draw.objectBase);
    currentClip = mul(mul(float4(position, 1.0f), world), g_frame.motionViewProjection);
    previousClip = mul(mul(float4(previousPosition, 1.0f), previousWorld), g_frame.previousViewProjection);
}

VSOutput VSGBuffer(SkinnedInput input)
{
    const ObjectData object = LoadObject(g_draw.objectBase);
    return SkinnedVertex(input.position, input.normal, input.tangent, input.uv, object.world);
}

VSOutputMotion VSGBufferMotion(SkinnedMotionInput input)
{
    const ObjectData object = LoadObject(g_draw.objectBase);
    VSOutputMotion output;
    output.base = SkinnedVertex(input.position, input.normal, input.tangent, input.uv, object.world);
    SkinnedMotionClips(input.position, input.previousPosition, object.world, output.currentClip, output.previousClip);
    return output;
}

ObjectMotionOutput VSObjectMotion(SkinnedMotionInput input)
{
    const ObjectData object = LoadObject(g_draw.objectBase);
    ObjectMotionOutput output;
    output.position = SkinnedClipPosition(input.position, object.world);
    SkinnedMotionClips(input.position, input.previousPosition, object.world, output.currentClip, output.previousClip);
    return output;
}
