#pragma once

#include "Renderer/RayTracingPlan.h"

#include <cstdint>
#include <string_view>

// 렌더링 기능 설정 (M5-1). App이 실행 인자로 정해 RendererDesc로 넘기고, 실행 중에는 RenderCommands::SetRenderFeatures로 바꾼다 (M5-5, 아래 RenderFeatureChange).
// 근거: docs/decisions/0033-gbuffer-layout.md (G-buffer 레이아웃), 0034-deferred-lighting-pass.md (라이팅, HDR, 톤매핑, 포워드 보존)
//
// - 디퍼드 경로는 glTF 씬을 그릴 때만 쓴다. 큐브 장면(--scene 없음)은 언제나 M4의 포워드 경로다.
// - Forward는 M4(main a094396)의 Sponza 경로 그대로다 (Clear → Mesh → UI, 셰이더 Scene.hlsl). 화면이 main과 픽셀 차이 0이어야 한다.
// - 그 밖의 값(G-buffer 레이아웃, HDR 포맷, 라이팅 패스 종류)은 결정의 비교 측정용이다. 기본값이 채택안이다.

// 씬을 어떤 경로로 그리나 (--render-path).
enum class RenderPath : uint8_t
{
    Deferred, // G-buffer → 라이팅(PBR) → 톤매핑 (기본)
    Forward,  // M4 경로: 램버트 + 고정 앰비언트 포워드 (Scene.hlsl)
};

// G-buffer 노멀 타깃의 포맷과 인코딩 (--gbuffer-layout, 결정 0033). 다른 두 타깃은 모든 레이아웃에서 같다:
//   GBuffer0 RGBA8_UNORM_SRGB: baseColor.rgb, occlusion
//   GBuffer2 RGBA8_UNORM:      metallic, roughness, 예약(0), 셰이딩 모델(1/255 = 기본 PBR)
enum class GBufferLayout : uint8_t
{
    OctRG16,    // GBuffer1 R16G16_UNORM: octahedral 노멀 (기본, 12 B/px)
    XyzRGB10A2, // GBuffer1 R10G10B10A2_UNORM: n * 0.5 + 0.5, A2 예약 (UE4 계열, 12 B/px)
    XyzRGBA16F, // GBuffer1 R16G16B16A16_FLOAT: 부호 있는 n, A 예약 (정밀도 위 끝, 16 B/px)
};

// 라이팅 결과(HDR 장면 색)의 포맷 (--hdr-format, 결정 0034).
enum class HdrFormat : uint8_t
{
    RGBA16F,    // 8 B/px (기본)
    R11G11B10F, // 4 B/px, 알파 없음
};

// 라이팅 패스를 어떻게 돌리나 (--lighting-pass, 결정 0034).
enum class LightingPassType : uint8_t
{
    Pixel,   // 풀스크린 삼각형 + 픽셀 셰이더, HDR은 렌더 타깃 (기본)
    Compute, // compute 8x8, HDR은 UAV
};

// 섀도우 비교 필터 (--shadow-filter, M5-3, 결정 0038). 값은 PCF 격자 한 변의 비교 샘플 수 (셰이더 진입점 PSLightingShadowN).
// 샘플 하나는 하드웨어 비교 샘플러의 2x2 선형 필터다.
enum class ShadowFilter : uint8_t
{
    Hardware2x2 = 1, // 비교 샘플 1개
    Pcf3x3 = 3,      // 9개 (기본)
    Pcf5x5 = 5,      // 25개
};

// 씬 깊이 규약 (--depth-mode, 결정 0005의 측정 예정). 디퍼드 경로 + 그림자 켬에서만 받는다 (포워드와 큐브는 M4 그대로 [0, 1]).
enum class DepthMode : uint8_t
{
    Standard, // [0, 1], near → 0, LESS, clear 1 (기본, 결정 0005)
    Reversed, // near → 1, far → 0, GREATER, clear 0 (비교 측정용)
};

