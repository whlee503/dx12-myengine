#include "Game/GameOptions.h"

#include "Core/Log.h"
#include "Core/Text.h"
#include "Game/Level.h"

#include <Windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string_view>

namespace
{
    uint32_t ToUint(const wchar_t* text)
    {
        return static_cast<uint32_t>(std::wcstoul(text, nullptr, 10));
    }

    // RT 인자 (M9-5). 이름·값은 myengine(MainOptions.cpp)과 같다. 처리했으면 true, ok는 값이 맞았나.
    bool ParseRayTracingArgument(std::wstring_view arg, bool hasValue, LPWSTR* argv, int& i, RenderFeatures& features, bool& ok)
    {
        if (!hasValue)
        {
            return false;
        }
        if (arg == L"--shadow-method") ok = ParseShadowMethod(argv[++i], features.shadows.method);
        else if (arg == L"--reflections") ok = ParseReflectionMethod(argv[++i], features.reflections.method);
        else if (arg == L"--rt-reflection-sampling") ok = ParseRtReflectionSampling(argv[++i], features.reflections.sampling);
        else if (arg == L"--rt-reflection-override") ok = ParseRtReflectionOverride(argv[++i], features.reflections.materialOverride);
        else if (arg == L"--rt-reflection-override-roughness") features.reflections.overrideRoughness = static_cast<float>(std::wcstod(argv[++i], nullptr));
        else if (arg == L"--rt-reflection-override-metallic") features.reflections.overrideMetallic = static_cast<float>(std::wcstod(argv[++i], nullptr));
        else if (arg == L"--rt-tlas-update") ok = RayTracing::ParseTlasUpdateMode(argv[++i], features.rayTracing.update);
        else if (arg == L"--rt-tlas-rebuild-interval") features.rayTracing.rebuildInterval = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        else return false;
        return true;
    }

    template <class Enum, size_t N>
    bool ParseChoice(std::wstring_view value, const std::pair<const wchar_t*, Enum> (&choices)[N], Enum& out)
    {
        for (const auto& [name, choice] : choices)
        {
            if (value == name)
            {
                out = choice;
                return true;
            }
        }
        return false;
    }
}

