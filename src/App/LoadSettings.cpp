#include "App/LoadSettings.h"

LoadSettings LoadPresetSettings(LoadPreset preset)
{
    LoadSettings settings;
    switch (preset)
    {
    // CPU 4ms와 GPU 약 4.2ms(픽셀 셰이더 25000회, 1920x1080의 큐브 1개)를 조합한다.
    // CPU-bound는 GPU가 거의 없고, GPU-bound는 CPU 부하가 없으며, 균형은 둘 다 있다.
    case LoadPreset::CpuBound:
        settings.cpuLoadMs = 4.0f;
        break;
    case LoadPreset::Balanced:
        settings.cpuLoadMs = 4.0f;
        settings.pixelShaderIterations = 25000;
        break;
    case LoadPreset::GpuBound:
        settings.pixelShaderIterations = 25000;
        break;
    default:
        break;
    }
    return settings;
}

const char* LoadPresetName(LoadPreset preset)
{
    switch (preset)
    {
    case LoadPreset::CpuBound: return "cpu";
    case LoadPreset::Balanced: return "balanced";
    case LoadPreset::GpuBound: return "gpu";
    default: return "none";
    }
}

std::optional<LoadPreset> ParseLoadPreset(std::wstring_view name)
{
    if (name == L"none") return LoadPreset::None;
    if (name == L"cpu") return LoadPreset::CpuBound;
    if (name == L"balanced") return LoadPreset::Balanced;
    if (name == L"gpu") return LoadPreset::GpuBound;
    return std::nullopt;
}

std::optional<MeshDrawMode> ParseDrawMode(std::wstring_view name)
{
    if (name == L"instanced") return MeshDrawMode::Instanced;
    if (name == L"per-object") return MeshDrawMode::DrawPerObject;
    return std::nullopt;
}

const char* DrawModeName(MeshDrawMode mode)
{
    return mode == MeshDrawMode::Instanced ? "instanced" : "per-object";
}
