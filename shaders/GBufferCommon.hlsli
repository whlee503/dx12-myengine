// G-buffer 레이아웃과 노멀 인코딩 (M5-1, 결정 0033). G-buffer 패스(GBuffer.hlsl)와 라이팅 패스(DeferredLighting.hlsl)가 같이 쓴다.
// 리소스 바인딩은 없다 (두 패스의 루트 시그니처가 다르다). C++ 쪽: src/Renderer/RenderFeatures.h(GBufferLayout, DebugView),
// src/Renderer/DeferredPasses.h, 정밀도 측정용 C++ 판 src/Renderer/GBufferEncoding.h.
//
// 타깃 (1920x1080에서 타깃마다 4 B/px = 7.91 MiB, 노멀 RGBA16F만 8 B/px)
//   GBuffer0 RGBA8_UNORM_SRGB  rgb = baseColor (선형으로 쓰면 하드웨어가 sRGB로 저장), a = occlusion (선형)
//   GBuffer1 노멀              레이아웃마다 (kNormalEncoding*)
//   GBuffer2 RGBA8_UNORM       r = metallic, g = roughness (perceptual), b = 예약 0, a = 셰이딩 모델 / 255
//   깊이     D32_FLOAT          [0, 1], near → 0 (결정 0005). 라이팅이 SRV로 읽어 월드 위치를 복원한다
// 모션 벡터는 G-buffer에 넣지 않고 따로 둔다 (M5-4 몫, 결정 0033). 에미시브는 자리가 없다 (Sponza에 없다, 결정 0033).
#ifndef GBUFFER_COMMON_HLSLI
#define GBUFFER_COMMON_HLSLI

// GBufferLayout 순서와 같다.
static const uint kNormalEncodingOct = 0;       // R16G16_UNORM: octahedral [0, 1]^2
static const uint kNormalEncodingXyzUnorm = 1;  // R10G10B10A2_UNORM: n * 0.5 + 0.5
static const uint kNormalEncodingXyzFloat = 2;  // R16G16B16A16_FLOAT: n

// GBuffer2.a. 0은 G-buffer clear 값 (기하가 없는 픽셀).
static const uint kShadingModelNone = 0;
static const uint kShadingModelDefaultLit = 1;

// DebugView (RenderFeatures.h)와 같은 값.
static const uint kDebugViewNone = 0;
static const uint kDebugViewBaseColor = 1;
static const uint kDebugViewNormal = 2;
static const uint kDebugViewMetallic = 3;
static const uint kDebugViewRoughness = 4;
static const uint kDebugViewOcclusion = 5;
static const uint kDebugViewDepth = 6;
static const uint kDebugViewCascade = 7; // 캐스케이드 색 (M5-3, 그림자 켬에서만)
static const uint kDebugViewShadow = 8;  // 섀도우 항만 (M5-3, 그림자 켬에서만)
static const uint kDebugViewDiffuse = 9;
static const uint kDebugViewSpecular = 10;
// 이 값 이하의 디버그 보기는 톤매핑을 건너뛴다 (채널 값을 그대로 보인다).
static const uint kDebugViewLastRawChannel = kDebugViewShadow;

// octahedral (Cigolle et al. 2014). 단위 벡터 → [0, 1]^2. C++ 판 GBufferEncoding::OctEncode와 같은 식.
float2 OctEncode(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    const float2 wrapped = (1.0f - abs(n.yx)) * select(n.xy >= 0.0f, 1.0f, -1.0f);
    const float2 e = n.z >= 0.0f ? n.xy : wrapped;
    return e * 0.5f + 0.5f;
}

float3 OctDecode(float2 e)
{
    const float2 f = e * 2.0f - 1.0f;
    float3 n = float3(f.x, f.y, 1.0f - abs(f.x) - abs(f.y));
    const float t = saturate(-n.z);
    n.xy += select(n.xy >= 0.0f, -t, t);
    return normalize(n);
}

float4 EncodeNormal(float3 n, uint encoding)
{
    if (encoding == kNormalEncodingOct)
    {
        return float4(OctEncode(n), 0.0f, 0.0f);
    }
    if (encoding == kNormalEncodingXyzUnorm)
    {
        return float4(n * 0.5f + 0.5f, 0.0f);
    }
    return float4(n, 0.0f);
}

float3 DecodeNormal(float4 value, uint encoding)
{
    if (encoding == kNormalEncodingOct)
    {
        return OctDecode(value.xy);
    }
    if (encoding == kNormalEncodingXyzUnorm)
    {
        return normalize(value.xyz * 2.0f - 1.0f);
    }
    return normalize(value.xyz);
}

#endif
