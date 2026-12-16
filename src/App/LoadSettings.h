#pragma once

#include "Renderer/SceneView.h"

#include <cstdint>
#include <optional>
#include <string_view>

// 부하 조절 설정. 실행 인자와 통계 패널이 바꾸고, 메인 루프가 프레임마다 적용한다.
// M1-6의 fif 비교(CPU-bound, 균형, GPU-bound)를 위한 장치다. 근거: docs/decisions/0012-load-control.md
struct LoadSettings
{
    // CPU 부하: 입력 샘플링 뒤, 씬 갱신과 제출 앞에서 CPU가 바쁘게 도는 시간 (ms).
    // 게임 로직처럼 입력을 받은 뒤 제출 전에 하는 일이라 입력→화면 지연에 들어간다.
    float cpuLoadMs = 0.0f;
    // 큐브 수. 정점 처리와 업로드 링 사용량(오브젝트당 80B), DrawPerObject면 draw 수와 CPU 기록 시간이 늘어난다.
    uint32_t objects = 1;
    MeshDrawMode drawMode = MeshDrawMode::Instanced;
    // GPU 부하: 메시 패스 픽셀 셰이더의 픽셀당 반복 횟수.
    uint32_t pixelShaderIterations = 0;

    bool operator==(const LoadSettings&) const = default;
};

// M1-6이 쓸 세 구간. 값은 release 1920x1080 vsync 끔에서 찾았다 (결정 0012).
enum class LoadPreset : uint32_t
{
    None,
    CpuBound,
    Balanced,
    GpuBound,
    Count,
};

LoadSettings LoadPresetSettings(LoadPreset preset);
const char* LoadPresetName(LoadPreset preset);
std::optional<LoadPreset> ParseLoadPreset(std::wstring_view name);
std::optional<MeshDrawMode> ParseDrawMode(std::wstring_view name);
const char* DrawModeName(MeshDrawMode mode);
