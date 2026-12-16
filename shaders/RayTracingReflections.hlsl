// RT 반사 (M6-4, 결정 0046). 정점 셰이더는 DeferredLighting.hlsl의 VSFullscreen.
//   CSRtReflections        G-buffer(노멀, metallic, roughness) + 깊이에서 반사 광선 하나를 inline RayQuery로 쏜다. 맞힌 삼각형의
//                          머티리얼·uv·노멀을 bindless 인덱스로 찾아 셰이딩한다 (RayTracingCommon.hlsli). 결과는 반사 텍스처
//                          (rgb = 들어오는 빛, a = hit 거리, RtReflectionCommon.hlsli). 전체 또는 절반 해상도.
//   PSReflectionComposite  라이팅 뒤 합성: SceneColorHDR에 가산 블렌드로 (반사 항 − 라이팅이 넣은 앰비언트 반사)를 더한다.
//   PSReflectionView       --debug-view reflection: 반사 텍스처 × 반사 가중을 HDR에 덮어쓴다 (톤매핑을 거친다).
//
// 루트 시그니처 (RayTracingPasses::CreateRootSignature와 같다. 플래그 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED)
//   0: 루트 CBV  b0  RtReflectionConstants (업로드 링, 프레임마다)
//   1: 루트 상수 b1  RtReflectionResources (DWORD 8개: 이 프레임 transient의 bindless 인덱스와 크기)
//   static sampler s0~s3: 머티리얼 텍스처 (MeshPass s0~s3과 같은 순서: 선형 wrap, 비등방 wrap, 선형 clamp, 점 clamp)
#include "GBufferCommon.hlsli"
#include "RayTracingCommon.hlsli"
#include "RtReflectionCommon.hlsli"

struct RtReflectionResources
{
    uint gbuffer0;
    uint gbuffer1;
    uint gbuffer2;
    uint depth;
    uint reflection;       // 반사 텍스처 SRV (합성)
    uint reflectionOutput; // 반사 텍스처 UAV (반사 패스)
    uint width;            // 화면 크기 (반사 텍스처는 >> resolutionShift)
    uint height;
};

ConstantBuffer<RtReflectionConstants> g_constants : register(b0);
ConstantBuffer<RtReflectionResources> g_resources : register(b1);
SamplerState g_linearWrap : register(s0);
SamplerState g_anisotropicWrap : register(s1);
SamplerState g_linearClamp : register(s2);
SamplerState g_pointClamp : register(s3);

struct FullscreenOutput
{
    float4 position : SV_Position;
};

RtSceneBuffers SceneBuffers()
{
    RtSceneBuffers buffers;
    buffers.geometryTable = g_constants.geometryTable;
    buffers.vertexBuffer = g_constants.vertexBuffer;
    buffers.indexBuffer = g_constants.indexBuffer;
    buffers.materialBuffer = g_constants.materialBuffer;
    return buffers;
}

// compute와 광선 hit에는 미분이 없어 밉을 직접 고른다 (밉 0 또는 ray cone, 결정 0046).
float4 SampleMaterialTexture(uint index, uint samplerSlot, float2 uv, float lod)
{
    Texture2D<float4> texture = ResourceDescriptorHeap[NonUniformResourceIndex(index)];
    switch (samplerSlot)
    {
    case 1: return texture.SampleLevel(g_anisotropicWrap, uv, lod);
    case 2: return texture.SampleLevel(g_linearClamp, uv, lod);
    case 3: return texture.SampleLevel(g_pointClamp, uv, lod);
    default: return texture.SampleLevel(g_linearWrap, uv, lod);
    }
}

