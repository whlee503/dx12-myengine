// 레이트레이싱 디버그 보기 (M6-2, 결정 0043). 정점 셰이더는 DeferredLighting.hlsl의 VSFullscreen.
//   PSRtGeometry  카메라 광선을 inline RayQuery로 TLAS에 쏘아 맞힌 geometry 번호(InstanceID + GeometryIndex)를 색으로 칠한다.
//                 --debug-view rt-geometry. TLAS가 래스터와 같은 자리에 있는지(인스턴스 트랜스폼, BLAS 주소) 확인용이다.
//                 알파 테스트·양면은 보지 않는다 (모든 geometry를 불투명으로, M6-3이 다룬다).
//
// 루트 시그니처 (RayTracingPasses::CreateRootSignature와 같다. 플래그 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED)
//   0: 루트 CBV  b0  RtViewConstants (업로드 링, 프레임마다)

struct RtViewConstants
{
    float4x4 inverseViewProjection; // jitter 없는 지금 (디버그 보기에서는 TAA를 쓰지 않는다)
    float3 cameraPosition;
    uint tlas;                      // bindless RaytracingAccelerationStructure SRV
    uint width;
    uint height;
    uint padding0;
    uint padding1;
};

ConstantBuffer<RtViewConstants> g_constants : register(b0);

struct FullscreenOutput
{
    float4 position : SV_Position;
};

float3 SrgbToLinear(float3 c)
{
    return select(c <= 0.04045f, c / 12.92f, pow((c + 0.055f) / 1.055f, 2.4f));
}

// 정수 해시 → 서로 잘 구별되는 색 (sRGB 값).
float3 IdColor(uint id)
{
    uint h = id * 2654435761u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return float3((h & 0xFFu), (h >> 8) & 0xFFu, (h >> 16) & 0xFFu) / 255.0f * 0.75f + 0.25f;
}

float4 PSRtGeometry(FullscreenOutput input) : SV_Target
{
    const float2 size = float2(g_constants.width, g_constants.height);
    const float2 uv = input.position.xy / size;
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    // [0, 1] 깊이: 1이 먼 평면 (결정 0005).
    float4 far = mul(float4(ndc, 1.0f, 1.0f), g_constants.inverseViewProjection);
    far.xyz /= far.w;

    RayDesc ray;
    ray.Origin = g_constants.cameraPosition;
    ray.Direction = normalize(far.xyz - g_constants.cameraPosition);
    ray.TMin = 0.01f;
    ray.TMax = 10000.0f;

    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_constants.tlas];
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
    query.Proceed();

    float3 color = float3(0.02f, 0.02f, 0.05f);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        const uint id = query.CommittedInstanceID() + query.CommittedGeometryIndex();
        // 거리로 어둡게 하고 뒷면은 더 어둡게 (방향 확인).
        const float distanceShade = 0.45f + 0.55f * saturate(1.0f - query.CommittedRayT() / 60.0f);
        const float faceShade = query.CommittedTriangleFrontFace() ? 1.0f : 0.6f;
        color = IdColor(id) * distanceShade * faceShade;
    }
    // back buffer는 _SRGB RTV다. 값을 sRGB 그대로 보이게 선형으로 바꿔 둔다.
    return float4(SrgbToLinear(color), 1.0f);
}
