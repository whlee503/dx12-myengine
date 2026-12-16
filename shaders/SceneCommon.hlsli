// glTF 씬 패스의 공용 부분: 머티리얼, 정점 입출력, 텍스처 샘플, 노멀 맵. 포워드(Scene.hlsl)와 G-buffer(GBuffer.hlsl)가 같이 쓴다.
// 루트 시그니처는 Mesh.hlsl과 같다 (MeshCommon.hlsli, 결정 0018). 머티리얼은 g_draw.materialBufferIndex의
// StructuredBuffer<MaterialData>에서 g_draw.materialIndex번째를 읽는다. C++ 쪽: src/Renderer/GpuScene.h
//
// M5-1에서 Scene.hlsl에서 옮겼다. 식은 그대로다 (포워드 경로가 main과 픽셀 차이 0이어야 한다, 결정 0034).
#ifndef SCENE_COMMON_HLSLI
#define SCENE_COMMON_HLSLI

#include "MeshCommon.hlsli"
// MaterialData, kMaterialFlag* (M6-3에서 RT hit 조회와 같이 쓰려고 옮겼다).
#include "MaterialCommon.hlsli"

struct VSInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv : TEXCOORD0;
};

struct VSOutput
{
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv : TEXCOORD0;
};

MaterialData LoadMaterial()
{
    // 인덱스는 draw 안에서 균일하다 (루트 상수).
    StructuredBuffer<MaterialData> materials = ResourceDescriptorHeap[g_draw.materialBufferIndex];
    return materials[g_draw.materialIndex];
}

// 기울기를 미리 구해 넘긴다. 샘플러를 고르는 분기 안에서 Sample을 부르면 컴파일러가 균일한 흐름인지 알 수 없다.
float4 SampleTexture(uint index, uint samplerSlot, float2 uv, float2 dx, float2 dy)
{
    Texture2D<float4> texture = ResourceDescriptorHeap[index];
    switch (samplerSlot)
    {
    case 1: return texture.SampleGrad(g_anisotropicWrap, uv, dx, dy);
    case 2: return texture.SampleGrad(g_linearClamp, uv, dx, dy);
    case 3: return texture.SampleGrad(g_pointClamp, uv, dx, dy);
    default: return texture.SampleGrad(g_linearWrap, uv, dx, dy);
    }
}

VSOutput SceneVertex(VSInput input)
{
    // 씬 패스는 draw마다 objectBase에 메시 노드 번호를 넣고 인스턴스 하나로 그린다.
    const ObjectData object = LoadObject(g_draw.objectBase);
    const float4 worldPosition = mul(float4(input.position, 1.0f), object.world);

    VSOutput output;
    output.position = mul(worldPosition, g_frame.viewProjection);
    // 균등 스케일만 가정한다 (ObjectData 주석). Sponza 노드 스케일은 0.008 균등이다.
    output.normal = mul(float4(input.normal, 0.0f), object.world).xyz;
    output.tangent = float4(mul(float4(input.tangent.xyz, 0.0f), object.world).xyz, input.tangent.w);
    output.uv = input.uv;
    return output;
}

// 베이스 컬러 (factor × 텍스처). 알파 테스트는 호출한 쪽이 한다.
float4 SurfaceBaseColor(VSOutput input, MaterialData material, float2 dx, float2 dy)
{
    float4 baseColor = material.baseColorFactor;
    if (material.baseColorTexture != kInvalidDescriptorIndex)
    {
        baseColor *= SampleTexture(material.baseColorTexture, material.samplers & 3u, input.uv, dx, dy);
    }
    return baseColor;
}

// 월드 공간 셰이딩 노멀 (양면 뒤집기 + 노멀 맵).
float3 SurfaceNormal(VSOutput input, MaterialData material, bool frontFace, float2 dx, float2 dy)
{
    float3 normal = normalize(input.normal);
    // 양면 머티리얼의 뒷면은 노멀을 뒤집는다 (컬링을 끈 PSO로 그린다).
    if ((material.flags & kMaterialFlagDoubleSided) != 0 && !frontFace)
    {
        normal = -normal;
    }
    if (material.normalTexture != kInvalidDescriptorIndex)
    {
        // 탄젠트 공간 노멀 (glTF: +Y가 텍스처 위). bitangent = cross(N, T) * w (SceneData.h, MeshUtil.h).
        float3 tangentNormal = SampleTexture(material.normalTexture, (material.samplers >> 2) & 3u, input.uv, dx, dy).xyz * 2.0f - 1.0f;
        tangentNormal.xy *= material.normalScale;
        const float3 tangent = normalize(input.tangent.xyz - normal * dot(normal, input.tangent.xyz));
        const float3 bitangent = cross(normal, tangent) * input.tangent.w;
        normal = normalize(tangentNormal.x * tangent + tangentNormal.y * bitangent + tangentNormal.z * normal);
    }
    return normal;
}

#endif
