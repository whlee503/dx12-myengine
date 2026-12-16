// 측정용 합성 그래프(--graph-synthetic)의 compute 셰이더 하나 (M4-3, 결정 0028).
// M5 패스가 아니다. 값싼 일로 transient를 실제로 읽고 쓰게 해 aliasing, 배리어, bindless 뷰 경로를 지나게 할 뿐이다.
// 입력 텍스처를 최대 넷 읽어(없으면 0xFFFFFFFF) 평균을 대상 UAV에 쓴다. 범위 밖 Load는 0을 돌려준다(정의된 동작).

struct SyntheticConstants
{
    uint src0;
    uint src1;
    uint src2;
    uint src3;
    uint dst;
    uint dstWidth;
    uint dstHeight;
    uint srcScale; // 대상 좌표 × srcScale = 입력 좌표 (축소 패스는 2)
};

ConstantBuffer<SyntheticConstants> c : register(b0);

static const uint kNone = 0xFFFFFFFFu;

float4 LoadSource(uint index, uint2 xy)
{
    if (index == kNone)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    Texture2D<float4> source = ResourceDescriptorHeap[index];
    return source.Load(int3(xy, 0));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= c.dstWidth || id.y >= c.dstHeight)
    {
        return;
    }
    const uint2 xy = id.xy * c.srcScale;
    const float4 sum = LoadSource(c.src0, xy) + LoadSource(c.src1, xy) + LoadSource(c.src2, xy) + LoadSource(c.src3, xy);
    RWTexture2D<float4> destination = ResourceDescriptorHeap[c.dst];
    destination[id.xy] = sum * 0.25;
}
