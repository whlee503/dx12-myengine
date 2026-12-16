#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"

#include <cstdint>

// 디렉셔널 라이트의 캐스케이드 섀도우맵 계산 (M5-3, 결정 0038). D3D12에 의존하지 않는다 (단위 테스트가 그대로 부른다).
//
// - 분할: 균등 분할과 로그 분할을 lambda로 섞는다 (practical split, Zhang 2006). 마지막 캐스케이드의 끝은 그림자 거리.
// - 경계 구: 캐스케이드마다 카메라 절두체 조각(앞 캐스케이드의 경계 띠만큼 앞으로 늘린 것)을 덮는 최소 구.
//   구의 반지름은 카메라 회전과 위치에 상관없이 분할 거리와 시야각만으로 정해진다 → 섀도우맵 한 텍셀의 월드 크기가 프레임마다 같다.
// - 안정화: 라이트 뷰(회전만, 카메라와 상관없다)에서 구 중심을 텍셀 크기 격자로 내린다 → 카메라가 움직여도 섀도우맵 텍셀 격자가
//   월드에 고정되고, 캐스케이드 원점은 텍셀 단위로만 움직인다 (반짝임 없음).
// - 깊이 범위: 구의 앞뒤 [중심 - r, 중심 + r]. 그보다 빛 쪽의 가림체는 래스터라이저 depth clip을 꺼서 0으로 눌러 그린다
//   (pancaking, 섀도우 PSO의 DepthClipEnable = FALSE).
namespace CascadeShadows
{
    inline constexpr uint32_t kMaxCascades = 4;
    // PCF 커널과 노멀 오프셋이 섀도우맵 가장자리 밖을 읽지 않게 구 둘레에 남기는 텍셀 수.
    inline constexpr float kBorderTexels = 4.0f;

    struct Settings
    {
        uint32_t cascadeCount = 4;
        uint32_t mapSize = 2048;     // 캐스케이드 하나의 텍셀 수 (정사각형)
        float maxDistance = 40.0f;   // 그림자 거리 (카메라 시선 방향 깊이, m). 카메라 far보다 크면 far로 줄인다
        float splitLambda = 0.75f;   // 0 = 균등, 1 = 로그
        float blendFraction = 0.1f;  // 캐스케이드 끝에서 다음 캐스케이드와 섞는 띠 (그 캐스케이드 범위에 대한 비율)
        bool stabilize = true;       // 텍셀 격자 스냅 (끄면 비교용: 구 중심을 그대로 쓴다)
    };

    // 카메라 (원근, 결정 0005의 왼손 [0, 1]). view는 월드 → 뷰.
    struct Camera
    {
        Math::Mat4 view;
        float fovY = 1.0f;
        float aspect = 1.0f;
        float nearZ = 0.1f;
        float farZ = 100.0f;
    };

    struct Cascade
    {
        Math::Mat4 viewProjection;  // 월드 → 섀도우 clip (직교, z [0, 1])
        float splitNear = 0.0f;     // 이 캐스케이드가 맡는 시선 깊이 범위 (경계 띠 제외)
        float splitFar = 0.0f;
        Math::Vec3 centerLight;     // 라이트 뷰 공간의 구 중심 (안정화 뒤)
        float radius = 0.0f;        // 테두리 텍셀을 더한 반지름 (직교 투영 반폭)
        float texelWorldSize = 0.0f;// 텍셀 하나의 월드 크기 = 2 × radius / mapSize
        // 섀도우 텍스처 원점(왼쪽 위 = 라이트 x 최소, y 최대)의 라이트 뷰 좌표를 텍셀 크기로 나눈 값. 안정화하면 정수다 (단위 테스트).
        double originTexelX = 0.0;
        double originTexelY = 0.0;
    };

    struct Result
    {
        Cascade cascades[kMaxCascades];
        uint32_t count = 0;
        float maxDistance = 0.0f;   // 실제 그림자 거리 (카메라 far 이하)
        Math::Mat4 lightView;       // 월드 → 라이트 뷰 (회전만)
        Math::Vec3 cameraPosition;
        Math::Vec3 cameraForward;   // 월드 공간 시선 방향 (셰이더가 시선 깊이 = dot(P - position, forward)를 구한다)
    };

    // 분할 거리 index (0..count). 0은 nearZ, count는 farZ.
    float SplitDistance(uint32_t index, uint32_t count, float nearZ, float farZ, float lambda);

    // 빛이 나아가는 방향(정규화 전이어도 된다)으로 보는 라이트 뷰. 원점에 있고 회전만 한다.
    Math::Mat4 LightView(const Math::Vec3& lightDirection);

    // 시선 깊이 [sliceNear, sliceFar]의 절두체 조각을 덮는 최소 구. 중심은 시선 축 위의 깊이 centerDepth.
    void SliceBoundingSphere(float fovY, float aspect, float sliceNear, float sliceFar, float& centerDepth, float& radius);

    Result Compute(const Settings& settings, const Camera& camera, const Math::Vec3& lightDirection);
}