// 디버그 보기 (--debug-view). 라이팅 패스가 그 채널을 HDR에 쓰고 톤매핑은 그대로 통과시킨다.
// 색이 아닌 채널은 back buffer의 8비트 값이 채널 값 × 255가 되게 쓴다 (sRGB RTV가 인코딩하기 전 값을 선형으로 바꿔 둔다).
// 값은 셰이더(shaders/DeferredCommon.hlsli의 kDebugView*)와 같다.
enum class DebugView : uint8_t
{
    None = 0,
    BaseColor = 1,  // GBuffer0.rgb (sRGB로 저장한 색 그대로 보인다)
    Normal = 2,     // 디코드한 월드 노멀 n * 0.5 + 0.5
    Metallic = 3,
    Roughness = 4,
    Occlusion = 5,
    Depth = 6,      // 카메라까지 거리 / 50 m (위치 복원 확인)
    Cascade = 7,    // 캐스케이드 색 (빨강 0, 초록 1, 파랑 2, 노랑 3, 경계 띠는 섞임) × 그림자 밝기 (M5-3, 그림자 켬에서만)
    Shadow = 8,     // 섀도우 항 (1 = 빛을 받음) (M5-3, 그림자 켬에서만)
    Diffuse = 9,    // 직접광 확산 항 + 앰비언트 확산 (톤매핑 통과)
    Specular = 10,  // 직접광 반사 항 + 앰비언트 반사 (톤매핑 통과)
    // 모션 벡터 (M5-4, 결정 0039). R = 0.5 + x 픽셀 / 32, G = 0.5 + y 픽셀 / 32 (±16 px에서 포화), B = 모션이 정확히 0이면 1.
    // 라이팅·TAA·톤매핑 대신 MotionView 패스가 back buffer에 쓴다 (shaders/TemporalAA.hlsl).
    Motion = 11,
    // 카메라 광선을 inline RayQuery로 TLAS에 쏘아 맞힌 geometry(InstanceID + GeometryIndex)를 색으로 (M6-2, TLAS 확인용).
    // 라이팅·TAA·톤매핑 대신 RtGeometryView 패스가 back buffer에 쓴다 (shaders/RayTracingDebug.hlsl). TLAS를 켠다.
    RayTracingGeometry = 12,
    // RT 반사 텍스처 × 반사 가중 (M6-4, 결정 0046). 광선이 없던 픽셀(거친 표면, 배경)은 검정, 톤매핑을 거친다.
    // 라이팅 뒤 ReflectionView 패스가 HDR에 덮어쓴다 (shaders/RayTracingReflections.hlsl). RT 반사가 켜져 있어야 한다.
    Reflection = 13,
};

// 모션 벡터를 어디서 만드나 (--motion-vectors, M5-4, 결정 0039). 카메라 모션만 있다 (디퍼드 씬은 움직이는 오브젝트가 없다).
enum class MotionVectorMode : uint8_t
{
    Off,      // 만들지 않는다 (TAA를 켜면 Depth로 바꾼다)
    Depth,    // 라이팅 뒤 풀스크린 패스: 깊이 + 역 viewProjection(jitter 포함) → 월드 → 지금·앞 프레임 행렬 (기본)
    GBuffer,  // G-buffer 패스의 네 번째 렌더 타깃: 정점 셰이더가 지금·앞 프레임 clip 위치를 넘긴다 (비교용)
};

// TAA history를 이웃으로 묶는 방법 (--taa-clamp, 결정 0040).
enum class TaaClamp : uint8_t
{
    None,  // 묶지 않는다 (고스팅 비교용)
    Clamp, // 3x3 이웃 RGB 최솟값·최댓값으로 clamp
    Clip,  // 3x3 이웃 YCoCg 평균 ± 표준편차 상자를 향해 clip (variance clipping, 기본)
};