// ray cone 밉 (Akenine-Möller et al. 2019, "Texture Level of Detail Strategies for Real-Time Ray Tracing").
// lod = 0.5 log2(텍셀 넓이 / 월드 넓이) + log2(원뿔 폭 / |cos|). 텍스처 크기는 텍스처마다 다르므로 여기서 더한다.
float TextureLod(uint index, float baseLod)
{
    if ((g_constants.flags & kRtReflectionFlagRayCone) == 0)
    {
        return 0.0f; // 밉 0
    }
    Texture2D<float4> texture = ResourceDescriptorHeap[NonUniformResourceIndex(index)];
    uint width;
    uint height;
    uint levels;
    texture.GetDimensions(0, width, height, levels);
    return max(baseLod + 0.5f * log2(float(width) * float(height)), 0.0f);
}

// non-opaque 후보를 받아들이나 (G-buffer의 clip(a - cutoff)와 같은 기준, 밉 0. RT 섀도우 0045와 같다).
bool AlphaTestPasses(uint geometry, uint primitive, float2 barycentrics)
{
    const RtSceneBuffers buffers = SceneBuffers();
    const RtGeometryRecord record = RtLoadGeometry(buffers, geometry);
    const MaterialData material = RtLoadMaterial(buffers, record.materialIndex);
    float alpha = material.baseColorFactor.a;
    if (material.baseColorTexture != kRtInvalidIndex)
    {
        const float2 uv = RtHitUv(buffers, record, primitive, barycentrics);
        alpha *= SampleMaterialTexture(material.baseColorTexture, material.samplers & 3u, uv, 0.0f).a;
    }
    return alpha >= material.alphaCutoff;
}

// hit 지점에서 빛 쪽으로 가림 여부 (1 = 빛을 받음). RT 섀도우(0045)의 TraceShadowRay와 같은 플래그·알파 테스트.
float TraceVisibility(float3 origin, float3 direction)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0f;
    ray.TMax = g_constants.rayMax;
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_constants.tlas];
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(tlas, g_constants.rayFlags, 0xFF, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE
            && AlphaTestPasses(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                query.CandidateTriangleBarycentrics()))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    return query.CommittedStatus() == COMMITTED_NOTHING ? 1.0f : 0.0f;
}

// 노멀 n 둘레의 정규 직교 기저 (Duff et al. 2017).
void OrthonormalBasis(float3 n, out float3 t, out float3 b)
{
    const float s = n.z >= 0.0f ? 1.0f : -1.0f;
    const float a = -1.0f / (s + n.z);
    const float c = n.x * n.y * a;
    t = float3(1.0f + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

// GGX 보이는 노멀 분포(VNDF) 표본 (Heitz 2018). ve는 접공간 시선 (z = 노멀), 결과는 접공간 미세면 노멀.
float3 SampleGgxVndf(float3 ve, float alpha, float2 u)
{
    const float3 vh = normalize(float3(alpha * ve.x, alpha * ve.y, ve.z));
    const float lensq = vh.x * vh.x + vh.y * vh.y;
    const float3 t1 = lensq > 0.0f ? float3(-vh.y, vh.x, 0.0f) * rsqrt(lensq) : float3(1.0f, 0.0f, 0.0f);
    const float3 t2 = cross(vh, t1);
    const float r = sqrt(u.x);
    const float phi = 2.0f * kPi * u.y;
    const float p1 = r * cos(phi);
    float p2 = r * sin(phi);
    const float s = 0.5f * (1.0f + vh.z);
    p2 = (1.0f - s) * sqrt(1.0f - p1 * p1) + s * p2;
    const float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0.0f, 1.0f - p1 * p1 - p2 * p2)) * vh;
    return normalize(float3(alpha * nh.x, alpha * nh.y, max(0.0f, nh.z)));
}

