#include "App/CameraPath.h"

#include "App/CameraPresets.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr double kTwoPi = 6.283185307179586;

    Math::Vec3 Lerp(const Math::Vec3& a, const Math::Vec3& b, float t)
    {
        return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };
    }
}

const char* CameraPath::ModeName(CameraPathMode mode)
{
    switch (mode)
    {
    case CameraPathMode::Orbit: return "orbit";
    case CameraPathMode::Presets: return "presets";
    case CameraPathMode::None:
    default: return "none";
    }
}

bool CameraPath::ParseMode(std::wstring_view name, CameraPathMode& out)
{
    if (name == L"none") { out = CameraPathMode::None; return true; }
    if (name == L"orbit") { out = CameraPathMode::Orbit; return true; }
    if (name == L"presets") { out = CameraPathMode::Presets; return true; }
    return false;
}

CameraPose CameraPath::PresetPose(uint32_t preset, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax)
{
    const CameraPreset& p = CameraPresets::Get(preset);
    return { CameraPresets::WorldPoint(p.eye, boundsMin, boundsMax), CameraPresets::WorldPoint(p.target, boundsMin, boundsMax) };
}

CameraPose CameraPath::Evaluate(const CameraPathSettings& settings, uint32_t startPreset, uint64_t frame, const Math::Vec3& boundsMin,
    const Math::Vec3& boundsMax)
{
    const uint64_t period = std::max<uint64_t>(settings.periodFrames, 1);
    frame = std::min(frame + settings.frameOffset, settings.holdFrame);
    switch (settings.mode)
    {
    case CameraPathMode::Orbit:
    {
        CameraPose pose = PresetPose(startPreset, boundsMin, boundsMax);
        // 각도는 double로 계산한다 (프레임 번호가 커져도 같은 프레임 위치가 같은 값).
        const double angle = kTwoPi * static_cast<double>(frame % period) / static_cast<double>(period);
        const float radius = settings.orbitRadius;
        pose.eye.x += radius * (static_cast<float>(std::cos(angle)) - 1.0f);
        pose.eye.z += radius * static_cast<float>(std::sin(angle));
        return pose;
    }
    case CameraPathMode::Presets:
    {
        const uint32_t count = CameraPresets::Count();
        const uint64_t segment = frame / period;
        const uint32_t from = static_cast<uint32_t>((startPreset + segment) % count);
        const uint32_t to = (from + 1) % count;
        const float t = static_cast<float>(frame % period) / static_cast<float>(period);
        const float s = t * t * (3.0f - 2.0f * t);
        const CameraPreset& a = CameraPresets::Get(from);
        const CameraPreset& b = CameraPresets::Get(to);
        return { CameraPresets::WorldPoint(Lerp(a.eye, b.eye, s), boundsMin, boundsMax),
            CameraPresets::WorldPoint(Lerp(a.target, b.target, s), boundsMin, boundsMax) };
    }
    case CameraPathMode::None:
    default:
        return PresetPose(startPreset, boundsMin, boundsMax);
    }
}
