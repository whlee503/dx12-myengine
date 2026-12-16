// G-buffer 패스 (M5-1, 결정 0033). 포워드 씬 패스와 같은 루트 시그니처, 정점 셰이더, 머티리얼을 쓰고 조명 대신 표면 값을 쓴다.
// 레이아웃은 GBufferCommon.hlsli. 노멀 인코딩마다 진입점이 따로다 (PSO가 레이아웃마다 다르므로 분기 대신 상수로 특수화한다).
#include "SceneCommon.hlsli"
#include "GBufferCommon.hlsli"
#include "MotionCommon.hlsli"

struct GBufferOutput
{
    float4 gbuffer0 : SV_Target0;
    float4 gbuffer1 : SV_Target1;
    float4 gbuffer2 : SV_Target2;
};

VSOutput VSMain(VSInput input)
{
    return SceneVertex(input);
}

// 모션 벡터를 G-buffer 패스에서 함께 쓰는 비교안 (M5-4, --motion-vectors gbuffer, 결정 0039). 네 번째 타깃 R16G16_FLOAT.
// 씬 노드는 움직이지 않으므로 앞 프레임 월드 행렬은 지금과 같다 (오브젝트 모션은 없다).
struct VSOutputMotion
{
    VSOutput base;
    float4 currentClip : TEXCOORD1;
    float4 previousClip : TEXCOORD2;
};

struct GBufferMotionOutput
{
    float4 gbuffer0 : SV_Target0;
    float4 gbuffer1 : SV_Target1;
    float4 gbuffer2 : SV_Target2;
    float2 velocity : SV_Target3;
};

VSOutputMotion VSMainMotion(VSInput input)
{
    VSOutputMotion output;
    output.base = SceneVertex(input);
    const ObjectData object = LoadObject(g_draw.objectBase);
    const float4 worldPosition = mul(float4(input.position, 1.0f), object.world);
    output.currentClip = mul(worldPosition, g_frame.motionViewProjection);
    output.previousClip = mul(worldPosition, g_frame.previousViewProjection);
    return output;
}

GBufferOutput WriteGBuffer(VSOutput input, bool frontFace, bool alphaTest, uint encoding)
{
    const MaterialData material = LoadMaterial();
    const float2 dx = ddx(input.uv);
    const float2 dy = ddy(input.uv);

    const float4 baseColor = SurfaceBaseColor(input, material, dx, dy);
    if (alphaTest)
    {
        clip(baseColor.a - material.alphaCutoff);
    }
    float3 normal = SurfaceNormal(input, material, frontFace, dx, dy);
    // Sponza 일부 정점은 탄젠트가 0이라 노멀 맵 식이 NaN을 낸다 (normalize(0)). NaN은 인코딩마다 다른 노멀로 디코드되므로
    // (oct는 (0,0,-1), xyz UNORM은 (-1,-1,-1)/√3, half는 NaN 그대로) 정점 노멀로 바꾼다. 포워드(Scene.hlsl)는 M4 그대로 둔다.
    if (any(isnan(normal)) || any(isinf(normal)))
    {
        normal = normalize(input.normal);
        if ((material.flags & kMaterialFlagDoubleSided) != 0 && !frontFace)
        {
            normal = -normal;
        }
        if (any(isnan(normal)))
        {
            normal = float3(0.0f, 1.0f, 0.0f);
        }
    }

    // glTF metal-rough: 텍스처 G = roughness, B = metallic (선형), factor를 곱한다.
    float metallic = material.metallicFactor;
    float roughness = material.roughnessFactor;
    if (material.metallicRoughnessTexture != kInvalidDescriptorIndex)
    {
        const float4 mr = SampleTexture(material.metallicRoughnessTexture, (material.samplers >> 4) & 3u, input.uv, dx, dy);
        roughness *= mr.g;
        metallic *= mr.b;
    }
    // glTF occlusion: 1 + strength * (R - 1).
    float occlusion = 1.0f;
    if (material.occlusionTexture != kInvalidDescriptorIndex)
    {
        const float sampled = SampleTexture(material.occlusionTexture, (material.samplers >> 6) & 3u, input.uv, dx, dy).r;
        occlusion = 1.0f + material.occlusionStrength * (sampled - 1.0f);
    }

    GBufferOutput output;
    output.gbuffer0 = float4(baseColor.rgb, occlusion);
    output.gbuffer1 = EncodeNormal(normal, encoding);
    output.gbuffer2 = float4(saturate(metallic), saturate(roughness), 0.0f, kShadingModelDefaultLit / 255.0f);
    return output;
}