// history를 읽는 필터 (--taa-history-filter, 결정 0040).
enum class TaaHistoryFilter : uint8_t
{
    Bilinear,   // 하드웨어 선형 샘플 하나
    CatmullRom, // 5탭 Catmull-Rom (모서리 넷을 뺀 9탭 근사, 기본)
};

// TAA 설정 (M5-4, 결정 0040). 디퍼드 경로에만 쓴다. 디버그 보기를 켜면 쓰지 않는다 (채널 값을 그대로 본다).
// --debug-view motion은 TAA 패스 대신 모션 벡터를 보이고 jitter는 남긴다.
struct TaaSettings
{
    bool enabled = true;                                  // --taa on|off
    uint32_t jitterSamples = 8;                           // --taa-jitter 0|8|16 (Halton(2,3) 길이, 0은 jitter 없음)
    TaaClamp clamp = TaaClamp::Clip;                      // --taa-clamp none|clamp|clip
    TaaHistoryFilter historyFilter = TaaHistoryFilter::CatmullRom; // --taa-history-filter bilinear|catmull-rom
    float blend = 0.1f;                                   // --taa-blend (지금 프레임 비중)
    bool dilate = true;                                   // --taa-dilate on|off (3x3에서 가장 가까운 깊이의 모션 벡터)
    // M5-5에 0040의 측정 예정을 재려고 넣은 비교안 (기본 끔, 상수만).
    bool lumaWeight = false;                              // --taa-luma-weight on|off (밝기 가중 섞기, Karis 2014)
    bool reconstruction = false;                          // --taa-reconstruction on|off (지금 프레임 3x3 Blackman-Harris 근사 재구성)

    bool operator==(const TaaSettings&) const = default;
};

// 그림자를 어떻게 만드나 (--shadow-method, M6-3, 결정 0045).
enum class ShadowMethod : uint8_t
{
    Cascaded,  // 캐스케이드 섀도우맵 (기본, 결정 0038)
    RayTraced, // inline RayQuery 섀도우 광선. TLAS가 있어야 한다 (없으면 그 프레임은 CSM으로 그린다)
};

// RT 섀도우 광선을 어디서 쏘나 (--rt-shadow-pass, 결정 0045).
enum class RtShadowPass : uint8_t
{
    Mask,   // GBuffer 뒤 compute 패스 RtShadows가 섀도우 마스크(R8)를 쓰고 라이팅이 읽는다 (기본. 디노이즈 M6-5가 마스크를 거른다)
    Inline, // 라이팅 셰이더 안에서 바로 (마스크 없음, 비교용)
};

// 섀도우 광선이 무시할 삼각형 면 (--rt-shadow-cull, 결정 0045). 광선에서 본 앞/뒷면 (D3D12 RAY_FLAG_CULL_*).
enum class RtShadowCull : uint8_t
{
    None,  // 양면 모두 가린다 (기본)
    Back,  // RAY_FLAG_CULL_BACK_FACING_TRIANGLES
    Front, // RAY_FLAG_CULL_FRONT_FACING_TRIANGLES
};

// RT 섀도우 설정 (M6-3, 결정 0045). 모두 상수 단계다 (패스 위치만 PSO).
struct RtShadowSettings
{
    RtShadowPass pass = RtShadowPass::Mask; // --rt-shadow-pass mask|inline
    bool alphaTest = true;                  // --rt-shadow-alpha-test on|off (끄면 RAY_FLAG_FORCE_OPAQUE: 잎이 구멍 없는 판)
    RtShadowCull cull = RtShadowCull::None; // --rt-shadow-cull none|back|front
    // 태양 원반의 반각 (도). 0이면 하드 섀도우(광선 하나, 노이즈 없음). 0보다 크면 픽셀·프레임마다 원뿔 안 방향 하나 (1 spp,
    // 노이즈는 M6-5 디노이즈가 맡는다). 실제 태양은 약 0.27도.
    float coneAngleDegrees = 0.0f;          // --rt-shadow-cone-deg
    // 광선 원점을 셰이딩 노멀 방향으로 미는 거리. 그 거리의 화면 픽셀 크기(월드)의 배수 (CSM의 노멀 오프셋 텍셀과 같은 생각).
    float normalOffsetPixels = 1.0f;        // --rt-shadow-normal-offset

