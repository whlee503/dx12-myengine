// 캐스케이드 섀도우 깊이 패스 (M5-3, 결정 0038). 메시 패스와 같은 루트 시그니처를 쓴다 (MeshCommon.hlsli).
// g_frame.viewProjection은 캐스케이드의 월드 → 섀도우 clip(직교) 행렬이다. 캐스케이드마다 프레임 상수를 따로 올린다.
//   VSShadow        위치와 uv만 넘긴다
//   PSShadowMasked  glTF MASK 머티리얼의 알파 테스트 (불투명은 픽셀 셰이더 없이 깊이만 쓴다)
#include "SceneCommon.hlsli"

struct ShadowVSOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

ShadowVSOutput VSShadow(VSInput input)
{
    const ObjectData object = LoadObject(g_draw.objectBase);
    const float4 worldPosition = mul(float4(input.position, 1.0f), object.world);
    ShadowVSOutput output;
    output.position = mul(worldPosition, g_frame.viewProjection);
    output.uv = input.uv;
    return output;
}

void PSShadowMasked(ShadowVSOutput input)
{
    const MaterialData material = LoadMaterial();
    float alpha = material.baseColorFactor.a;
    if (material.baseColorTexture != kInvalidDescriptorIndex)
    {
        alpha *= SampleTexture(material.baseColorTexture, material.samplers & 3u, input.uv, ddx(input.uv), ddy(input.uv)).a;
    }
    clip(alpha - material.alphaCutoff);
}