Game::GameOptions Game::ParseGameCommandLine()
{
    GameOptions options;
    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    if (argv == nullptr)
    {
        return options;
    }
    static constexpr std::pair<const wchar_t*, TimeStepMode> kTimeStep[] = { { L"fixed", TimeStepMode::Fixed }, { L"variable", TimeStepMode::Variable } };
    static constexpr std::pair<const wchar_t*, RenderBlend> kBlend[] = {
        { L"interpolate", RenderBlend::Interpolate }, { L"extrapolate", RenderBlend::Extrapolate }, { L"current", RenderBlend::Current } };
    static constexpr std::pair<const wchar_t*, MouseSplit> kSplit[] = { { L"even", MouseSplit::Even }, { L"first-step", MouseSplit::FirstStep } };
    static constexpr std::pair<const wchar_t*, ButtonSampling> kSampling[] = {
        { L"latched", ButtonSampling::Latched }, { L"held", ButtonSampling::Held } };
    static constexpr std::pair<const wchar_t*, AutoInputMode> kAuto[] = {
        { L"off", AutoInputMode::Off }, { L"demo", AutoInputMode::Demo }, { L"probe", AutoInputMode::Probe } };

    for (int i = 1; i < argc; ++i)
    {
        const std::wstring_view arg = argv[i];
        const bool hasValue = i + 1 < argc;
        bool rtOk = true;
        if (ParseRayTracingArgument(arg, hasValue, argv, i, options.features, rtOk))
        {
            if (!rtOk)
            {
                Log::Warning("Invalid value for {}: {}", Text::ToUtf8(arg), Text::ToUtf8(argv[i]));
            }
            continue;
        }
        bool ok = true;
        if (arg == L"--scene" && hasValue) options.scenePath = argv[++i];
        else if (arg == L"--no-scene") options.scenePath.clear();
        else if (arg == L"--debug-layer") options.debugLayer = true;
        else if (arg == L"--no-debug-layer") options.debugLayer = false;
        else if (arg == L"--gpu-validation") options.gpuValidation = true;
        else if (arg == L"--no-gpu-validation") options.gpuValidation = false;
        else if (arg == L"--vsync") options.vsync = true;
        else if (arg == L"--no-vsync") options.vsync = false;
        else if (arg == L"--width" && hasValue) options.width = ToUint(argv[++i]);
        else if (arg == L"--height" && hasValue) options.height = ToUint(argv[++i]);
        else if (arg == L"--frames-in-flight" && hasValue) options.framesInFlight = std::clamp(ToUint(argv[++i]), 1u, 3u);
        else if (arg == L"--render-thread") options.renderThread = true;
        else if (arg == L"--no-render-thread") options.renderThread = false;
        else if (arg == L"--frames" && hasValue) options.frameLimit = std::wcstoull(argv[++i], nullptr, 10);
        else if (arg == L"--steps" && hasValue) options.stepLimit = std::wcstoull(argv[++i], nullptr, 10);
        else if (arg == L"--time-step" && hasValue) ok = ParseChoice(argv[++i], kTimeStep, options.loop.mode);
        else if (arg == L"--tick-rate" && hasValue) options.loop.stepsPerSecond = std::clamp(ToUint(argv[++i]), 1u, 1000u);
        else if (arg == L"--max-steps" && hasValue) options.loop.maxSteps = ToUint(argv[++i]);
        else if (arg == L"--render-blend" && hasValue) ok = ParseChoice(argv[++i], kBlend, options.loop.blend);
        else if (arg == L"--mouse-split" && hasValue) ok = ParseChoice(argv[++i], kSplit, options.loop.mouseSplit);
        else if (arg == L"--button-sampling" && hasValue) ok = ParseChoice(argv[++i], kSampling, options.loop.buttonSampling);
        else if (arg == L"--record" && hasValue) options.recordPath = argv[++i];
        else if (arg == L"--replay" && hasValue) options.replayPath = argv[++i];
        else if (arg == L"--auto-input" && hasValue) ok = ParseChoice(argv[++i], kAuto, options.autoInput);
        else if (arg == L"--auto-input-seed" && hasValue) options.autoInputSeed = ToUint(argv[++i]);
        else if (arg == L"--probe-taps" && hasValue) options.probeTaps = ToUint(argv[++i]);
        else if (arg == L"--latency-csv" && hasValue) options.latencyCsv = argv[++i];
        else if (arg == L"--measure" && hasValue) options.measurePath = argv[++i];
        else if (arg == L"--capture" && hasValue) options.capturePath = argv[++i];
        else if (arg == L"--capture-frame" && hasValue) options.captureFrame = std::wcstoull(argv[++i], nullptr, 10);
        else if (arg == L"--loop-bench" && hasValue) options.loopBenchDir = argv[++i];
        else if (arg == L"--anim-bench" && hasValue) options.animBenchDir = argv[++i];
        else if (arg == L"--time-limit" && hasValue) options.loop.timeLimitSeconds = std::wcstof(argv[++i], nullptr);
        else if (arg == L"--skip-title") options.loop.startPhase = GamePhase::Playing;
        else if (arg == L"--level" && hasValue) ok = ParseLevel(argv[++i], options.loop.level);
        else if (arg == L"--show-collision") options.showCollision = true;
        else if (arg == L"--hide-character") options.hideCharacter = true;
        else if (arg == L"--step-per-frame") options.stepPerFrame = true;
        else if (arg == L"--item-motion" && hasValue)
        {
            const std::wstring value = argv[++i];
            ok = value == L"on" || value == L"off";
            options.itemMotion = value != L"off";
        }
        else if (arg == L"--ambient" && hasValue)
        {
            Math::Vec3 color;
            ok = swscanf_s(argv[++i], L"%f,%f,%f", &color.x, &color.y, &color.z) == 3 && color.x >= 0.0f && color.y >= 0.0f && color.z >= 0.0f;
            if (ok)
            {
                options.lighting.ambientColor = color;
            }
        }
        else if (arg == L"--light-direction" && hasValue)
        {
            Math::Vec3 direction;
            ok = swscanf_s(argv[++i], L"%f,%f,%f", &direction.x, &direction.y, &direction.z) == 3 && Math::LengthSquared(direction) > 0.0f;
            if (ok)
            {
                options.lighting.lightDirection = direction;
            }
        }
        else if (arg == L"--camera-arm" && hasValue) options.cameraArm = std::clamp(std::wcstof(argv[++i], nullptr), 0.5f, 8.0f);
        else if (arg == L"--no-hud") options.hud = false;
        else if (arg == L"--anim-debug") options.animDebug = true;
        else if (arg == L"--character" && hasValue)
        {
            const std::wstring value = argv[++i];
            ok = value == L"mannequin" || value == L"box";
            options.skinnedCharacter = value != L"box";
        }
        else if (arg == L"--spring-arm" && hasValue)
        {
            const std::wstring value = argv[++i];
            ok = value == L"on" || value == L"off";
            options.springArm = value == L"on";
        }
        else if (arg == L"--camera" && hasValue)
        {
            const std::wstring value = argv[++i];
            ok = value == L"orbit" || value == L"overview";
            options.overviewCamera = value == L"overview";
        }
        else Log::Warning("Unknown or incomplete argument: {}", Text::ToUtf8(arg));
        if (!ok)
        {
            Log::Warning("Invalid value for {}: {}", Text::ToUtf8(arg), Text::ToUtf8(argv[i]));
        }
    }
    ::LocalFree(argv);
    // RT 섀도우·반사는 TLAS를 켜고(정규화, 결정 0045, 0046), TLAS는 씬 BLAS가 있어야 한다 (myengine의 --rt-blas 자동 켬과 같다).
    NormalizeRenderFeatures(options.features);
    options.sceneBlas = options.features.rayTracing.tlas;
    if (!options.recordPath.empty() && !options.replayPath.empty())
    {
        Log::Warning("--record and --replay together: recording is ignored");
        options.recordPath.clear();
    }
    if (options.loop.mode == TimeStepMode::Variable && (!options.recordPath.empty() || !options.replayPath.empty()))
    {
        Log::Warning("--record and --replay need --time-step fixed: ignored");
        options.recordPath.clear();
        options.replayPath.clear();
    }
    return options;
}

