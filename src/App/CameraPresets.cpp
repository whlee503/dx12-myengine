#include "App/CameraPresets.h"

#include <algorithm>
#include <iterator>

namespace
{
    constexpr float kPi = 3.14159265358979f;
    constexpr float kFovY = 60.0f * kPi / 180.0f;
    // Sponza 크기(약 30 × 12 × 18)에 맞춘다. 깊이 정밀도는 결정 0005 (reversed-Z는 측정 예정).
    constexpr float kNearZ = 0.1f;
    constexpr float kFarZ = 100.0f;

    // 바꾸면 이전 측정과 화면이 달라진다. 추가만 하고 고치지 않는다.
    constexpr CameraPreset kPresets[] = {
        // 0: 1층 한쪽 끝에서 긴 축을 따라 반대쪽 끝을 본다. 기둥, 아치, 바닥, 휘장이 모두 들어온다.
        { "nave", { 0.80f, 0.20f, 0.50f }, { 0.10f, 0.30f, 0.50f } },
        // 1: 1층 회랑 안에서 대각선으로. 가까운 기둥, 우물, 아치 천장이 크게 보인다.
        { "corner", { 0.15f, 0.20f, 0.30f }, { 0.60f, 0.25f, 0.65f } },
        // 2: 2층 회랑 높이에서 중정 건너편을 본다.
        { "gallery", { 0.55f, 0.50f, 0.22f }, { 0.45f, 0.35f, 0.85f } },
        // 3: 중정 위 지붕 높이에서 비스듬히 내려다본다 (멀고 기울어진 면이 많아 작은 밉 단계가 많이 쓰인다).
        { "overview", { 0.62f, 0.78f, 0.50f }, { 0.22f, 0.05f, 0.50f } },
    };

    Math::Vec3 Lerp(const Math::Vec3& a, const Math::Vec3& b, const Math::Vec3& t)
    {
        return { a.x + (b.x - a.x) * t.x, a.y + (b.y - a.y) * t.y, a.z + (b.z - a.z) * t.z };
    }
}

uint32_t CameraPresets::Count()
{
    return static_cast<uint32_t>(std::size(kPresets));
}

const CameraPreset& CameraPresets::Get(uint32_t index)
{
    return kPresets[std::min(index, Count() - 1)];
}

Math::Vec3 CameraPresets::WorldPoint(const Math::Vec3& normalized, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax)
{
    return Lerp(boundsMin, boundsMax, normalized);
}

CameraSetup CameraPresets::Setup(const CameraPreset& preset, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax, float aspect)
{
    return SetupLookAt(WorldPoint(preset.eye, boundsMin, boundsMax), WorldPoint(preset.target, boundsMin, boundsMax), aspect);
}

CameraSetup CameraPresets::SetupLookAt(const Math::Vec3& eye, const Math::Vec3& target, float aspect)
{
    CameraSetup setup;
    setup.view = Math::Mat4::LookAtLH(eye, target, Math::Vec3(0.0f, 1.0f, 0.0f));
    setup.fovY = kFovY;
    setup.aspect = aspect;
    setup.nearZ = kNearZ;
    setup.farZ = kFarZ;
    return setup;
}

Math::Mat4 CameraPresets::ViewProjection(const CameraSetup& setup, bool reversedZ)
{
    const Math::Mat4 projection = reversedZ ? Math::Mat4::PerspectiveFovLH(setup.fovY, setup.aspect, setup.farZ, setup.nearZ)
                                            : Math::Mat4::PerspectiveFovLH(setup.fovY, setup.aspect, setup.nearZ, setup.farZ);
    return setup.view * projection;
}

Math::Mat4 CameraPresets::ViewProjection(const CameraPreset& preset, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax, float aspect)
{
    const Math::Vec3 eye = WorldPoint(preset.eye, boundsMin, boundsMax);
    const Math::Vec3 target = WorldPoint(preset.target, boundsMin, boundsMax);
    const Math::Mat4 view = Math::Mat4::LookAtLH(eye, target, Math::Vec3(0.0f, 1.0f, 0.0f));
    const Math::Mat4 projection = Math::Mat4::PerspectiveFovLH(kFovY, aspect, kNearZ, kFarZ);
    return view * projection;
}