// 불투명은 discard가 없어 이른 깊이 검사가 그대로 동작한다. 알파 테스트는 glTF MASK (BLEND도 아직 여기로).
GBufferOutput PSOpaqueOct(VSOutput input, bool frontFace : SV_IsFrontFace) { return WriteGBuffer(input, frontFace, false, kNormalEncodingOct); }
GBufferOutput PSMaskedOct(VSOutput input, bool frontFace : SV_IsFrontFace) { return WriteGBuffer(input, frontFace, true, kNormalEncodingOct); }
GBufferOutput PSOpaqueXyzUnorm(VSOutput input, bool frontFace : SV_IsFrontFace) { return WriteGBuffer(input, frontFace, false, kNormalEncodingXyzUnorm); }
GBufferOutput PSMaskedXyzUnorm(VSOutput input, bool frontFace : SV_IsFrontFace) { return WriteGBuffer(input, frontFace, true, kNormalEncodingXyzUnorm); }
GBufferOutput PSOpaqueXyzFloat(VSOutput input, bool frontFace : SV_IsFrontFace) { return WriteGBuffer(input, frontFace, false, kNormalEncodingXyzFloat); }
GBufferOutput PSMaskedXyzFloat(VSOutput input, bool frontFace : SV_IsFrontFace) { return WriteGBuffer(input, frontFace, true, kNormalEncodingXyzFloat); }

GBufferMotionOutput WriteGBufferMotion(VSOutputMotion input, bool frontFace, bool alphaTest, uint encoding)
{
    const GBufferOutput gbuffer = WriteGBuffer(input.base, frontFace, alphaTest, encoding);
    GBufferMotionOutput output;
    output.gbuffer0 = gbuffer.gbuffer0;
    output.gbuffer1 = gbuffer.gbuffer1;
    output.gbuffer2 = gbuffer.gbuffer2;
    output.velocity = MotionFromClips(input.currentClip, input.previousClip);
    return output;
}

GBufferMotionOutput PSOpaqueOctMotion(VSOutputMotion input, bool frontFace : SV_IsFrontFace) { return WriteGBufferMotion(input, frontFace, false, kNormalEncodingOct); }
GBufferMotionOutput PSMaskedOctMotion(VSOutputMotion input, bool frontFace : SV_IsFrontFace) { return WriteGBufferMotion(input, frontFace, true, kNormalEncodingOct); }
GBufferMotionOutput PSOpaqueXyzUnormMotion(VSOutputMotion input, bool frontFace : SV_IsFrontFace) { return WriteGBufferMotion(input, frontFace, false, kNormalEncodingXyzUnorm); }
GBufferMotionOutput PSMaskedXyzUnormMotion(VSOutputMotion input, bool frontFace : SV_IsFrontFace) { return WriteGBufferMotion(input, frontFace, true, kNormalEncodingXyzUnorm); }
GBufferMotionOutput PSOpaqueXyzFloatMotion(VSOutputMotion input, bool frontFace : SV_IsFrontFace) { return WriteGBufferMotion(input, frontFace, false, kNormalEncodingXyzFloat); }
GBufferMotionOutput PSMaskedXyzFloatMotion(VSOutputMotion input, bool frontFace : SV_IsFrontFace) { return WriteGBufferMotion(input, frontFace, true, kNormalEncodingXyzFloat); }