    bool operator==(const RtShadowSettings&) const = default;
};

// 캐스케이드 섀도우 설정 (M5-3, 결정 0038). 디퍼드 경로에만 쓴다.
struct ShadowSettings
{
    bool enabled = true;                 // --shadows on|off
    ShadowMethod method = ShadowMethod::Cascaded; // --shadow-method csm|rt (M6-3, 결정 0045)
    RtShadowSettings rt;                 // method가 RayTraced일 때
    uint32_t cascadeCount = 4;           // --csm-cascades 1..4
    uint32_t mapSize = 2048;             // --shadow-map-size (캐스케이드 하나의 한 변)
    ShadowFilter filter = ShadowFilter::Pcf3x3; // --shadow-filter 1|3x3|5x5
    float distance = 40.0f;              // --shadow-distance (m)
    float splitLambda = 0.75f;           // --csm-split-lambda (0 균등 .. 1 로그)
    bool stabilize = true;               // --csm-stabilize on|off (텍셀 스냅, 끄면 비교용)
    // 바이어스 (M5-5에 0038의 바이어스 훑기를 재려고 설정으로 옮겼다. 기본값은 M5-3의 DeferredPasses 상수 그대로).
    float slopeBias = 1.5f;              // --shadow-slope-bias (섀도우 PSO SlopeScaledDepthBias → 바꾸면 PSO)
    float normalOffsetTexels = 1.5f;     // --shadow-normal-offset (라이팅 노멀 오프셋, 텍셀 월드 크기의 배수 → 상수)

    bool operator==(const ShadowSettings&) const = default;
};

// 반사를 어떻게 만드나 (--reflections, M6-4, 결정 0046).
enum class ReflectionMethod : uint8_t
{
    Off,       // 고정 앰비언트의 EnvBRDF 근사만 (결정 0034, 기본)
    RayTraced, // inline RayQuery 반사 광선. TLAS가 있어야 한다 (없으면 그 프레임은 반사 없이 그린다)
};

// 반사 텍스처 해상도 (--rt-reflection-resolution, 결정 0046).
enum class RtReflectionResolution : uint8_t
{
    Full, // 화면과 같다 (기본)
    Half, // 가로·세로 절반. 2x2 블록의 왼쪽 위 픽셀 하나로 쏘고 합성은 가장 가까운 값을 읽는다
};

// 반사 광선 방향 (--rt-reflection-sampling, 결정 0046).
enum class RtReflectionSampling : uint8_t
{
    Mirror, // 거울 방향 하나 + roughness 문턱 (노이즈 없음, 기본)
    Ggx,    // GGX VNDF 표본 1 spp (픽셀·프레임 난수. 노이즈는 M6-5 디노이즈가 맡는다)
};

// hit 지점 텍스처 밉 (--rt-reflection-mip, 결정 0046).
enum class RtReflectionMip : uint8_t
{
    Zero,    // 밉 0 (RT 섀도우 알파 테스트와 같다)
    RayCone, // ray cone (픽셀 각 × 광선 길이, 삼각형 uv/월드 넓이, 입사각)
};

// 반사를 화면에 더하는 자리 (--rt-reflection-composite, 결정 0046).
enum class RtReflectionComposite : uint8_t
{
    Pass,     // 라이팅 뒤 합성 패스: HDR에 가산 블렌드 (라이팅 PSO는 그대로, 비교용)
    Lighting, // 라이팅 셰이더 안에서 반사 앰비언트 자리를 바꾼다 (*Reflect 진입점, 기본)
};

// 확인용 머티리얼 덮어쓰기 (--rt-reflection-override, 결정 0046). 반사 항에만 쓴다 (직접광·확산은 G-buffer 값 그대로).
enum class RtReflectionOverride : uint8_t
{
    None,
    Floor, // 위를 향한 면 (노멀 y > 0.9)
    All,
};

