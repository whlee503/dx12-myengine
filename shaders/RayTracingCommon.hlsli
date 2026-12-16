// inline RayQuery hit 조회 (M6-3, 결정 0042, 0045). 맞힌 삼각형에서 머티리얼과 정점 속성을 찾는다.
//
// - geometry 번호 = InstanceID + GeometryIndex (결정 0042). 표는 StructuredBuffer<RtGeometryRecord>
//   (C++ RayTracing::GeometryRecord, src/Renderer/RayTracingPlan.h).
// - 정점·인덱스는 씬 버퍼 전체의 ByteAddressBuffer SRV (RayTracingGeometry::VertexBufferSrv, IndexBufferSrv). 인덱스는 R32.
// - 머티리얼은 GpuScene의 머티리얼 버퍼 (MaterialCommon.hlsli).
// 리소스 번호는 호출하는 쪽이 RtSceneBuffers로 넘긴다 (패스마다 상수 위치가 다르다). M6-4 반사도 이 함수들을 쓴다.
#ifndef RAY_TRACING_COMMON_HLSLI
#define RAY_TRACING_COMMON_HLSLI

#include "MaterialCommon.hlsli"

static const uint kRtInvalidIndex = 0xFFFFFFFF;

struct RtGeometryRecord
{
    uint firstIndex;    // 씬 인덱스 버퍼 안의 첫 인덱스
    uint baseVertex;    // 인덱스 값에 더할 정점 번호
    uint materialIndex; // 머티리얼 버퍼 안의 번호
    uint flags;         // kRtGeometryFlag*
};

static const uint kRtGeometryFlagAlphaTested = 1u << 0;
static const uint kRtGeometryFlagDoubleSided = 1u << 1;

// 동적 인스턴스 (M9-5, 결정 0064, C++ RayTracing::kDynamicInstanceIdBit): InstanceID의 비트 23이 켜져 있으면 하위 23비트가 그 프레임
// 동적 오브젝트 배열 번호이고, geometry는 동적 메시 표의 GeometryIndex 번호다. 씬 인스턴스의 InstanceID는 표 번호(23비트 이하)다.
static const uint kRtDynamicInstanceIdBit = 1u << 23;

// 동적 인스턴스 표의 한 칸 (M10-3, 결정 0075, C++ RayTracing::DynamicInstanceRecord 32 B). 동적 번호(InstanceID 하위 23비트)로 읽는다.
// geometry 레코드는 geometryTable[GeometryIndex]이고, 그 baseVertex에 vertexBase를 더해 vertexBuffer에서 정점을 읽는다.
struct RtDynamicInstance
{
    uint geometryTable;  // StructuredBuffer<RtGeometryRecord>
    uint vertexBuffer;   // ByteAddressBuffer (Asset::Vertex 48 B): 큐브 정점 또는 그 프레임 스킨드 정점 풀
    uint indexBuffer;    // ByteAddressBuffer (R32)
    uint materialBuffer; // StructuredBuffer<MaterialData> (kRtDynamicInstanceFlagObjectColor면 쓰지 않는다)
    uint vertexBase;     // 정점 번호에 더할 값 (스킨드: 풀 안의 프록시 자리)
    uint objectOffset;   // 같은 버퍼 안의 ObjectData(80 B: world + color) 바이트 오프셋
    uint flags;          // kRtDynamicInstanceFlag*
    uint padding;
};
static const uint kRtDynamicInstanceSize = 32;
// 머티리얼 대신 오브젝트 색으로 셰이딩한다 (큐브).
static const uint kRtDynamicInstanceFlagObjectColor = 1u << 0;

RtDynamicInstance RtLoadDynamicInstance(uint buffer, uint offset, uint index)
{
    ByteAddressBuffer table = ResourceDescriptorHeap[buffer];
    const uint address = offset + index * kRtDynamicInstanceSize;
    const uint4 a = table.Load4(address);
    const uint4 b = table.Load4(address + 16);
    RtDynamicInstance instance;
    instance.geometryTable = a.x;
    instance.vertexBuffer = a.y;
    instance.indexBuffer = a.z;
    instance.materialBuffer = a.w;
    instance.vertexBase = b.x;
    instance.objectOffset = b.y;
    instance.flags = b.z;
    instance.padding = b.w;
    return instance;
}