// hit 지점의 직접광(디렉셔널 하나, Lambert + GGX, 섀도우 광선 옵션) + 고정 앰비언트. 씬 hit과 동적 hit이 같이 쓴다.
// normal은 셰이딩 노멀, geometricNormal은 광선 쪽을 향한 기하 노멀 (섀도우 광선 원점 오프셋 방향).
float3 ShadeHitSurface(float3 baseColor, float metallic, float perceptualRoughness, float3 normal, float3 geometricNormal, float3 rayOrigin,
    float3 rayDirection, float hitT)
{
    const float3 position = rayOrigin + rayDirection * hitT;
    const float3 L = -g_constants.lightDirection;
    const float3 V = -rayDirection;
    const float NoL = saturate(dot(normal, L));
    float visibility = 1.0f;
    if ((g_constants.flags & kRtReflectionFlagHitShadows) != 0 && NoL > 0.0f)
    {
        // 원점 오프셋: 카메라에서 이 점까지 광선 길이의 픽셀 크기 배수 (0045와 같은 식, 기하 노멀 방향).
        const float distance = length(rayOrigin - g_constants.cameraPosition) + hitT;
        const float offset = max(g_constants.offsetMin, distance * g_constants.offsetPerMeter);
        visibility = TraceVisibility(position + geometricNormal * offset, L);
    }

    const float3 H = normalize(V + L);
    const float NoV = max(dot(normal, V), 1e-4f);
    const float NoH = saturate(dot(normal, H));
    const float VoH = saturate(dot(V, H));
    const float alpha = perceptualRoughness * perceptualRoughness;
    const float3 f0 = lerp(0.04f.xxx, baseColor, metallic);
    const float3 diffuseColor = baseColor * (1.0f - metallic);
    const float3 specularDirect = D_GGX(NoH, alpha) * V_SmithGGXCorrelated(NoV, NoL, alpha) * F_Schlick(f0, VoH);
    const float3 radiance = g_constants.lightColor * NoL * visibility;
    const float3 ambient = (diffuseColor + EnvBRDFApprox(f0, perceptualRoughness, NoV)) * g_constants.ambientColor;
    return (diffuseColor / kPi + specularDirect) * radiance + ambient;
}

// 맞힌 삼각형의 셰이딩: 베이스 컬러·metal-rough 텍스처, 보간한 정점 노멀(인스턴스 트랜스폼의 역전치), 직접광(섀도우 광선 옵션) +
// 고정 앰비언트. 노멀 맵과 occlusion 텍스처는 읽지 않는다. coneWidth는 hit 지점의 ray cone 폭 (m).
// buffers·record는 씬 표(ShadeHit) 또는 스킨드 동적 인스턴스(ShadeDynamicHit, M10-3)의 것이다.
float3 ShadeMaterialHit(RtSceneBuffers buffers, RtGeometryRecord record, uint primitive, float2 barycentrics, float3x4 objectToWorld,
    float3x4 worldToObject, float3 rayOrigin, float3 rayDirection, float hitT, float coneWidth)
{
    const MaterialData material = RtLoadMaterial(buffers, record.materialIndex);
    const RtTriangleAttributes tri = RtLoadTriangle(buffers, record, primitive);
    const float3 bary = float3(1.0f - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);

    // 기하 노멀 (월드): 오브젝트 공간 변을 트랜스폼한 외적. 광선 쪽을 향하게 뒤집는다.
    const float3x3 linearPart = (float3x3)objectToWorld;
    const float3 e1 = mul(linearPart, tri.position[1] - tri.position[0]);
    const float3 e2 = mul(linearPart, tri.position[2] - tri.position[0]);
    const float3 crossWorld = cross(e1, e2);
    const float worldArea2 = length(crossWorld);
    float3 geometricNormal = crossWorld / max(worldArea2, 1e-20f);
    if (dot(geometricNormal, rayDirection) > 0.0f)
    {
        geometricNormal = -geometricNormal;
    }
    // 셰이딩 노멀: 보간 → 역전치(월드 → 오브젝트 3x3을 왼쪽에서 곱하는 것과 같다) → 기하 노멀 쪽으로.
    const float3 objectNormal = tri.normal[0] * bary.x + tri.normal[1] * bary.y + tri.normal[2] * bary.z;
    float3 normal = normalize(mul(objectNormal, (float3x3)worldToObject));
    if (dot(normal, geometricNormal) < 0.0f)
    {
        normal = -normal;
    }
    const float2 uv = tri.uv[0] * bary.x + tri.uv[1] * bary.y + tri.uv[2] * bary.z;

    // ray cone: 텍스처와 무관한 부분 (uv 넓이 / 월드 넓이, 원뿔 폭 / 입사각). 텍스처마다 크기 항을 더한다.
    float baseLod = 0.0f;
    if ((g_constants.flags & kRtReflectionFlagRayCone) != 0)
    {
        const float2 duv1 = tri.uv[1] - tri.uv[0];
        const float2 duv2 = tri.uv[2] - tri.uv[0];
        const float uvArea2 = abs(duv1.x * duv2.y - duv2.x * duv1.y);
        const float cosine = max(abs(dot(rayDirection, geometricNormal)), 1e-3f);
        baseLod = 0.5f * log2(max(uvArea2, 1e-20f) / max(worldArea2, 1e-20f)) + log2(max(coneWidth, 1e-6f) / cosine);
    }

    float4 baseColor = material.baseColorFactor;
    if (material.baseColorTexture != kRtInvalidIndex)
    {
        baseColor *= SampleMaterialTexture(material.baseColorTexture, material.samplers & 3u, uv, TextureLod(material.baseColorTexture, baseLod));
    }
    float metallic = material.metallicFactor;
    float roughness = material.roughnessFactor;
    if (material.metallicRoughnessTexture != kRtInvalidIndex)
    {
        const float4 mr = SampleMaterialTexture(material.metallicRoughnessTexture, (material.samplers >> 4) & 3u, uv,
            TextureLod(material.metallicRoughnessTexture, baseLod));
        roughness *= mr.g;
        metallic *= mr.b;
    }
    metallic = saturate(metallic);
    const float perceptualRoughness = max(saturate(roughness), kMinRoughness);
    return ShadeHitSurface(baseColor.rgb, metallic, perceptualRoughness, normal, geometricNormal, rayOrigin, rayDirection, hitT);
}

