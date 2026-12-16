// 머티리얼 버퍼의 원소 (StructuredBuffer<MaterialData>). C++ 쪽: src/Renderer/GpuScene.h (GpuScene::MaterialData).
// 씬 래스터 패스(SceneCommon.hlsli)와 RT hit 조회(RayTracingCommon.hlsli, M6-3)가 같이 쓴다. M6-3에서 SceneCommon.hlsli에서 옮겼다.
#ifndef MATERIAL_COMMON_HLSLI
#define MATERIAL_COMMON_HLSLI

struct MaterialData
{
    float4 baseColorFactor;
    uint baseColorTexture;          // bindless SRV 인덱스, 없으면 0xFFFFFFFF
    uint normalTexture;
    uint metallicRoughnessTexture;  // G = roughness, B = metallic (glTF). 포워드는 읽지 않는다, G-buffer가 읽는다 (M5-1)
    uint occlusionTexture;          // R. 포워드는 읽지 않는다, G-buffer가 읽는다 (M5-1)
    float alphaCutoff;
    float normalScale;
    float metallicFactor;
    float roughnessFactor;
    uint samplers;                  // 슬롯마다 2비트 static sampler 번호: baseColor, normal, metallicRoughness, occlusion
    uint flags;                     // GpuScene::kMaterialFlag*
    float occlusionStrength;        // glTF occlusionTexture.strength (M5-1)
    uint padding;
};

static const uint kMaterialFlagDoubleSided = 1u << 1;

#endif