// RT 반사 디노이즈 (--rt-denoise, M6-5, 결정 0047).
enum class RtDenoiseMode : uint8_t
{
    Auto,     // 표본이 GGX면 Full, 거울이면 Off (거울 방향은 노이즈가 없다, 기본)
    Off,      // 반사 텍스처를 그대로 라이팅이 읽는다 (M6-4)
    Temporal, // 모션 벡터(카메라) reprojection으로 history에 누적만
    Full,     // temporal + 깊이·노멀 가중 à-trous spatial 필터
};

// history를 앞 프레임 어디서 읽나 (--rt-denoise-reprojection, 결정 0047).
enum class RtDenoiseReprojection : uint8_t
{
    Surface,     // 표면 위치의 모션 벡터 (TAA와 같은 0039의 식)
    HitDistance, // 반사 속 가상 위치(표면 + 시선 방향 × hit 거리)를 앞 카메라로 투영. 맞지 않으면 표면으로 (기본)
};

// history 텍스처의 수명 (--rt-denoise-history, 결정 0047).
enum class RtDenoiseHistory : uint8_t
{
    Pair, // 렌더러의 committed 쌍을 번갈아 import (0040의 TAA와 같은 방식, 기본)
    Copy, // committed 한 벌 + 이 프레임 결과(transient)를 그래프 패스로 복사
};

// RT 반사 디노이즈 설정 (M6-5, 결정 0047). 모드(해석한 값)·spatial 횟수·history 수명은 그래프, 나머지는 상수 단계다.
struct RtDenoiseSettings
{
    RtDenoiseMode mode = RtDenoiseMode::Auto;                             // --rt-denoise auto|off|temporal|full
    RtDenoiseReprojection reprojection = RtDenoiseReprojection::HitDistance; // --rt-denoise-reprojection surface|hit
    RtDenoiseHistory history = RtDenoiseHistory::Pair;                    // --rt-denoise-history pair|copy
    uint32_t maxHistoryFrames = 8;   // --rt-denoise-history-frames N (누적 비중의 하한 = 1 / N, 1..64)
    bool clamp = true;               // --rt-denoise-clamp on|off (history를 지금 3x3 YCoCg 평균 ± 표준편차 상자로 자름)
    uint32_t spatialPasses = 2;      // --rt-denoise-spatial-passes N (Full의 à-trous 반복, 1..4, 간격 1, 2, 4, 8)

    bool operator==(const RtDenoiseSettings&) const = default;
};

// RT 반사 설정 (M6-4, 결정 0046). 켬/끔·해상도·합성 자리는 그래프, 라이팅 안 합성이 켜지거나 꺼지면 PSO, 나머지는 상수 단계다.
struct ReflectionSettings
{
    ReflectionMethod method = ReflectionMethod::Off;               // --reflections off|rt
    RtReflectionResolution resolution = RtReflectionResolution::Full; // --rt-reflection-resolution full|half
    RtReflectionSampling sampling = RtReflectionSampling::Mirror;  // --rt-reflection-sampling mirror|ggx
    // perceptual roughness가 이 값 이상이면 광선 없이 앰비언트. 그 아래 fade 폭에서 반사 가중이 0 → 1.
    float maxRoughness = 0.5f;                                     // --rt-reflection-max-roughness
    float roughnessFade = 0.1f;                                    // --rt-reflection-roughness-fade
    RtReflectionMip mip = RtReflectionMip::RayCone;                // --rt-reflection-mip zero|cone
    bool hitShadows = true;                                        // --rt-reflection-hit-shadows on|off (hit 지점 섀도우 광선)
    bool alphaTest = true;                                         // --rt-reflection-alpha-test on|off (끄면 FORCE_OPAQUE)
    RtReflectionComposite composite = RtReflectionComposite::Lighting; // --rt-reflection-composite lighting|pass
    float normalOffsetPixels = 1.0f;                               // --rt-reflection-normal-offset (화면 픽셀 크기의 배수, 0045와 같은 식)
    RtReflectionOverride materialOverride = RtReflectionOverride::None; // --rt-reflection-override none|floor|all
    float overrideRoughness = 0.05f;                               // --rt-reflection-override-roughness
    float overrideMetallic = 0.0f;                                 // --rt-reflection-override-metallic
    RtDenoiseSettings denoise;                                     // M6-5, 결정 0047
    // GGX 표본 난수 씨앗에 더하는 값 (--rt-reflection-seed-offset, M6-6 측정용). 0이면 씨앗 = 프레임 번호라 화면이 그대로다.
    // 정지 화면의 기준(다른 씨앗으로 누적)과 평가 대상이 표본을 공유하지 않게 한다.
    uint32_t seedOffset = 0;