// 씬 인스턴스 hit: geometry 번호 = InstanceID + GeometryIndex (결정 0042).
float3 ShadeHit(uint geometry, uint primitive, float2 barycentrics, float3x4 objectToWorld, float3x4 worldToObject, float3 rayOrigin,
    float3 rayDirection, float hitT, float coneWidth)
{
    const RtSceneBuffers buffers = SceneBuffers();
    const RtGeometryRecord record = RtLoadGeometry(buffers, geometry);
    return ShadeMaterialHit(buffers, record, primitive, barycentrics, objectToWorld, worldToObject, rayOrigin, rayDirection, hitT, coneWidth);
}

// 동적 인스턴스(InstanceID 비트 23, M9-5 결정 0064, M10-3 결정 0075)의 hit 셰이딩. 동적 번호(InstanceID 하위 23비트)로 그 프레임
// 동적 인스턴스 표(RtDynamicInstance)를 읽어 메시 종류의 표·정점·인덱스를 얻는다. geometry는 그 표의 GeometryIndex 번호다.
// - 큐브(kRtDynamicInstanceFlagObjectColor): 래스터 G-buffer(MeshDeferred.hlsl)와 같은 값: 오브젝트 색, roughness 0.6, metallic 0,
//   텍스처 없음. 노멀은 ShadeHit과 같은 식 (큐브는 면 노멀이라 기하 노멀과 같다).
// - 스킨드: 정점은 그 프레임 스킨드 정점 풀의 프록시 자리(vertexBase), 머티리얼은 메시 GpuScene의 MaterialData (래스터 SkinnedMesh.hlsl과
//   같은 G-buffer 머티리얼). 셰이딩은 씬 hit(ShadeMaterialHit)과 같다.
static const float kDynamicHitRoughness = 0.6f; // MeshDeferred.hlsl kDynamicMeshRoughness
static const uint kDynamicObjectColorOffset = 64; // ObjectData (MeshCommon.hlsli): world 64 B 뒤 color

