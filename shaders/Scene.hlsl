// glTF 씬 포워드 패스 (M4 경로, --render-path forward): 베이스 컬러 텍스처, 노멀 맵, 알파 테스트, 양면.
// 조명은 방향광 하나의 램버트 + 고정 앰비언트. 디퍼드 PBR 경로는 GBuffer.hlsl, DeferredLighting.hlsl (M5-1).
// 머티리얼, 정점, 노멀 맵은 SceneCommon.hlsli (M5-1에서 옮겼다. 식은 그대로).
#include "SceneCommon.hlsli"

VSOutput VSMain(VSInput input)
{
    return SceneVertex(input);
}

float4 Shade(VSOutput input, bool frontFace, bool alphaTest)
{
    const MaterialData material = LoadMaterial();
    const float2 dx = ddx(input.uv);
    const float2 dy = ddy(input.uv);

    const float4 baseColor = SurfaceBaseColor(input, material, dx, dy);
    if (alphaTest)
    {
        clip(baseColor.a - material.alphaCutoff);
    }

    const float3 normal = SurfaceNormal(input, material, frontFace, dx, dy);

    const float diffuse = saturate(dot(normal, -g_frame.lightDirection));
    const float ambient = 0.25f;
    return float4(baseColor.rgb * (ambient + (1.0f - ambient) * diffuse), 1.0f);
}

// 불투명. discard가 없어 이른 깊이 검사가 그대로 동작한다.
float4 PSOpaque(VSOutput input, bool frontFace : SV_IsFrontFace) : SV_Target
{
    return Shade(input, frontFace, false);
}

// 알파 테스트 (glTF MASK. BLEND도 아직 여기로 그린다).
float4 PSMasked(VSOutput input, bool frontFace : SV_IsFrontFace) : SV_Target
{
    return Shade(input, frontFace, true);
}
