#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"

#include <cstdint>

// App이 프레임마다 프레임 명령(FrameDesc)에 담아 넘기는 시점과 그리기 설정. 값으로 복사된다.
// 오브젝트 데이터는 여기 없고 렌더 쪽 씬 프록시(Renderer/SceneProxy.h)에 있다 (M3-1).
// 셰이더 쪽 레이아웃: shaders/MeshCommon.hlsli

// 오브젝트 하나의 GPU 데이터. HLSL ObjectData(StructuredBuffer 원소)와 같은 배치다.
// 행렬은 전치하지 않고 올린다 (셰이더는 -Zpr, 결정 0005).
struct SceneObject
{
    Math::Mat4 world;
    Math::Vec4 color;
};
static_assert(sizeof(SceneObject) == 80, "HLSL ObjectData와 크기가 같아야 한다");

// 오브젝트를 그리는 방법. CPU 기록 비용과 draw 수를 바꾸는 축이다 (결정 0012).
enum class MeshDrawMode : uint32_t
{
    // DrawIndexedInstanced 한 번에 오브젝트 전부.
    Instanced,
    // 오브젝트마다 루트 상수(objectBase) 설정 + DrawIndexedInstanced 한 번. CPU 기록 비용과 draw 수가 오브젝트 수에 비례한다.
    DrawPerObject,
};

struct SceneView
{
    Math::Mat4 viewProjection;
    // 카메라 위치 (월드 공간). 디퍼드 라이팅의 시선 벡터에 쓴다 (M5-1). 포워드 경로는 읽지 않는다.
    Math::Vec3 cameraPosition{ 0.0f, 0.0f, 0.0f };
    // 빛이 나아가는 방향 (월드 공간). Renderer가 정규화한다.
    Math::Vec3 lightDirection{ 0.0f, -1.0f, 0.0f };
    // 디퍼드 라이팅의 앰비언트 색 (선형, 결정 0034의 고정 앰비언트). RT 반사의 hit 셰이딩과 반사 합성도 같은 값을 쓴다.
    // 기본값이 M5부터의 렌더러 상수라 myengine은 넣지 않는다. 게임은 레벨 조명으로 정한다 (M11-3, 결정 0087). 포워드 경로는 읽지 않는다.
    Math::Vec3 ambientColor{ 0.26f, 0.29f, 0.34f };
    // 카메라의 뷰 행렬과 투영 값 (M5-3). 캐스케이드 섀도우 분할에 쓴다. viewProjection은 이 값으로 만든 것이어야 한다
    // (cameraFovY가 0이면 없다: 그림자를 그리지 않는다). 포워드 경로는 읽지 않는다.
    Math::Mat4 cameraView;
    float cameraFovY = 0.0f;
    float cameraAspect = 1.0f;
    float cameraNearZ = 0.1f;
    float cameraFarZ = 100.0f;
    // 앞 프레임의 viewProjection (M5-4, 결정 0039). 모션 벡터가 쓴다. jitter는 둘 다 없다 (Renderer가 G-buffer에만 넣는다).
    // App이 앞 프레임 값을 프레임 데이터로 넘기므로 렌더 스레드 켬/끔이 같은 값을 받는다. cameraCut이면 viewProjection과 같게 둔다.
    Math::Mat4 previousViewProjection;
    // 카메라가 이어지지 않았다 (씬의 첫 프레임, 시점 바꾸기, 창 비율 변경). TAA history를 버린다 (결정 0040).
    bool cameraCut = true;
    float timeSeconds = 0.0f;
    MeshDrawMode drawMode = MeshDrawMode::Instanced;
    // GPU 부하 조절: 메시 패스의 픽셀 셰이더가 픽셀마다 이 횟수만큼 계산을 반복한다. 0이면 반복하지 않는다 (결정 0012).
    uint32_t pixelShaderIterations = 0;
    // Renderer에 올린 glTF 씬(RenderCommands::LoadScene)을 씬 프록시로 그린다. 그때 큐브 프록시는 그리지 않는다.
    // 씬이 없으면 무시한다.
    bool drawScene = false;
};