float3 ShadeDynamicHit(uint dynamicIndex, uint geometryIndex, uint primitive, float2 barycentrics, float3x4 objectToWorld,
    float3x4 worldToObject, float3 rayOrigin, float3 rayDirection, float hitT, float coneWidth)
{
    const RtDynamicInstance instance = RtLoadDynamicInstance(g_constants.dynamicInstanceBuffer, g_constants.dynamicInstanceOffset, dynamicIndex);
    RtSceneBuffers buffers;
    buffers.geometryTable = instance.geometryTable;
    buffers.vertexBuffer = instance.vertexBuffer;
    buffers.indexBuffer = instance.indexBuffer;
    buffers.materialBuffer = instance.materialBuffer;
    RtGeometryRecord record = RtLoadGeometry(buffers, geometryIndex);
    record.baseVertex += instance.vertexBase;
    if ((instance.flags & kRtDynamicInstanceFlagObjectColor) == 0)
    {
        return ShadeMaterialHit(buffers, record, primitive, barycentrics, objectToWorld, worldToObject, rayOrigin, rayDirection, hitT, coneWidth);
    }
    const RtTriangleAttributes tri = RtLoadTriangle(buffers, record, primitive);
    const float3 bary = float3(1.0f - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);

    const float3x3 linearPart = (float3x3)objectToWorld;
    const float3 e1 = mul(linearPart, tri.position[1] - tri.position[0]);
    const float3 e2 = mul(linearPart, tri.position[2] - tri.position[0]);
    float3 geometricNormal = normalize(cross(e1, e2));
    if (dot(geometricNormal, rayDirection) > 0.0f)
    {
        geometricNormal = -geometricNormal;
    }
    const float3 objectNormal = tri.normal[0] * bary.x + tri.normal[1] * bary.y + tri.normal[2] * bary.z;
    float3 normal = normalize(mul(objectNormal, (float3x3)worldToObject));
    if (dot(normal, geometricNormal) < 0.0f)
    {
        normal = -normal;
    }

    ByteAddressBuffer objects = ResourceDescriptorHeap[g_constants.dynamicInstanceBuffer];
    const float4 color = objects.Load<float4>(instance.objectOffset + kDynamicObjectColorOffset);
    return ShadeHitSurface(color.rgb, 0.0f, kDynamicHitRoughness, normal, geometricNormal, rayOrigin, rayDirection, hitT);
}