    bool operator==(const ReflectionSettings&) const = default;
};

// 레이트레이싱 (M6-2, 결정 0043, 0044). 씬을 올릴 때 BLAS(--rt-blas, 0042)가 있어야 쓴다. BLAS가 없으면 렌더러가 TLAS를 만들지 않고
// RT 디버그 보기는 보통 경로로 그린다 (로그 한 줄).
struct RayTracingSettings
{
    // 프레임마다 씬 프록시로 TLAS를 갱신한다 (--rt-tlas on|off). 그래프에 TlasBuild 패스가 들어가고 화면은 바뀌지 않는다.
    bool tlas = false;
    RayTracing::TlasUpdateMode update = RayTracing::TlasUpdateMode::Auto; // --rt-tlas-update auto|rebuild|refit
    // Auto에서 refit을 몇 번 이어 한 뒤 rebuild하나 (--rt-tlas-rebuild-interval, 0이면 구성이 바뀔 때만).
    // 기본 32: 흘러가는 큐브 256·1024개에서 16~64가 같은 최저, 128부터 느려진다 (M9-5, 결정 0066). 움직임이 없으면 Skip이라 닿지 않는다.
    uint32_t rebuildInterval = 32;
    // 스킨드 프록시 BLAS 갱신 (M10-3, 결정 0074). 스킨드 프록시가 TLAS에 들어갈 때만 쓴다.
    RayTracing::DeformingBlasSettings skinnedBlas;

    bool operator==(const RayTracingSettings&) const = default;
};

struct RenderFeatures
{
    RenderPath renderPath = RenderPath::Deferred;
    GBufferLayout gbufferLayout = GBufferLayout::OctRG16;
    HdrFormat hdrFormat = HdrFormat::RGBA16F;
    LightingPassType lightingPass = LightingPassType::Pixel;
    DebugView debugView = DebugView::None;
    ShadowSettings shadows;
    DepthMode depthMode = DepthMode::Standard;
    MotionVectorMode motionVectors = MotionVectorMode::Depth;
    // 오브젝트 모션 (M9-1, 결정 0051): 씬과 같이 그리는 동적 프록시의 모션 벡터에 오브젝트별 앞 world 행렬을 쓴다 (--object-motion on|off).
    // 끄면 동적 프록시도 카메라 모션만 갖는다 (M5의 결과, 고스팅 비교용). 동적 프록시가 없으면 화면이 같다.
    bool objectMotion = true;
    TaaSettings taa;
    // render graph split barrier (--split-barriers on|off, 결정 0036, M5-5). 화면은 바꾸지 않고 배리어 기록만 바꾼다.
    // 큐브 장면과 포워드 경로에도 적용된다 (그 프레임은 틈 있는 전이가 back buffer뿐이다).
    bool splitBarriers = false;
    RayTracingSettings rayTracing;
    ReflectionSettings reflections; // M6-4

    bool operator==(const RenderFeatures&) const = default;
};