void Game::LogGameOptions(const GameOptions& options)
{
    const GameLoopSettings& loop = options.loop;
    Log::Info("Game loop: time step {}, {} steps/s, max {} steps per frame, render blend {}, mouse split {}, button sampling {}",
        TimeStepModeName(loop.mode), loop.stepsPerSecond, loop.maxSteps, RenderBlendName(loop.blend), MouseSplitName(loop.mouseSplit),
        ButtonSamplingName(loop.buttonSampling));
    Log::Info("Game frame: {}x{}, vsync {}, frames in flight {}, render thread {}, scene {}, spring arm {}, camera {} (arm {:.2f} m)",
        options.width, options.height, options.vsync ? "on" : "off", options.framesInFlight, options.renderThread ? "on" : "off",
        options.scenePath.empty() ? std::string("none") : options.scenePath.string(), options.springArm ? "on" : "off", options.overviewCamera ? "overview" : "orbit",
        options.cameraArm);
    Log::Info("Game character: {}, AABB {:.2f} x {:.2f} x {:.2f} m, anim debug panel {}", options.skinnedCharacter ? "mannequin" : "box",
        2.0f * CharacterConstants::kHalfExtents.x, 2.0f * CharacterConstants::kHalfExtents.y, 2.0f * CharacterConstants::kHalfExtents.z,
        options.animDebug ? "on" : "off");
    const LevelData& level = GetLevel(loop.level);
    const float timeLimit = loop.timeLimitSeconds > 0.0f ? loop.timeLimitSeconds : level.timeLimitSeconds;
    Log::Info("Game rules: start {}, items {}, time limit {:.1f} s ({} steps), HUD {}", GamePhaseName(loop.startPhase), level.items.size(),
        timeLimit, static_cast<uint32_t>(std::lround(timeLimit * static_cast<float>(loop.stepsPerSecond))), options.hud ? "on" : "off");
    Log::Info("Game look: item motion {} (spin {:.1f} s, hover {:.2f} +- {:.2f} m, bob {:.1f} s), ambient ({:.3f}, {:.3f}, {:.3f}), "
        "light direction ({:.2f}, {:.2f}, {:.2f})", options.itemMotion ? "on" : "off", options.itemVisual.spinPeriodSeconds,
        options.itemVisual.hoverBase, options.itemVisual.bobAmplitude, options.itemVisual.bobPeriodSeconds, options.lighting.ambientColor.x,
        options.lighting.ambientColor.y, options.lighting.ambientColor.z, options.lighting.lightDirection.x, options.lighting.lightDirection.y,
        options.lighting.lightDirection.z);
    const RenderFeatures& f = options.features;
    Log::Info("Game ray tracing: shadows {}, reflections {} (sampling {}, override {} roughness {:.2f} metallic {:.2f}), TLAS {} (update {}, rebuild interval {}), scene BLAS {}",
        f.shadows.method == ShadowMethod::RayTraced ? "rt" : "csm", f.reflections.method == ReflectionMethod::RayTraced ? "rt" : "off",
        RtReflectionSamplingName(f.reflections.sampling), RtReflectionOverrideName(f.reflections.materialOverride),
        f.reflections.overrideRoughness, f.reflections.overrideMetallic,
        f.rayTracing.tlas ? "on" : "off", RayTracing::TlasUpdateModeName(f.rayTracing.update), f.rayTracing.rebuildInterval,
        options.sceneBlas ? "on" : "off");
}
