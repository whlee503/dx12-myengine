// myengine_game의 wWinMain (M9-2, 결정 0052, 0053, 0054): 창, 렌더러, 렌더 스레드, 배경 씬, 게임 루프, 종료.
// 시간 처리는 GameLoop, 입력을 스텝으로 나누는 규칙은 TickInput, 렌더 연결은 GameScene, 지연 측정은 LatencyProbe에 있다.
// 측정·벤치 코드(App/)는 쓰지 않는다. 오프라인 시간 처리 비교만 --loop-bench(GameLoopBench.cpp)로 둔다.

#include "App/FrameMeasurement.h"
#include "Game/AnimBench.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Game/AutoInput.h"
#include "Game/CharacterAnimator.h"
#include "Game/GameLoop.h"
#include "Game/GameHud.h"
#include "Game/GameLoopBench.h"
#include "Game/GameOptions.h"
#include "Game/GameScene.h"
#include "Game/InputRecord.h"
#include "Game/LatencyProbe.h"
#include "Game/Level.h"
#include "Platform/Window.h"
#include "Renderer/RenderThread.h"
#include "Renderer/Renderer.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <vector>

using namespace Game;

namespace
{
    // 게임 쪽 프레임 일의 분포 (입력 샘플링 → 넘기기 직전). 스텝이 하나인 프레임의 스텝 시간을 틱당 비용으로 본다.
    struct WorkStats
    {
        std::vector<double> oneStepTickUs;   // 스텝 하나 프레임의 GameLoop::Advance (스텝 + 보간)
        std::vector<double> frameWorkUs;     // 입력 샘플링 → SubmitFrame 직전
        std::vector<double> animUs;          // 캐릭터 포즈 샘플링·블렌딩·팔레트 (CharacterAnimator::Evaluate, 결정 0078)
        uint64_t animStateFrames[6] = {};    // 표시 상태별 프레임 수 (AnimStateKind 순서)
        int64_t simulateTicks = 0;
    };

    double Percentile(std::vector<double> values, double p)
    {
        if (values.empty())
        {
            return 0.0;
        }
        std::sort(values.begin(), values.end());
        const size_t rank = static_cast<size_t>(std::ceil(p * static_cast<double>(values.size())));
        return values[std::clamp<size_t>(rank, 1, values.size()) - 1];
    }

