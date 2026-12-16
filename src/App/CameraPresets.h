#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"

#include <cstdint>

// 측정용 고정 시점 (M2-4). --camera N으로 고르고, 키 V로 돌아가며 바꾼다.
// 이후 단계의 측정이 같은 화면을 다시 그릴 수 있게 시점을 숫자로 고정한다.
//
// 시점은 씬 월드 AABB 안의 비율 좌표(0~1)로 적는다. 같은 씬이면 언제나 같은 위치이고, 다른 glTF에도 쓸 수 있다.
// 이름과 의도는 Sponza 기준이다 (Sponza AABB 약 (-15.4, -1.0, -8.8) ~ (14.4, 11.4, 9.5), 긴 축이 X).
struct CameraPreset
{
    const char* name;
    Math::Vec3 eye;    // AABB 안의 비율 좌표
    Math::Vec3 target; // AABB 안의 비율 좌표
};

// 시점 하나의 뷰 행렬과 투영 값 (M5-3: 캐스케이드 섀도우 분할이 투영 값을 따로 쓴다).
struct CameraSetup
{
    Math::Mat4 view;
    float fovY = 0.0f;
    float aspect = 1.0f;
    float nearZ = 0.0f;
    float farZ = 0.0f;
};

namespace CameraPresets
{
    uint32_t Count();
    const CameraPreset& Get(uint32_t index);

    // AABB와 화면 비율로 view * projection (행 벡터 규약, 결정 0005).
    Math::Mat4 ViewProjection(const CameraPreset& preset, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax, float aspect);
    // reversedZ면 near와 far를 바꿔 넣은 투영 (near → 1, far → 0, 결정 0005의 측정 예정). 아니면 위와 같은 값이다.
    Math::Mat4 ViewProjection(const CameraSetup& setup, bool reversedZ);
    CameraSetup Setup(const CameraPreset& preset, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax, float aspect);
    // 월드 좌표의 눈과 바라보는 점으로 (M5-4 카메라 경로). 시야각, near, far는 고정 시점과 같다.
    CameraSetup SetupLookAt(const Math::Vec3& eye, const Math::Vec3& target, float aspect);
    // 월드 좌표 시점 (로그용).
    Math::Vec3 WorldPoint(const Math::Vec3& normalized, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax);
}
