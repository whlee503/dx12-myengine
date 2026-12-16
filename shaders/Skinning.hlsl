// compute 스키닝 (M10-2, 결정 0070). 바인드 정점(Asset::Vertex 48 B)과 관절 영향(Asset::SkinVertex 24 B), 팔레트(행 우선 Mat4)로
// 선형 블렌드 스키닝한 정점을 Asset::Vertex 48 B로 쓴다. 출력은 스킨드 정점 풀(GpuSkinning)이고 G-buffer, CSM, 오브젝트 모션이
// 정점 버퍼로 읽는다. C++ 쪽: src/Renderer/SkinningPass.h. 식은 CPU 기준 구현(src/Anim/Skinning.cpp, 결정 0069)과 같다:
//   B = sum(w_k * palette[j_k]) (아핀이라 위 3행과 평행 이동 행만)
//   위치 p * B, 노멀 n * cof(B3x3) * sign(det) 정규화 (역전치), 탄젠트 xyz * B3x3 정규화, w * sign(det), uv 그대로
// 가중치가 모두 0인 정점(스킨이 없는 primitive의 정점)은 바인드 정점을 그대로 쓴다.
//
// 루트 시그니처 (SkinningPass::CreateRootSignature와 같다, 디스크립터 테이블 없음)
//   b0 루트 상수 SkinConstants
//   t0 루트 SRV  바인드 정점 (ByteAddressBuffer, 이 메시의 정점 0부터)
//   t1 루트 SRV  관절 영향   (ByteAddressBuffer, 정점과 같은 순서)
//   t2 루트 SRV  팔레트      (ByteAddressBuffer, 관절마다 64 B. 업로드 링)
//   u0 루트 UAV  출력        (RWByteAddressBuffer, 풀 안 이 프록시 자리의 정점 0부터)

struct SkinConstants
{
    uint vertexCount;
    uint jointCount;
    uint padding0;
    uint padding1;
};

ConstantBuffer<SkinConstants> g_skin : register(b0);
ByteAddressBuffer g_bindVertices : register(t0);
ByteAddressBuffer g_influences : register(t1);
ByteAddressBuffer g_palette : register(t2);
RWByteAddressBuffer g_output : register(u0);

static const uint kVertexStride = 48;    // Asset::Vertex
static const uint kInfluenceStride = 24; // Asset::SkinVertex: uint16 joints[4], float weights[4]
static const uint kMatrixStride = 64;

[numthreads(64, 1, 1)]
void CSSkin(uint3 id : SV_DispatchThreadID)
{
    const uint vertex = id.x;
    if (vertex >= g_skin.vertexCount)
    {
        return;
    }
    const uint vertexAddress = vertex * kVertexStride;
    const float3 position = g_bindVertices.Load<float3>(vertexAddress + 0);
    const float3 normal = g_bindVertices.Load<float3>(vertexAddress + 12);
    const float4 tangent = g_bindVertices.Load<float4>(vertexAddress + 24);
    const float2 uv = g_bindVertices.Load<float2>(vertexAddress + 40);

    const uint influenceAddress = vertex * kInfluenceStride;
    const uint2 packedJoints = g_influences.Load2(influenceAddress);
    const float4 weights = g_influences.Load<float4>(influenceAddress + 8);
    const uint joints[4] = { packedJoints.x & 0xFFFFu, packedJoints.x >> 16, packedJoints.y & 0xFFFFu, packedJoints.y >> 16 };

    // 블렌드한 관절 행렬의 위 3행(r0~r2)과 평행 이동 행(t). CPU처럼 가중치 0인 칸은 건너뛴다 (관절 인덱스도 읽지 않는다).
    float3 r0 = 0.0f;
    float3 r1 = 0.0f;
    float3 r2 = 0.0f;
    float3 t = 0.0f;
    bool any = false;
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        const float w = weights[k];
        if (w == 0.0f)
        {
            continue;
        }
        any = true;
        const uint address = min(joints[k], g_skin.jointCount - 1) * kMatrixStride;
        r0 += g_palette.Load<float3>(address + 0) * w;
        r1 += g_palette.Load<float3>(address + 16) * w;
        r2 += g_palette.Load<float3>(address + 32) * w;
        t += g_palette.Load<float3>(address + 48) * w;
    }

    float3 skinnedPosition = position;
    float3 skinnedNormal = normal;
    float4 skinnedTangent = tangent;
    if (any)
    {
        // 행 벡터: v * B = v.x * r0 + v.y * r1 + v.z * r2 (+ t)
        skinnedPosition = r0 * position.x + r1 * position.y + r2 * position.z + t;
        // cof(B)의 행: r1 x r2, r2 x r0, r0 x r1. n * cof(B) / det(B) = n * B^-T.
        const float3 c0 = cross(r1, r2);
        const float3 c1 = cross(r2, r0);
        const float3 c2 = cross(r0, r1);
        const float det = dot(r0, c0);
        const float handed = det < 0.0f ? -1.0f : 1.0f;
        skinnedNormal = normalize((c0 * normal.x + c1 * normal.y + c2 * normal.z) * handed);
        skinnedTangent = float4(normalize(r0 * tangent.x + r1 * tangent.y + r2 * tangent.z), tangent.w * handed);
    }

    g_output.Store<float3>(vertexAddress + 0, skinnedPosition);
    g_output.Store<float3>(vertexAddress + 12, skinnedNormal);
    g_output.Store<float4>(vertexAddress + 24, skinnedTangent);
    g_output.Store<float2>(vertexAddress + 40, uv);
}