[numthreads(8, 8, 1)]
void CSRtReflections(uint3 id : SV_DispatchThreadID)
{
    const uint shift = g_constants.resolutionShift;
    const uint2 size = uint2(g_resources.width, g_resources.height);
    const uint2 outputSize = (size + (1u << shift) - 1u) >> shift;
    if (any(id.xy >= outputSize))
    {
        return;
    }
    RWTexture2D<float4> output = ResourceDescriptorHeap[g_resources.reflectionOutput];
    // 절반 해상도는 2x2 블록의 왼쪽 위 픽셀 하나로 쏜다 (합성은 같은 블록의 네 픽셀이 이 값을 읽는다).
    const uint2 pixel = min(id.xy << shift, size - 1u);

    Texture2D<float> depthTexture = ResourceDescriptorHeap[g_resources.depth];
    const float depth = depthTexture.Load(int3(pixel, 0));
    const bool background = g_constants.reversedZ != 0 ? depth <= 0.0f : depth >= 1.0f;
    if (background)
    {
        output[id.xy] = 0.0f; // 광선 없음 (a = 0)
        return;
    }
    Texture2D<float4> gbuffer1 = ResourceDescriptorHeap[g_resources.gbuffer1];
    Texture2D<float4> gbuffer2 = ResourceDescriptorHeap[g_resources.gbuffer2];
    const float3 normal = DecodeNormal(gbuffer1.Load(int3(pixel, 0)), g_constants.normalEncoding);
    const float4 g2 = gbuffer2.Load(int3(pixel, 0));
    float metallic = g2.r;
    float perceptualRoughness = max(g2.g, kMinRoughness);
    RtReflectionOverride(g_constants, normal, metallic, perceptualRoughness);
    if (RtReflectionWeight(g_constants, perceptualRoughness) <= 0.0f)
    {
        output[id.xy] = 0.0f; // 거친 표면: 합성이 앰비언트를 쓴다
        return;
    }

    // 라이팅과 같은 위치 복원 (픽셀 중심 NDC + 깊이 → jitter 포함 역 viewProjection). reversed-Z도 역행렬이 그대로 맞다.
    const float2 uv = (float2(pixel) + 0.5f) / float2(size);
    const float4 world = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), g_constants.inverseViewProjection);
    const float3 position = world.xyz / world.w;
    const float3 toCamera = g_constants.cameraPosition - position;
    const float cameraDistance = length(toCamera);
    const float3 V = toCamera / cameraDistance;

    float3 direction = reflect(-V, normal);
    if ((g_constants.flags & kRtReflectionFlagGgx) != 0)
    {
        // GGX VNDF 표본 1 spp: 미세면 노멀 하나를 골라 그 면으로 반사한다. 노이즈는 M6-5 디노이즈가 맡는다.
        float3 t;
        float3 b;
        OrthonormalBasis(normal, t, b);
        const float3 ve = float3(dot(V, t), dot(V, b), max(dot(V, normal), 1e-4f));
        const float alpha = perceptualRoughness * perceptualRoughness;
        const float3 h = SampleGgxVndf(ve, alpha, RtRandom2(pixel, g_constants.frameIndex));
        const float3 sampled = reflect(-V, t * h.x + b * h.y + normal * h.z);
        direction = dot(sampled, normal) > 0.0f ? sampled : direction; // 면 아래로 가는 표본은 거울 방향으로
    }

    // 원점 오프셋: RT 섀도우(0045)와 같이 카메라 거리 × 픽셀 각, 셰이딩 노멀 방향.
    RayDesc ray;
    ray.Origin = position + normal * max(g_constants.offsetMin, cameraDistance * g_constants.offsetPerMeter);
    ray.Direction = direction;
    ray.TMin = 0.0f;
    ray.TMax = g_constants.rayMax;
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_constants.tlas];
    // 가장 가까운 hit. 불투명은 바로 commit되고 non-opaque(알파 테스트)는 후보 루프에서 거른다 (0045와 같은 기준).
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(tlas, g_constants.rayFlags, 0xFF, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE
            && AlphaTestPasses(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                query.CandidateTriangleBarycentrics()))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }

    float3 incoming = g_constants.backgroundColor; // miss = 하늘 (기하가 없는 픽셀과 같은 색)
    float hitT = g_constants.rayMax;
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        hitT = query.CommittedRayT();
        // 원뿔 폭 = 픽셀 각 × (카메라 → 표면 → hit) 길이 (반사면의 곡률은 무시). 절반 해상도면 픽셀이 두 배다.
        const float coneWidth = g_constants.pixelSpreadAngle * float(1u << shift) * (cameraDistance + hitT);
        const uint instanceId = query.CommittedInstanceID();
        if (instanceId & kRtDynamicInstanceIdBit)
        {
            incoming = ShadeDynamicHit(instanceId & ~kRtDynamicInstanceIdBit, query.CommittedGeometryIndex(), query.CommittedPrimitiveIndex(),
                query.CommittedTriangleBarycentrics(), query.CommittedObjectToWorld3x4(), query.CommittedWorldToObject3x4(), ray.Origin,
                direction, hitT, coneWidth);
        }
        else
        {
            incoming = ShadeHit(instanceId + query.CommittedGeometryIndex(), query.CommittedPrimitiveIndex(),
                query.CommittedTriangleBarycentrics(), query.CommittedObjectToWorld3x4(), query.CommittedWorldToObject3x4(), ray.Origin,
                direction, hitT, coneWidth);
        }
    }
    output[id.xy] = float4(incoming, max(hitT, 1e-3f));
}