// Asset::Vertex (48 B): position 12, normal 12, tangent 16, uv 8.
static const uint kRtVertexStride = 48;
static const uint kRtVertexNormalOffset = 12;
static const uint kRtVertexUvOffset = 40;

// 버퍼 번호는 씬 hit이면 상수(균일)지만, 동적 인스턴스 hit(M10-3)이면 스레드마다 다른 표 칸에서 온다 (큐브와 스킨드, 메시마다 다른 표).
// 그래서 아래 함수는 모두 NonUniformResourceIndex로 읽는다 (GBV가 균일 가정 위반을 잡는다).
struct RtSceneBuffers
{
    uint geometryTable;
    uint vertexBuffer;
    uint indexBuffer;
    uint materialBuffer;
};

RtGeometryRecord RtLoadGeometry(RtSceneBuffers buffers, uint geometry)
{
    StructuredBuffer<RtGeometryRecord> table = ResourceDescriptorHeap[NonUniformResourceIndex(buffers.geometryTable)];
    return table[geometry];
}

MaterialData RtLoadMaterial(RtSceneBuffers buffers, uint materialIndex)
{
    StructuredBuffer<MaterialData> materials = ResourceDescriptorHeap[NonUniformResourceIndex(buffers.materialBuffer)];
    return materials[materialIndex];
}

// 삼각형 세 정점의 씬 정점 번호.
uint3 RtTriangleVertices(RtSceneBuffers buffers, RtGeometryRecord record, uint primitive)
{
    ByteAddressBuffer indices = ResourceDescriptorHeap[NonUniformResourceIndex(buffers.indexBuffer)];
    return indices.Load3((record.firstIndex + primitive * 3) * 4) + record.baseVertex;
}

// 무게중심 좌표 (D3D: v0 + b.x (v1 - v0) + b.y (v2 - v0))로 uv를 보간한다.
float2 RtHitUv(RtSceneBuffers buffers, RtGeometryRecord record, uint primitive, float2 barycentrics)
{
    ByteAddressBuffer vertices = ResourceDescriptorHeap[NonUniformResourceIndex(buffers.vertexBuffer)];
    const uint3 v = RtTriangleVertices(buffers, record, primitive) * kRtVertexStride + kRtVertexUvOffset;
    const float2 uv0 = asfloat(vertices.Load2(v.x));
    const float2 uv1 = asfloat(vertices.Load2(v.y));
    const float2 uv2 = asfloat(vertices.Load2(v.z));
    return uv0 + barycentrics.x * (uv1 - uv0) + barycentrics.y * (uv2 - uv0);
}

// 맞힌 삼각형의 정점 속성 (M6-4 반사의 hit 셰이딩). 모두 오브젝트 공간이다 (인스턴스 트랜스폼은 호출한 쪽이 곱한다).
struct RtTriangleAttributes
{
    float3 position[3];
    float3 normal[3];
    float2 uv[3];
};

RtTriangleAttributes RtLoadTriangle(RtSceneBuffers buffers, RtGeometryRecord record, uint primitive)
{
    ByteAddressBuffer vertices = ResourceDescriptorHeap[NonUniformResourceIndex(buffers.vertexBuffer)];
    const uint3 v = RtTriangleVertices(buffers, record, primitive) * kRtVertexStride;
    RtTriangleAttributes t;
    [unroll]
    for (uint i = 0; i < 3; ++i)
    {
        t.position[i] = asfloat(vertices.Load3(v[i]));
        t.normal[i] = asfloat(vertices.Load3(v[i] + kRtVertexNormalOffset));
        t.uv[i] = asfloat(vertices.Load2(v[i] + kRtVertexUvOffset));
    }
    return t;
}

// 정수 해시 (Wellons lowbias32). 픽셀·프레임별 난수 (RT 섀도우 원뿔 표본, RT 반사 GGX 표본). M6-4에서 DeferredLighting.hlsl에서 옮겼다.
uint RtHash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float2 RtRandom2(uint2 pixel, uint frame)
{
    const uint a = RtHash(pixel.x ^ RtHash(pixel.y ^ RtHash(frame)));
    const uint b = RtHash(a);
    return float2(a >> 8, b >> 8) * (1.0f / 16777216.0f);
}

#endif