    void LogGameSummary(const GameLoop& loop, const WorkStats& work, const GameProxies& proxies, const OrbitCamera& camera)
    {
        if (!work.animUs.empty())
        {
            const uint64_t* s = work.animStateFrames;
            Log::Info("Character anim: evaluate median {:.2f} us p95 {:.2f} us ({} frames); frames idle {} walk {} sprint {} takeoff {} air {} land {}",
                Percentile(work.animUs, 0.5), Percentile(work.animUs, 0.95), work.animUs.size(), s[0], s[1], s[2], s[3], s[4], s[5]);
        }
        const auto& h = loop.StepHistogram();
        Log::Info("Game loop summary: {} frames, {} steps, dropped {}; steps per frame 0:{} 1:{} 2:{} 3:{} 4:{} 5:{} 6:{} 7+:{}; proxy updates {} "
            "(cut {}), camera cuts {}",
            loop.Frames(), loop.Steps(), loop.DroppedSteps(), h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7], proxies.Updates(), proxies.Cuts(),
            camera.Cuts());
        Log::Info("Game work: one-step frame Advance median {:.3f} us p95 {:.3f} us ({} frames); game frame work median {:.3f} us p95 {:.3f} us; "
            "simulate total {:.3f} ms",
            Percentile(work.oneStepTickUs, 0.5), Percentile(work.oneStepTickUs, 0.95), work.oneStepTickUs.size(),
            Percentile(work.frameWorkUs, 0.5), Percentile(work.frameWorkUs, 0.95),
            Clock::ToMilliseconds(work.simulateTicks));
        const WorldState& state = loop.Current();
        const RuleStats& rules = loop.Rules();
        // 앞부분("Game rules: phase")은 M9-4 형식 그대로다: tools/game-determinism.ps1이 이 줄을 찾는다. 레벨은 끝에 붙인다.
        Log::Info("Game rules: phase {} ({}), items {}/{}, time left {} steps, starts {}, cleared {}, failed (fell) {}, failed (time up) {}, "
            "restarts {}, level {}", GamePhaseName(state.phase), FailReasonName(state.failReason), CollectedCount(state),
            ItemCount(state), state.timeLeftSteps, rules.starts, rules.cleared, rules.fell, rules.timeUp, rules.restarts, LevelName(state.level));
        Log::Info("Game collision boxes: shown {} times", proxies.LevelBoxShows());
        Log::Info("Game state: step {} hash {:016x} player ({:.4f}, {:.4f}, {:.4f}) yaw {:.4f} grounded {} teleports {}, camera yaw {:.4f} pitch {:.4f}",
            state.tick, HashWorld(state), state.player.position.x, state.player.position.y, state.player.position.z, state.player.yaw,
            state.player.grounded, state.player.teleports, state.view.yaw, state.view.pitch);
    }
}

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int)
{
    Log::Info("dx12-myengine game starting");
    GameOptions options = ParseGameCommandLine();
    // 제한 시간은 밀리초 단위로 기록 머리에 남는다. 기록한 실행도 같은 값으로 돌도록 먼저 맞춘다 (결정 0063).
    if (options.loop.timeLimitSeconds > 0.0f)
    {
        options.loop.timeLimitSeconds = static_cast<float>(std::lround(options.loop.timeLimitSeconds * 1000.0f)) / 1000.0f;
    }
    Log::Info("Build: {} | Tracy {} | debug layer {}", MYENGINE_BUILD_CONFIG,
#if defined(MYENGINE_TRACY)
        "on",
#else
        "off",
#endif
        options.debugLayer ? "on" : "off");
    if (!options.loopBenchDir.empty())
    {
        return RunGameLoopBench(options.loopBenchDir) ? 0 : 1;
    }
    if (!options.animBenchDir.empty())
    {
        return RunAnimBench(options.animBenchDir) ? 0 : 1;
    }
    LogGameOptions(options);

    InputRecording replay;
    if (!options.replayPath.empty())
    {
        std::string error;
        if (!LoadInputRecording(options.replayPath, replay, error))
        {
            Log::Error("Replay load failed ({}): {}", options.replayPath.string(), error);
            return 1;
        }
        if (replay.stepsPerSecond != options.loop.stepsPerSecond)
        {
            Log::Error("Replay was recorded at {} steps/s but the game runs at {}", replay.stepsPerSecond, options.loop.stepsPerSecond);
            return 1;
        }
        if (!IsKnownLevel(replay.meta.level))
        {
            Log::Error("Replay was recorded on an unknown level {}", replay.meta.level);
            return 1;
        }
        // 재생은 기록한 실행의 처음 상태(레벨, 시작 상태, 제한 시간)에서 시작한다. 인자로 따로 맞출 필요가 없다 (결정 0063, 0081).
        options.loop.level = static_cast<LevelId>(replay.meta.level);
        options.loop.startPhase = static_cast<GamePhase>(replay.meta.startPhase);
        options.loop.timeLimitSeconds = static_cast<float>(replay.meta.timeLimitMs) / 1000.0f;
        Log::Info("Replay: {} steps from {} (level {}, start {}, time limit {})", replay.entries.size(), options.replayPath.string(),
            LevelName(options.loop.level), GamePhaseName(options.loop.startPhase),
            replay.meta.timeLimitMs != 0 ? std::format("{} ms", replay.meta.timeLimitMs) : std::string("level default"));
    }

    Platform::Window window;
    if (!window.Create(L"dx12-myengine game", options.width, options.height))
    {
        return 1;
    }
    window.EnableRawMouse();

    // ImGui 컨텍스트는 Renderer(DX12 백엔드)보다 먼저 만들고 나중에 부순다. 선언 순서가 그것을 보장한다 (결정 0062).
    GameHud hud;
    const bool hudOn = options.hud && hud.Initialize(window);
    Renderer renderer;
    RendererDesc desc;
    desc.hwnd = window.NativeHandle();
    desc.width = window.ClientSize().width;
    desc.height = window.ClientSize().height;
    desc.enableDebugLayer = options.debugLayer;
    desc.enableGpuBasedValidation = options.gpuValidation;
    desc.vsync = options.vsync;
    desc.framesInFlight = options.framesInFlight;
    desc.enableUi = hudOn;
    desc.features = options.features;
    if (!renderer.Initialize(desc))
    {
        Log::Error("Renderer initialization failed");
        return 1;
    }

    // 게임/렌더 스레드 경계는 myengine과 같다 (결정 0021, 0023, 0024). 앞섬 1, 대기는 렌더 스레드의 다음 BeginFrame까지.
    RenderThread renderThread(renderer);
    renderThread.Start({ options.renderThread, 1, GameLeadWait::Begun });
    RenderCommands& commands = renderThread.Commands();

    BackgroundScene background;
    if (!options.scenePath.empty())
    {
        LoadBackgroundScene(renderThread, ResolveScenePath(options.scenePath), background, options.sceneBlas);
    }
    // 캐릭터 (M10-4, 결정 0077): 스킨드 프록시는 배경 씬이 있는 디퍼드 경로에서만 그려진다 (결정 0072). 아니면 M9의 상자.
    CharacterAnimator animator;
    if (options.skinnedCharacter)
    {
        if (background.active && options.features.renderPath == RenderPath::Deferred)
        {
            animator.Load(commands, [&] { renderThread.Flush(); });
        }
        else
        {
            Log::Info("Character: box (skinned proxies are drawn only on the deferred path with a background scene)");
        }
    }
    bool animDebug = options.animDebug;

    GameLoop loop(options.loop, Clock::Frequency());
    InputRecordWriter recorder;
    if (!options.recordPath.empty())
    {
        std::string error;
        const InputRecordMeta meta{ static_cast<uint32_t>(std::lround(options.loop.timeLimitSeconds * 1000.0f)),
            static_cast<uint64_t>(options.loop.startPhase), static_cast<uint32_t>(options.loop.level) };
        if (recorder.Open(options.recordPath, options.loop.stepsPerSecond, error, meta))
        {
            loop.SetRecorder(&recorder);
            Log::Info("Recording step input to {}", options.recordPath.string());
        }
        else
        {
            Log::Error("Cannot record to {}: {}", options.recordPath.string(), error);
        }
    }
    if (!replay.entries.empty())
    {
        loop.SetReplay(&replay);
    }

    AutoInput autoInput;
    autoInput.Start(window.NativeHandle(), options.autoInput, options.autoInputSeed, options.probeTaps, options.loop.level);
    LatencyProbe probe;
    uint32_t probeTapsSeen = 0;

    // 충돌 상자 표시 (결정 0082): 레벨 기본값(그레이박스 보임, Sponza 숨김) 또는 --show-collision, F2로 켜고 끈다.
    // 배경 씬이 없으면 Sponza 레벨은 아무것도 보이지 않으므로 상자를 보인다 (레벨은 바꾸지 않는다: 시뮬레이션이 달라진다).
    const LevelData& level = GetLevel(options.loop.level);
    bool showCollision = level.drawBoxes || options.showCollision || !background.active;
    // 재생 기록 머리의 레벨과 배경 씬 유무가 정해진 뒤에 찍는다.
    Log::Info("Game level: {}, {} solids, {} camera blockers, collision boxes {}", LevelName(level.id), level.solids.size(),
        level.cameraSolids.size() - level.solids.size(), showCollision ? "shown" : "hidden (F2)");
    GameProxies proxies;
    proxies.SetHideCharacter(options.hideCharacter);
    OrbitCamera camera;
    camera.SetOverview(options.overviewCamera);
    camera.SetDistance(options.cameraArm);
    WorkStats work;
    std::vector<FrameTiming> completedFrames;
    std::vector<DisplaySample> displaySamples;
    FrameMeasurement measurement;
    if (!options.measurePath.empty() && !measurement.Open(options.measurePath))
    {
        Log::Error("Cannot open measurement file {}", options.measurePath.string());
        return 1;
    }
    const bool stopWhenMeasured = measurement.IsOpen() && options.frameLimit == 0 && options.stepLimit == 0;
    if (measurement.IsOpen())
    {
        measurement.SetConditions(0, { LoadSettings{}, hudOn });
    }
    uint32_t gameFif = options.framesInFlight;
    uint64_t frameCount = 0;
    uint64_t titleFrames = 0;
    uint64_t focusLosses = 0;
    int64_t lastSampleQpc = 0;
    int64_t titleQpc = Clock::Now();
    const int64_t stepPerFrameTicks = (Clock::Frequency() + options.loop.stepsPerSecond - 1) / options.loop.stepsPerSecond;
    BodyPose lastPlayerPose = BlendBody(loop.Current().player, loop.Current().player, 0.0, 0.0f, RenderBlend::Current);

    while (true)
    {
        PROFILE_SCOPE("Game frame");
        // 결정 0004, 0024: 슬롯과 present 자리를 먼저 기다리고 그 뒤에 메시지(입력)를 처리한다.
        renderThread.BeginGameFrame();
        if (!window.PumpMessages())
        {
            break;
        }
        // 입력 샘플링 (결정 0010과 같은 자리). 이 시각이 게임 시간의 기준이기도 하다: 스텝은 샘플링 사이의 시간만큼 돈다.
        const int64_t sampleQpc = Clock::Now();
        const Platform::InputSnapshot input = window.SampleInput();
        if (window.IsMinimized())
        {
            // 최소화 동안은 시간을 쌓지 않는다 (돌아왔을 때 한꺼번에 따라잡지 않게). 입력은 넘겨 포커스 잃음을 게임 쪽도 본다.
            lastSampleQpc = 0;
            loop.AddInputSample(input);
            continue;
        }
        if (input.focusLost)
        {
            ++focusLosses;
            Log::Info("Input: focus lost before frame {}, held keys cleared", renderThread.NextFrameIndex());
        }
        uint32_t requestedFif = 0;
        for (const Platform::KeyPress& press : window.ConsumeKeyPresses())
        {
            if (press.key == VK_ESCAPE)
            {
                window.RequestClose();
            }
            else if (press.key == VK_F3)
            {
                animDebug = !animDebug;
            }
            else if (press.key == VK_F2)
            {
                showCollision = !showCollision;
            }
            else if (press.key >= '1' && press.key <= '0' + Renderer::kMaxFramesInFlight)
            {
                requestedFif = press.key - '0';
            }
        }
        if (requestedFif != 0 && requestedFif != gameFif)
        {
            commands.SetFramesInFlight(requestedFif);
            gameFif = requestedFif;
        }
        if (const auto size = window.ConsumeResize())
        {
            commands.Resize(size->width, size->height);
        }

        // probe: 이 샘플링에서 새 탭을 봤나 (자동 입력 스레드가 탭마다 번호를 올린다. 키 눌림이 샘플에 들어온 뒤에 센다).
        const uint32_t taps = autoInput.ProbeTaps();
        const bool tapSeen = options.autoInput == AutoInputMode::Probe && taps != probeTapsSeen && (input.WasPressed('D') || input.WasPressed('A'));
        if (tapSeen)
        {
            probeTapsSeen = taps;
        }
        probe.OnSample(tapSeen, autoInput.LastProbeQpc(), sampleQpc, renderThread.NextFrameIndex(), lastPlayerPose);

        // 고정 스텝 0~N회와 보간 (결정 0053). 입력은 스텝마다 나눈다 (결정 0054).
        loop.AddInputSample(input);
        // --step-per-frame (측정용, M11-3): 프레임마다 스텝 하나 분의 시간을 넣어 프레임 번호가 곧 스텝 번호가 되게 한다
        // (재생 + --capture-frame이 페이싱과 상관없이 같은 틱·같은 보간 비율의 화면이 된다). 올림이라 수만 프레임에 한 번 두 스텝이 돈다.
        const int64_t elapsed = options.stepPerFrame ? stepPerFrameTicks : lastSampleQpc != 0 ? sampleQpc - lastSampleQpc : 0;
        lastSampleQpc = sampleQpc;
        const int64_t simulateStart = Clock::Now();
        const FrameResult frame = loop.Advance(elapsed);
        const int64_t simulateEnd = Clock::Now();
        work.simulateTicks += simulateEnd - simulateStart;
        if (frame.steps == 1)
        {
            work.oneStepTickUs.push_back(Clock::ToMilliseconds(simulateEnd - simulateStart) * 1000.0);
        }
        lastPlayerPose = frame.player;
        probe.OnPose(frame.player, renderThread.NextFrameIndex(), sampleQpc);

        // 프록시 동기화: 보간된 자세를 보낸다 (결정 0051의 앞 world도 보간된 값이 된다).
        const WorldState& world = loop.Current();
        // 아이템의 시각은 렌더 쪽 보간 시뮬레이션 시각이다 (결정 0086): 같은 기록·같은 보간 비율이면 같은 화면.
        const double simSeconds = RenderSimSeconds(loop.Previous().tick, world.tick, frame.alpha, loop.StepSeconds());
        proxies.Sync(commands, level, showCollision, frame.player, frame.orbiter, world.collected, frame.anim, animator.Loaded() ? &animator : nullptr,
            simSeconds, options.itemMotion ? &options.itemVisual : nullptr);
        if (proxies.SkinnedCharacter())
        {
            work.animUs.push_back(animator.LastEvaluateUs());
            ++work.animStateFrames[static_cast<size_t>(frame.anim.kind)];
        }
        autoInput.PublishState(world.phase, world.player.position, world.view.yaw, world.player.grounded != 0);
        FrameDesc frameDesc;
        const Platform::WindowSize clientSize = window.ClientSize();
        const float aspect = clientSize.height > 0 ? static_cast<float>(clientSize.width) / static_cast<float>(clientSize.height) : 1.0f;
        camera.Fill(frameDesc.view, aspect, frame.player, frame.view, level.cameraSolids, options.springArm);
        frameDesc.view.lightDirection = options.lighting.lightDirection;
        frameDesc.view.ambientColor = options.lighting.ambientColor;
        frameDesc.view.drawScene = background.active;
        const UiDrawSnapshot* ui = nullptr;
        if (hudOn)
        {
            PROFILE_SCOPE("Build HUD");
            // 렌더 쪽이 그리는 동안 다음 NewFrame이 그리기 데이터를 바꾸므로 복사해 넘긴다 (결정 0023).
            AnimHudData animHud;
            if (animDebug)
            {
                const CharacterAnimator::Weights& weights = animator.LastWeights();
                animHud = { true, AnimStateName(frame.anim.kind), frame.anim.speed, proxies.SkinnedCharacter() ? weights.run : 0.0f,
                    proxies.SkinnedCharacter() ? weights.rate : 0.0f, frame.anim.phase, frame.anim.air, frame.anim.land, frame.anim.airSeconds,
                    frame.anim.landSeconds, proxies.SkinnedCharacter() ? animator.LastEvaluateUs() : 0.0 };
            }
            ui = renderThread.CaptureUi(hud.BuildFrame(MakeHudData(world, loop.StepSeconds()), animHud));
        }
        frameDesc.ui = ui;
        if (!options.capturePath.empty() && frameCount == options.captureFrame)
        {
            commands.RequestCapture(options.capturePath);
        }
        frameDesc.inputSampleQpc = sampleQpc;
        frameDesc.commandEnqueueTicks = Clock::Now() - simulateEnd;
        work.frameWorkUs.push_back(Clock::ToMilliseconds(Clock::Now() - sampleQpc) * 1000.0);
        renderThread.SubmitFrame(frameDesc);
        ++frameCount;
        ++titleFrames;

        renderThread.TakeCompletedFrames(completedFrames);
        probe.OnCompletedFrames(completedFrames);
        for (const FrameTiming& timing : completedFrames)
        {
            measurement.Add(timing);
        }
        renderThread.TakeDisplaySamples(displaySamples);
        probe.OnDisplaySamples(displaySamples);
        measurement.AddDisplaySamples(displaySamples);
        if (stopWhenMeasured && measurement.HasCompleteSection())
        {
            window.RequestClose();
        }

        const int64_t now = Clock::Now();
        if (Clock::ToMilliseconds(now - titleQpc) >= 500.0)
        {
            const double ms = Clock::ToMilliseconds(now - titleQpc) / static_cast<double>(titleFrames);
            window.SetTitle(std::format(L"dx12-myengine game | {:.2f} ms | {} steps/s {} | vsync {} | fif {} | render thread {} | step {}",
                ms, options.loop.stepsPerSecond, options.loop.mode == TimeStepMode::Fixed ? L"fixed" : L"variable",
                options.vsync ? L"on" : L"off", gameFif, options.renderThread ? L"on" : L"off", loop.Steps()));
            titleQpc = now;
            titleFrames = 0;
        }

        if ((options.frameLimit != 0 && frameCount >= options.frameLimit) || (options.stepLimit != 0 && loop.Steps() >= options.stepLimit)
            || loop.ReplayFinished() || (options.autoInput == AutoInputMode::Probe && autoInput.Finished()))
        {
            window.RequestClose();
        }
    }
    autoInput.Stop();

    LogGameSummary(loop, work, proxies, camera);
    if (focusLosses != 0)
    {
        Log::Info("Input: focus lost {} times", focusLosses);
    }
    bool replayFailed = false;
    if (loop.Replaying())
    {
        replayFailed = !loop.ReplayFinished() || loop.ReplayMismatches() != 0;
        Log::Info("Replay check: {} of {} steps replayed, {} hash mismatches{}, final hash {:016x} (recorded {:016x}): {}", loop.Steps(),
            replay.entries.size(), loop.ReplayMismatches(),
            loop.FirstMismatchStep() != 0 ? std::format(" (first at step {})", loop.FirstMismatchStep()) : std::string(),
            loop.Hash(), replay.entries.empty() ? 0 : replay.entries.back().stateHash, replayFailed ? "FAILED" : "match");
    }
    if (recorder.IsOpen())
    {
        const uint64_t recorded = recorder.Count();
        if (!recorder.Close())
        {
            Log::Error("Recording write failed ({})", options.recordPath.string());
        }
        Log::Info("Recorded {} steps to {}", recorded, options.recordPath.string());
    }

    proxies.Release(commands);
    animator.Release(commands);
    ReleaseBackgroundScene(commands, background);
    renderThread.Flush();
    const RendererShutdownResult shutdown = ShutdownRendering(renderThread);
    hud.Shutdown();
    renderThread.TakeCompletedFrames(completedFrames);
    probe.OnCompletedFrames(completedFrames);
    for (const FrameTiming& timing : completedFrames)
    {
        measurement.Add(timing);
    }
    renderThread.TakeDisplaySamples(displaySamples);
    probe.OnDisplaySamples(displaySamples);
    measurement.AddDisplaySamples(displaySamples);
    measurement.Finish();
    if (options.autoInput == AutoInputMode::Probe)
    {
        probe.Finish(options.latencyCsv);
    }
    return RenderingExitCode(shutdown, options.debugLayer, false, replayFailed);
}
