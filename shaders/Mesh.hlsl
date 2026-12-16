// 메시 패스: 오브젝트 트랜스폼과 방향광 하나로 램버트 셰이딩.
#include "MeshCommon.hlsli"

struct VSInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    uint instanceId : SV_InstanceID;
};

struct VSOutput
{
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float4 color : COLOR;
};

VSOutput VSMain(VSInput input)
{
    const ObjectData object = LoadObject(g_draw.objectBase + input.instanceId);
    const float4 worldPosition = mul(float4(input.position, 1.0f), object.world);

    VSOutput output;
    output.position = mul(worldPosition, g_frame.viewProjection);
    output.normal = mul(float4(input.normal, 0.0f), object.world).xyz;
    output.color = object.color;
    return output;
}

float4 PSMain(VSOutput input) : SV_Target
{
    const float3 normal = normalize(input.normal);
    const float diffuse = saturate(dot(normal, -g_frame.lightDirection));
    const float ambient = 0.15f;
    float3 color = input.color.rgb * (ambient + (1.0f - ambient) * diffuse);

    // GPU 부하 조절 (결정 0012). 반복 횟수가 상수 버퍼 값이라 컴파일러가 풀거나 지울 수 없다.
    // 결과는 화면에 드러나지 않을 만큼 작게 더한다 (8비트 출력에서 0).
    float3 load = input.position.xyz * 0.001f;
    for (uint i = 0; i < g_frame.pixelShaderIterations; ++i)
    {
        load = frac(load * 1.618034f + 0.1376f);
    }
    color += load * 1.0e-7f;

    return float4(color, input.color.a);
}