// 합성과 반사 보기가 같이 쓰는 G-buffer 읽기. 기하가 없으면 false.
bool LoadSurface(uint2 pixel, out float3 baseColor, out float occlusion, out float3 normal, out float metallic, out float perceptualRoughness,
    out float NoV, out float4 reflected)
{
    Texture2D<float> depthTexture = ResourceDescriptorHeap[g_resources.depth];
    const float depth = depthTexture.Load(int3(pixel, 0));
    baseColor = 0.0f;
    occlusion = 0.0f;
    normal = float3(0.0f, 1.0f, 0.0f);
    metallic = 0.0f;
    perceptualRoughness = 1.0f;
    NoV = 1.0f;
    reflected = 0.0f;
    if (g_constants.reversedZ != 0 ? depth <= 0.0f : depth >= 1.0f)
    {
        return false;
    }
    Texture2D<float4> gbuffer0 = ResourceDescriptorHeap[g_resources.gbuffer0];
    Texture2D<float4> gbuffer1 = ResourceDescriptorHeap[g_resources.gbuffer1];
    Texture2D<float4> gbuffer2 = ResourceDescriptorHeap[g_resources.gbuffer2];
    Texture2D<float4> reflection = ResourceDescriptorHeap[g_resources.reflection];
    const float4 g0 = gbuffer0.Load(int3(pixel, 0));
    const float4 g2 = gbuffer2.Load(int3(pixel, 0));
    baseColor = g0.rgb;
    occlusion = g0.a;
    normal = DecodeNormal(gbuffer1.Load(int3(pixel, 0)), g_constants.normalEncoding);
    metallic = g2.r;
    perceptualRoughness = max(g2.g, kMinRoughness);
    reflected = reflection.Load(int3(pixel >> g_constants.resolutionShift, 0));
    // 라이팅과 같은 시선 (EnvBRDF의 NoV).
    const float2 uv = (float2(pixel) + 0.5f) / float2(g_resources.width, g_resources.height);
    const float4 world = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), g_constants.inverseViewProjection);
    const float3 V = normalize(g_constants.cameraPosition - world.xyz / world.w);
    NoV = max(dot(normal, V), 1e-4f);
    return true;
}

// 가산 블렌드 (ONE, ONE). 라이팅은 앰비언트 반사 EnvBRDF × ambient × occlusion을 이미 넣었으므로 그 차이만 더한다.
float4 PSReflectionComposite(FullscreenOutput input) : SV_Target
{
    const uint debugView = g_constants.debugView;
    if (debugView != kDebugViewNone && debugView != kDebugViewSpecular)
    {
        return 0.0f; // 채널 보기, 확산 보기: 반사 항이 없다
    }
    float3 baseColor;
    float occlusion;
    float3 normal;
    float metallic;
    float perceptualRoughness;
    float NoV;
    float4 reflected;
    if (!LoadSurface(uint2(input.position.xy), baseColor, occlusion, normal, metallic, perceptualRoughness, NoV, reflected))
    {
        return 0.0f;
    }
    const float3 f0 = lerp(0.04f.xxx, baseColor, metallic);
    const float3 lit = EnvBRDFApprox(f0, perceptualRoughness, NoV) * g_constants.ambientColor * occlusion;
    const float3 replaced = RtReflectionSpecular(g_constants, reflected, baseColor, metallic, perceptualRoughness, normal, NoV, occlusion);
    return float4(replaced - lit, 0.0f);
}

// --debug-view reflection: 반사 텍스처 × 가중 (광선이 없던 픽셀과 배경은 검정). 덮어쓰기.
float4 PSReflectionView(FullscreenOutput input) : SV_Target
{
    float3 baseColor;
    float occlusion;
    float3 normal;
    float metallic;
    float perceptualRoughness;
    float NoV;
    float4 reflected;
    if (!LoadSurface(uint2(input.position.xy), baseColor, occlusion, normal, metallic, perceptualRoughness, NoV, reflected))
    {
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    }
    RtReflectionOverride(g_constants, normal, metallic, perceptualRoughness);
    const float weight = reflected.a > 0.0f ? RtReflectionWeight(g_constants, perceptualRoughness) : 0.0f;
    return float4(reflected.rgb * weight, 1.0f);
}
