#pragma once

#include "Math/Vector.h"

#include <cstdint>
#include <string_view>

// 프레임 번호로 정하는 카메라 경로 (M5-4, --camera-path). 벽시계를 쓰지 않으므로 렌더 스레드 켬/끔, 다시 실행, fif가 달라도
// 같은 프레임 번호는 같은 시점이다. 모션 벡터·TAA 확인(결정 0039, 0040)과 0013의 fif 1/2/3 p95 측정(M5-5)이 쓴다.
//
// - Orbit: --camera 시점의 눈이 수평 원(반지름 --camera-path-radius, 한 바퀴 --camera-path-frames)을 돈다. 바라보는 점은 그대로다.
//   프레임 0은 시점 그대로다 (원은 시점의 눈을 지난다). 반지름 0.5 m, 240프레임이면 프레임마다 약 1.3 cm (Sponza 시점 0에서 화면
//   이동 1~3 px).
// - Presets: 시점 --camera, +1, +2, +3, 다시 --camera로 돈다. 구간마다 --camera-path-frames 프레임, 눈과 바라보는 점을 씬 AABB
//   비율 좌표에서 smoothstep으로 잇는다. 구간 경계 프레임은 시점 그대로다. 장면이 크게 바뀌어 프레임 시간이 흔들린다 (0013 측정용).
enum class CameraPathMode : uint8_t
{
    None,
    Orbit,
    Presets,
};

struct CameraPathSettings
{
    CameraPathMode mode = CameraPathMode::None;
    uint32_t periodFrames = 240; // --camera-path-frames (Orbit 한 바퀴, Presets 구간 하나)
    float orbitRadius = 0.5f;    // --camera-path-radius (m)
    // --camera-path-hold F: 프레임 F에서 경로가 멈춘다 (그 뒤 프레임은 프레임 F 시점). 움직이다 멈춘 뒤 수렴한 화면을 같은 시점의
    // 기준으로 찍는다 (반사 디노이즈의 끌림 측정, M6-5). 기본은 멈추지 않는다.
    uint64_t holdFrame = UINT64_MAX;
    // --camera-path-offset K: 경로의 프레임 = 프레임 번호 + K (멈춤 전에 더한다). offset F + hold F면 처음부터 프레임 F 시점에
    // 서 있다 (같은 시점의 정지 기준을 첫 프레임부터 누적한다, M6-5).
    uint64_t frameOffset = 0;
};

struct CameraPose
{
    Math::Vec3 eye;
    Math::Vec3 target;
};

namespace CameraPath
{
    const char* ModeName(CameraPathMode mode);
    // 모르는 이름이면 false (out은 그대로).
    bool ParseMode(std::wstring_view name, CameraPathMode& out);

    // 고정 시점 하나의 눈과 바라보는 점 (월드).
    CameraPose PresetPose(uint32_t preset, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax);
    // 경로의 frame번째 시점 (월드). None이면 PresetPose(startPreset)이다. frame에 frameOffset을 더한 뒤 holdFrame에서 멈춘다.
    CameraPose Evaluate(const CameraPathSettings& settings, uint32_t startPreset, uint64_t frame, const Math::Vec3& boundsMin,
        const Math::Vec3& boundsMax);
}
