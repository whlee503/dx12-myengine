// 메시 패스의 루트 시그니처 레이아웃. C++ 쪽은 src/Renderer/MeshPass.h(RootParam, DrawConstants)와 SceneView.h다.
// 근거: docs/decisions/0018-bindless-root-signature.md (0007의 4를 대체)
//
// 행렬은 -Zpr(행 우선 패킹)로 컴파일하므로 C++의 Math::Mat4를 전치하지 않고 받는다. 곱은 mul(v, M)이다 (결정 0005).
//
// 루트 시그니처 (플래그 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED, 디스크립터 테이블 없음)
//   0: 루트 CBV  b0  FrameConstants (업로드 링, 프레임마다)
//   1: 루트 상수 b1  DrawConstants  (DWORD 6개. 앞 둘과 materialBufferIndex, previousObjectOffset은 패스마다, objectBase와
//                                  materialIndex는 draw마다)
//   static sampler s0~s3
// 버퍼와 텍스처는 모두 ResourceDescriptorHeap[index]로 읽는다 (SM 6.6). 인덱스는 bindless 힙의 번호다 (결정 0017).

#ifndef MESH_COMMON_HLSLI
#define MESH_COMMON_HLSLI

// C++ RHI::DescriptorHeap::kInvalidIndex와 같다. 아직 붙지 않은 자리(머티리얼, M2-4)에 넣는다.
static const uint kInvalidDescriptorIndex = 0xFFFFFFFF;

struct FrameConstants
{
    float4x4 viewProjection;
    // 빛이 나아가는 방향 (월드 공간, 정규화).
    float3 lightDirection;
    float time;
    // GPU 부하 조절 (M1-5, 결정 0012). 픽셀 셰이더가 픽셀마다 이 횟수만큼 계산을 반복한다.
    uint pixelShaderIterations;
    uint3 padding;
    // 모션 벡터 (M5-4, --motion-vectors gbuffer만 읽는다). jitter 없는 지금 viewProjection과 앞 프레임 viewProjection.
    float4x4 motionViewProjection;
    float4x4 previousViewProjection;
};

struct ObjectData
{
    // 균등 스케일만 쓴다. 노멀도 이 행렬로 돌린다 (비균등 스케일이면 역전치가 필요하다).
    float4x4 world;
    float4 color;
};
// ByteAddressBuffer에서 읽을 때의 원소 크기 (C++ SceneObject와 같다).
static const uint kObjectDataSize = 80;

struct DrawConstants
{
    // 오브젝트 배열을 담은 ByteAddressBuffer의 bindless 인덱스. 업로드 링 전체를 덮는 고정 SRV다.
    uint objectBufferIndex;
    // 그 버퍼 안에서 이번 프레임 오브젝트 배열의 바이트 오프셋 (업로드 링 할당 위치, 16바이트 정렬).
    uint objectBufferOffset;
    // 이 draw의 첫 오브젝트. SV_InstanceID는 StartInstanceLocation을 포함하지 않으므로 직접 더한다.
    uint objectBase;
    // 머티리얼 버퍼의 bindless 인덱스와 그 안의 머티리얼 번호 (M2-4가 채운다. 그 전에는 kInvalidDescriptorIndex).
    uint materialBufferIndex;
    uint materialIndex;
    // 앞 world 행렬 배열(float4x4, 64 B)의 바이트 오프셋. 같은 버퍼(objectBufferIndex)다. 오브젝트 모션을 쓰는 동적 메시 PSO만
    // 읽는다 (M9-1, 결정 0051).
    uint previousObjectOffset;
};

ConstantBuffer<FrameConstants> g_frame : register(b0);
ConstantBuffer<DrawConstants> g_draw : register(b1);

// static sampler (MeshPass::CreateRootSignature와 같은 순서). 텍스처는 M2-4부터 읽는다.
SamplerState g_linearWrap : register(s0);       // 트라이리니어, wrap (glTF 기본 샘플러)
SamplerState g_anisotropicWrap : register(s1);  // 비등방 16x, wrap
SamplerState g_linearClamp : register(s2);
SamplerState g_pointClamp : register(s3);

ObjectData LoadObject(uint objectIndex)
{
    // 인덱스는 draw 안에서 균일하므로 NonUniformResourceIndex가 필요 없다.
    ByteAddressBuffer objects = ResourceDescriptorHeap[g_draw.objectBufferIndex];
    const uint address = g_draw.objectBufferOffset + objectIndex * kObjectDataSize;
    // 행렬은 행 네 개를 읽어 만든다. float4x4(r0, r1, r2, r3)는 패킹과 상관없이 행으로 채운다 (M1의 StructuredBuffer + -Zpr과 같은 값).
    ObjectData object;
    object.world = float4x4(
        objects.Load<float4>(address + 0),
        objects.Load<float4>(address + 16),
        objects.Load<float4>(address + 32),
        objects.Load<float4>(address + 48));
    object.color = objects.Load<float4>(address + 64);
    return object;
}

// 앞 프레임 world 행렬 (M9-1, 결정 0051). LoadObject와 같은 번호, 같은 버퍼의 다른 배열이다.
float4x4 LoadPreviousWorld(uint objectIndex)
{
    ByteAddressBuffer objects = ResourceDescriptorHeap[g_draw.objectBufferIndex];
    const uint address = g_draw.previousObjectOffset + objectIndex * 64;
    return float4x4(
        objects.Load<float4>(address + 0),
        objects.Load<float4>(address + 16),
        objects.Load<float4>(address + 32),
        objects.Load<float4>(address + 48));
}

#endif