// 실행 중 바꾸기 (M5-5, 결정 0041). App이 ImGui나 --feature-cycle로 바꾼 값을 렌더 커맨드(RenderCommands::SetRenderFeatures)로
// 넘기고, 렌더 쪽이 그 명령을 실행할 때 아래 분류대로 적용한다.
//
// - 상수만: 디버그 보기 값, TAA clamp·history 필터·비율·dilation·jitter 길이, 그림자 거리·분할·안정화. 다음 프레임 상수에 들어간다.
// - 그래프 모양: TAA 켬/끔(Velocity, MotionVectors·TemporalAA 패스), 그림자 켬/끔(ShadowMap, ShadowDepth), 모션 보기,
//   split barrier, 캐스케이드 수·맵 크기, TLAS 켬/끔과 RT 디버그 보기 (M6-2), RT 반사 켬/끔·해상도·합성 자리·반사 보기 (M6-4), 반사 디노이즈의 실제 모드·history 수명·spatial 반복 수 (M6-5, auto는 표본 방식을 따르므로 표본 방식 변경도 여기다). 디노이즈 reprojection·누적 길이·clamp는 상수다. TLAS 갱신 방식은 상수 단계다 (다음 프레임의 동작 선택). 그래프는 프레임마다 다시 선언하므로 다음 프레임 그래프가 새 모양으로 Compile한다
//   (transient는 캐시에 남거나 새로 만들어진다, 결정 0028).
// - PSO: 아래 RenderFeaturesNeedPipelines가 참인 변경. 렌더 쪽이 새 PSO를 만들고 옛 PSO·루트 시그니처를 지연 삭제 큐로 넘긴다.
enum class RenderFeatureChange : uint8_t
{
    None,
    Constants,
    Graph,
    Pipelines,
};

// 서로 맞지 않는 조합을 고친다 (실행 인자 검사와 같은 규칙, 경고는 내지 않는다):
// - 디퍼드가 아니면 디버그 보기, 그림자, reversed-Z, TAA, 모션 벡터를 끈다.
// - 캐스케이드·섀도우 보기와 reversed-Z는 그림자 켬에서만.
// - 모션 보기가 아닌 디버그 보기에서는 TAA를 쓰지 않는다.
// - TAA나 모션 보기에 모션 벡터가 없으면 Depth.
// - RT 디버그 보기는 TLAS를 켠다 (M6-2).
// - RT 섀도우(그림자 켬 + RayTraced)는 TLAS를 켜고, 캐스케이드 보기를 섀도우 보기로 바꾼다 (M6-3).
// - RT 반사(디퍼드 + RayTraced)는 TLAS를 켠다. 반사 보기는 RT 반사에서만 (M6-4).
// 무엇이든 고쳤으면 true.
bool NormalizeRenderFeatures(RenderFeatures& features);

// PSO(DeferredPasses, TemporalPasses)를 다시 만들어야 하는 변경인가: G-buffer 레이아웃, HDR 포맷, 라이팅 패스 종류, 그림자 켬/끔,
// 그림자 필터, 깊이 규약, G-buffer 모션 벡터(네 번째 타깃) 여부, 그림자 방식(CSM/RT)과 RT 섀도우 패스 위치 (M6-3),
// 라이팅 안 RT 반사 합성 여부 (M6-4).
bool RenderFeaturesNeedPipelines(const RenderFeatures& from, const RenderFeatures& to);

// 가장 무거운 처리 단계 (위 분류). 같으면 None.
RenderFeatureChange ClassifyRenderFeatureChange(const RenderFeatures& from, const RenderFeatures& to);
const char* RenderFeatureChangeName(RenderFeatureChange value);

