// 밉 생성 compute: 원본 밉 하나를 2x2 박스 필터로 줄여 다음 밉에 쓴다. CPU 쪽(src/Asset/MipGen.cpp)과 같은 필터다.
// 근거: docs/decisions/0019-texture-upload-and-mips.md
//
// 루트 시그니처 (src/Renderer/MipGenPass.cpp와 맞춘다)
//   0: 루트 상수 b0  MipGenConstants (DWORD 7개)
// 플래그 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED. 원본 SRV와 대상 UAV는 bindless 힙 인덱스다.
//
// 색 공간: sRGB 텍스처는 원본 SRV를 _SRGB 포맷으로 열어 읽을 때 하드웨어가 선형으로 푼다. 대상 UAV는 _UNORM이라
// (UAV는 _SRGB를 쓸 수 없다) 여기서 sRGB로 다시 인코딩한다. 리소스는 R8G8B8A8_TYPELESS다.

struct MipGenConstants
{
    uint srcIndex;  // Texture2D SRV, 원본 밉 하나만 덮는다 (MostDetailedMip = 원본 밉, MipLevels = 1)
    uint dstIndex;  // RWTexture2D UAV, 대상 밉
    uint srcWidth;
    uint srcHeight;
    uint dstWidth;
    uint dstHeight;
    uint srgb;      // 0이 아니면 대상에 쓰기 전에 sRGB로 인코딩한다
};

ConstantBuffer<MipGenConstants> g_mip : register(b0);

float3 LinearToSrgb(float3 c)
{
    c = saturate(c);
    const float3 low = c * 12.92f;
    const float3 high = 1.055f * pow(c, 1.0f / 2.4f) - 0.055f;
    return select(c <= 0.0031308f, low, high);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_mip.dstWidth || id.y >= g_mip.dstHeight)
    {
        return;
    }
    // 인덱스는 dispatch 안에서 균일하다.
    Texture2D<float4> src = ResourceDescriptorHeap[g_mip.srcIndex];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[g_mip.dstIndex];

    // 홀수 크기는 마지막 행·열을 한 번 더 읽는다 (CPU 쪽과 같다).
    const uint2 srcMax = uint2(g_mip.srcWidth - 1, g_mip.srcHeight - 1);
    const uint2 p0 = min(id.xy * 2, srcMax);
    const uint2 p1 = min(id.xy * 2 + 1, srcMax);
    const float4 sum =
        src.Load(int3(p0.x, p0.y, 0)) +
        src.Load(int3(p1.x, p0.y, 0)) +
        src.Load(int3(p0.x, p1.y, 0)) +
        src.Load(int3(p1.x, p1.y, 0));
    float4 color = sum * 0.25f;
    if (g_mip.srgb != 0)
    {
        color.rgb = LinearToSrgb(color.rgb);
    }
    dst[id.xy] = color;
}
