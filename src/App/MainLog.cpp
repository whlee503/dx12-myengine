// 실행 로그 헬퍼: 빌드 설정, GPU 메모리 옵션, bindless 옵션, 부하 설정, 카메라, 프로세스 메모리 로그 (결정 0048).
// 로그 형식은 도구와 문서가 파싱하므로 바꾸지 않는다.

#include "App/MainInternal.h"

#include "App/CameraPresets.h"
#include "Core/Log.h"

#include <Windows.h>
#include <psapi.h>

#include <format>
#include <string>

namespace
{
#if defined(MYENGINE_PIX)
    constexpr bool kPixMarkers = true;
#else
    constexpr bool kPixMarkers = false;
#endif

#if defined(MYENGINE_TRACY)
    constexpr bool kTracy = true;
#else
    constexpr bool kTracy = false;
#endif
}

namespace MainInternal
{
    // 측정값이 어느 빌드에서 나왔는지 로그만 보고 알 수 있게 한다.
    // 2026-11-11에 Debug로 configure된 build/release를 Release로 알고 잰 일이 있었다 (결정 0003).
    void LogBuildConfiguration(const Options& options)
    {
        Log::Info("Build: {} | MSVC {}.{}.{} | PIX markers {} | Tracy {} | debug layer {} | GPU-based validation {}",
            MYENGINE_BUILD_CONFIG,
            _MSC_VER / 100, _MSC_VER % 100, _MSC_FULL_VER % 100000,
            kPixMarkers ? "on" : "off",
            kTracy ? "on" : "off",
            options.debugLayer ? "on" : "off",
            options.gpuValidation ? "on" : "off");
    }

    void LogMemoryOptions(const Options& options)
    {
        Log::Info("GPU memory: allocation mode {}, deferred release test {}", RHI::AllocationModeName(options.allocationMode),
            options.releaseTestInterval == 0 ? std::string("off")
                : std::format("every {} frames{}", options.releaseTestInterval, options.releaseTestUnsafe ? " (unsafe)" : ""));
    }

    void LogBindlessOptions(const Options& options)
    {
        Log::Info("Bindless: heap capacity {}, ImGui SRVs in {}", options.bindlessCapacity,
            options.imguiSharedHeap ? "the bindless heap" : "a dedicated heap");
    }

    void LogLoadSettings(const LoadSettings& load, const char* reason)
    {
        Log::Info("Load ({}): cpu load {:.2f} ms, objects {}, draw mode {}, ps iterations {}", reason,
            load.cpuLoadMs, load.objects, DrawModeName(load.drawMode), load.pixelShaderIterations);
    }

    void LogCamera(const LoadedScene& scene, uint32_t index)
    {
        const CameraPreset& preset = CameraPresets::Get(index);
        const Math::Vec3 eye = CameraPresets::WorldPoint(preset.eye, scene.boundsMin, scene.boundsMax);
        const Math::Vec3 target = CameraPresets::WorldPoint(preset.target, scene.boundsMin, scene.boundsMax);
        Log::Info("Camera {} \"{}\": eye ({:.2f}, {:.2f}, {:.2f}) target ({:.2f}, {:.2f}, {:.2f})", index, preset.name,
            eye.x, eye.y, eye.z, target.x, target.y, target.z);
    }

    // Tracy는 viewer가 붙기 전까지 이벤트를 메모리에 쌓는다. 그 크기를 확인하려고 남긴다 (결정 0006).
    void LogProcessMemory()
    {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
        {
            Log::Info("Process memory: private {:.1f} MB, peak working set {:.1f} MB",
                static_cast<double>(counters.PrivateUsage) / (1024.0 * 1024.0),
                static_cast<double>(counters.PeakWorkingSetSize) / (1024.0 * 1024.0));
        }
    }
}