const char* RenderPathName(RenderPath value);
const char* GBufferLayoutName(GBufferLayout value);
const char* HdrFormatName(HdrFormat value);
const char* LightingPassTypeName(LightingPassType value);
const char* DebugViewName(DebugView value);
const char* ShadowFilterName(ShadowFilter value);
const char* DepthModeName(DepthMode value);
const char* MotionVectorModeName(MotionVectorMode value);
const char* TaaClampName(TaaClamp value);
const char* TaaHistoryFilterName(TaaHistoryFilter value);
const char* ShadowMethodName(ShadowMethod value);
const char* RtShadowPassName(RtShadowPass value);
const char* RtShadowCullName(RtShadowCull value);
const char* ReflectionMethodName(ReflectionMethod value);
const char* RtReflectionResolutionName(RtReflectionResolution value);
const char* RtReflectionSamplingName(RtReflectionSampling value);
const char* RtReflectionMipName(RtReflectionMip value);
const char* RtReflectionCompositeName(RtReflectionComposite value);
const char* RtReflectionOverrideName(RtReflectionOverride value);
const char* RtDenoiseModeName(RtDenoiseMode value);
const char* RtDenoiseReprojectionName(RtDenoiseReprojection value);
const char* RtDenoiseHistoryName(RtDenoiseHistory value);

// RT 섀도우가 이 설정에서 쓰이나 (디퍼드 + 그림자 켬 + RayTraced). TLAS가 있는지는 렌더러가 프레임마다 따로 본다.
bool UsesRayTracedShadows(const RenderFeatures& features);
// RT 반사가 이 설정에서 쓰이나 (디퍼드 + RayTraced, M6-4). TLAS가 있는지는 렌더러가 프레임마다 따로 본다.
bool UsesRayTracedReflections(const RenderFeatures& features);
// RT 반사를 라이팅 셰이더 안에서 합성하나 (DeferredPasses가 *Reflect PSO를 만든다).
bool UsesLightingReflectionComposite(const RenderFeatures& features);
// 디노이즈 모드의 실제 값 (Auto → 표본이 GGX면 Full, 거울이면 Off. M6-5, 결정 0047). 반사가 없어도 설정만으로 정한다.
RtDenoiseMode ResolveRtDenoiseMode(const ReflectionSettings& reflections);
// RT 반사를 쓰고 디노이즈가 Off가 아닌가.
bool UsesReflectionDenoise(const RenderFeatures& features);

// 실행 인자 값. 모르는 이름이면 false (out은 그대로).
bool ParseRenderPath(std::wstring_view name, RenderPath& out);
bool ParseGBufferLayout(std::wstring_view name, GBufferLayout& out);
bool ParseHdrFormat(std::wstring_view name, HdrFormat& out);
bool ParseLightingPassType(std::wstring_view name, LightingPassType& out);
bool ParseDebugView(std::wstring_view name, DebugView& out);
bool ParseShadowFilter(std::wstring_view name, ShadowFilter& out);
bool ParseDepthMode(std::wstring_view name, DepthMode& out);
bool ParseMotionVectorMode(std::wstring_view name, MotionVectorMode& out);
bool ParseTaaClamp(std::wstring_view name, TaaClamp& out);
bool ParseTaaHistoryFilter(std::wstring_view name, TaaHistoryFilter& out);
bool ParseShadowMethod(std::wstring_view name, ShadowMethod& out);
bool ParseRtShadowPass(std::wstring_view name, RtShadowPass& out);
bool ParseRtShadowCull(std::wstring_view name, RtShadowCull& out);
bool ParseReflectionMethod(std::wstring_view name, ReflectionMethod& out);
bool ParseRtReflectionResolution(std::wstring_view name, RtReflectionResolution& out);
bool ParseRtReflectionSampling(std::wstring_view name, RtReflectionSampling& out);
bool ParseRtReflectionMip(std::wstring_view name, RtReflectionMip& out);
bool ParseRtReflectionComposite(std::wstring_view name, RtReflectionComposite& out);
bool ParseRtReflectionOverride(std::wstring_view name, RtReflectionOverride& out);
bool ParseRtDenoiseMode(std::wstring_view name, RtDenoiseMode& out);
bool ParseRtDenoiseReprojection(std::wstring_view name, RtDenoiseReprojection& out);
bool ParseRtDenoiseHistory(std::wstring_view name, RtDenoiseHistory& out);
