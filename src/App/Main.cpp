// wWinMain: 초기화, 벤치 모드와 씬 로드, 메인 루프, 종료 (결정 0048). 명령줄 해석과 인자 도움말은 MainOptions.cpp, 씬 로드와
// 재로드 검사는 MainScene.cpp·MainReloadCheck.cpp, 로그 헬퍼는 MainLog.cpp. 렌더 쪽 끝내기와 종료 코드는 myengine_game과 같이 쓰는
// ShutdownRendering·RenderingExitCode(Renderer/RenderThread.h, M9-2 결정 0052)다. 함수 하나라 본문을 고치지 않고는 더 못 나눈다.

#include "App/MainInternal.h"

#include "App/DebugUi.h"
#include "App/DemoScene.h"
#include "App/FrameMeasurement.h"
#include "App/StatsPanel.h"
#include "Core/Clock.h"
#include "Core/ThreadCheck.h"
#include "Platform/Window.h"

#include <Windows.h>

#include <chrono>
#include <format>
#include <optional>

using namespace MainInternal;

namespace
{
    // CPU 부하 (결정 0012). Sleep은 해상도가 거칠고 CPU가 일하는 것처럼 보이지도 않으므로 QPC로 바쁘게 돈다.
    void SpinCpu(float milliseconds)
    {
        if (milliseconds <= 0.0f)
        {
            return;
        }
        PROFILE_SCOPE("CPU load");
        const int64_t end = Clock::Now() + static_cast<int64_t>(static_cast<double>(milliseconds) * static_cast<double>(Clock::Frequency()) / 1000.0);
        while (Clock::Now() < end)
        {
            ::YieldProcessor();
        }
    }

    // 키 C 하나가 어느 프레임에 반영되고 그 프레임이 언제 GPU에서 끝났는지 로그로 남긴다 (결정 0010의 확인).
    struct InputCheck
    {
        uint64_t frameIndex = 0;
        int64_t keyQpc = 0;
        bool highlight = false;
    };
}

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int)
{
    // 메인 스레드가 게임 스레드다 (창, 메시지, 입력, 게임 갱신). 렌더 스레드는 "Render"다 (M3-2).
    // 메인 스레드에는 이름을 붙이지 않는다. Tracy는 프로파일러를 만든 스레드(메인)를 늘 "Main thread"로 보낸다
    // (TracyProfiler.cpp의 ServerQueryThreadString). 그래서 PROFILE_THREAD_NAME("Game")은 효과가 없었다 (M4-0).
    Log::Info("dx12-myengine starting");
    const Options options = ParseCommandLine();
    LogBuildConfiguration(options);
    LogMemoryOptions(options);
    LogBindlessOptions(options);

    // 명령 표현 방식 비교 (결정 0021). CPU만 쓰므로 창과 렌더러 없이 재고 끝낸다.
    if (options.runCommandBench)
    {
        return RunCommandBenchmark(options.commandBench) ? 0 : 1;
    }
    if (options.runHandoffBench)
    {
        return RunHandoffBenchmark(options.handoffBench) ? 0 : 1;
    }

    FrameMeasurement measurement;
    if (!options.measurePath.empty() && !measurement.Open(options.measurePath))
    {
        return 1;
    }
    // 측정만 하는 실행은 첫 구간의 표본을 다 모으면 끝낸다. --frames나 --fif-cycle을 주면 그쪽을 따른다.
    const bool stopWhenMeasured = measurement.IsOpen() && options.frameLimit == 0 && options.fifCycle == 0;

    Platform::Window window;
    if (!window.Create(L"dx12-myengine", options.width, options.height))
    {
        return 1;
    }

    // ImGui 컨텍스트는 Renderer(DX12 백엔드)보다 먼저 만들고 나중에 부순다. 선언 순서가 그것을 보장한다.
    DebugUi debugUi;
    if (!debugUi.Initialize(window, options.ui))
    {
        return 1;
    }

    // Renderer는 Window보다 먼저 정리된다. swapchain은 창이 살아 있는 동안 해제한다.
    Renderer renderer;
    RendererDesc desc;
    desc.hwnd = window.NativeHandle();
    desc.width = window.ClientSize().width;
    desc.height = window.ClientSize().height;
    desc.enableDebugLayer = options.debugLayer;
    desc.enableGpuBasedValidation = options.gpuValidation;
    desc.vsync = options.vsync;
    desc.framesInFlight = options.framesInFlight;
    desc.enableUi = true;
    desc.allocationMode = options.allocationMode;
    desc.releaseTestInterval = options.releaseTestInterval;
    desc.releaseTestUnsafe = options.releaseTestUnsafe;
    desc.bindlessHeapCapacity = options.bindlessCapacity;
    desc.imguiSharedHeap = options.imguiSharedHeap;
    desc.graphAliasing = options.graphAliasing;
    desc.graphSynthetic = options.graphSynthetic;
    desc.graphDotPath = options.graphDotPath;
    desc.features = options.features;
    desc.tlasTest = options.tlasTest;
    desc.skinning = options.skinning;
    desc.uploadRingBytes = options.uploadRingBytes;
    if (!renderer.Initialize(desc))
    {
        Log::Error("Renderer initialization failed");
        return 1;
    }

    // 할당 비용 측정만 하는 실행. 렌더링 루프를 돌지 않고 끝낸다 (Renderer의 device를 같이 쓴다).
    bool allocBenchFailed = false;
    if (options.runAllocBench)
    {
        allocBenchFailed = !RunAllocBenchmark(*renderer.Device(), options.allocBench);
        window.RequestClose();
    }
    if (options.runDescriptorBench)
    {
        allocBenchFailed = !RunDescriptorBenchmark(*renderer.Device(), options.descriptorBench) || allocBenchFailed;
        window.RequestClose();
    }
    const bool benchmarkOnly = options.runAllocBench || options.runDescriptorBench;

    // 렌더 커맨드 큐와 렌더 스레드 (M3-1, M3-2, 결정 0021, 0023). 이 뒤로 게임 쪽은 렌더러를 명령으로만 바꾸고, 렌더 쪽
    // 결과는 RenderThread의 우편함(완료 프레임, 표시 시각, 상태)과 결과를 쓰는 명령 + flush로만 받는다.
    // 렌더 스레드를 켜면 Start 뒤로 Renderer는 렌더 스레드가 소유한다. 끄면 같은 명령을 같은 자리에서 이 스레드가 실행한다.
    RenderThread renderThread(renderer);
    renderThread.Start({ options.renderThread, options.gameLead, options.leadWait });
    RenderCommands& commands = renderThread.Commands();
    // UE FlushRenderingCommands: 넣은 명령을 렌더 쪽이 다 실행할 때까지 기다린다. 씬 로드처럼 결과를 읽어야 하는 곳에서 부른다.
    const auto flushRenderingCommands = [&]
    {
        renderThread.Flush();
    };
    Log::Info("Render commands: proxy update {}{}", ProxyUpdateModeName(options.proxyUpdate),
        options.staticObjects ? ", static objects" : "");

    // glTF 씬 (M2-4). 못 읽으면 큐브.
    LoadedScene loadedScene;
    uint32_t cameraIndex = options.camera;
    // 앞 프레임의 카메라 (모션 벡터, M5-4 결정 0039). 프레임 데이터(SceneView::previousViewProjection)로 넘긴다.
    // 씬 로드, 시점 바꾸기, 창 비율 변경이면 이어지지 않는다 (SceneView::cameraCut, TAA history를 버린다).
    struct CameraHistory
    {
        bool valid = false;
        float aspect = 0.0f;
        Math::Mat4 viewProjection;
    } cameraHistory;
    if (options.cameraPath.mode != CameraPathMode::None)
    {
        Log::Info("Camera path: {} from camera {}, {} frames per {}, radius {:.2f} m", CameraPath::ModeName(options.cameraPath.mode),
            options.camera, options.cameraPath.periodFrames, options.cameraPath.mode == CameraPathMode::Orbit ? "turn" : "segment",
            options.cameraPath.orbitRadius);
    }
    // --scene-reload-source memory면 처음 읽은 CPU 씬을 들고 있다가 재로드에 쓴다 (결정 0020).
    std::shared_ptr<const Asset::Scene> cpuScene;
    uint32_t loadCycle = 0;
    const auto loadScene = [&]
    {
        loadedScene = LoadScene(commands, flushRenderingCommands, options, loadedScene, cpuScene, options.sceneReloadFromMemory, loadCycle++);
        cameraHistory.valid = false;
        if (loadedScene.active)
        {
            LogCamera(loadedScene, cameraIndex);
        }
    };
    // GPU가 아직 그 씬을 그리는 프레임이 있어도 된다. 리소스와 인덱스는 지연 삭제 큐가 GPU 완료 뒤에 놓는다.
    // 명령은 다음 프레임의 큐 비우기에서(그 프레임을 그리기 전에) 실행된다.
    const auto unloadScene = [&]
    {
        ReleaseLoadedScene(commands, loadedScene);
        Log::Info("Scene unloaded (frame {})", renderThread.NextFrameIndex());
    };
    SceneReloadState reload;
    bool reloadLeak = false;
    if (!benchmarkOnly && !options.scenePath.empty())
    {
        if (options.sceneReloads != 0)
        {
            Log::Info("Scene reload: {} reloads, {} frames per phase, {}, CPU scene from {}", options.sceneReloads, options.sceneReloadInterval,
                options.sceneReloadImmediate
                    ? (options.sceneUpload.flushPreviousScene ? "replace (wait for the GPU, destroy, then load)" : "replace (load while the old scene is alive)")
                    : "draw the cube between unload and load",
                options.sceneReloadFromMemory ? "memory" : "disk");
            // 처음 로드도 루프 안에서 한다. 큐브를 interval 프레임 그려 첫 프레임들에 생기는 것(ImGui 폰트 텍스처와 SRV 등)이
            // 생긴 뒤에 "올리기 전" 상태를 찍는다. 내린 채의 상태가 이것과 같아야 한다.
            reload.running = true;
            reload.unloaded = true;
        }
        else
        {
            loadScene();
        }
    }

    // 창 제목과 씬 시간용. 측정 시각은 Core/Clock.h(QPC)다.
    using SteadyClock = std::chrono::steady_clock;
    uint64_t frameCount = 0;
    uint64_t titleFrames = 0;
    const SteadyClock::time_point startTime = SteadyClock::now();
    SteadyClock::time_point titleTime = startTime;
    std::vector<FrameTiming> completedFrames;
    std::vector<DisplaySample> displaySamples;
    // 카메라와 회전하는 큐브. 오브젝트 수, 그리기 방식, 픽셀 셰이더 반복은 부하 설정으로 바꾼다.
    DemoScene scene;
    // 씬 위의 동적 큐브 프록시 (--scene-cubes, M9-1). 씬을 그리는 동안만 있다.
    SceneCubes sceneCubes;
    // 씬 위의 스킨드 캐릭터 (--scene-skinned, M10-2). 씬을 그리는 동안만 있다.
    SceneSkinned sceneSkinned;
    scene.SetAnimate(!options.staticObjects);
    StatsPanel panel;
    StatsPanel::Controls controls;
    controls.load = options.load;
    LoadSettings appliedLoad;
    bool loadApplied = false;
    std::optional<InputCheck> inputCheck;
    // 게임 쪽이 요청한 fif. 렌더 쪽은 SetFramesInFlight 명령을 실행할 때 바꾼다.
    uint32_t gameFif = options.framesInFlight;
    // 렌더링 기능 (M5-5, 결정 0041). 패널이 controls.features를 고치고, 맞춘 값이 controls.applied와 다르면 렌더 커맨드로 넘긴다.
    controls.features = options.features;
    controls.applied = options.features;
    uint64_t featureCycleStep = 0;

    while (!benchmarkOnly)
    {
        PROFILE_SCOPE("Game frame");
        // 슬롯과 DXGI 큐 자리를 먼저 기다리고, 그 뒤에 메시지(입력)를 처리한다.
        // 기다린 시간이 입력 샘플링과 화면 표시 사이에 끼지 않게 하기 위해서다 (결정 0004).
        // 단일 스레드 모드는 여기서 Renderer::BeginFrame을 한다. 렌더 스레드 모드는 렌더 스레드가 다음 묶음을 기다리기 전에 하고,
        // 게임 스레드의 앞섬 대기는 앞 프레임의 SubmitFrame 끝에서 했다 (둘 다 이 프레임의 입력 샘플링 앞이다).
        renderThread.BeginGameFrame();
        if (!window.PumpMessages())
        {
            break;
        }
        // 입력 샘플링 (결정 0010). 이 프레임에 반영되는 입력은 여기까지 처리한 메시지다. 이 뒤에 온 입력은 다음 프레임에 들어간다.
        // 씬 갱신(scene.Update)이 입력을 읽어 결과를 만들므로 그 앞이다.
        const int64_t inputSampleQpc = Clock::Now();
        if (window.IsMinimized())
        {
            continue;
        }

        uint32_t requestedFif = controls.requestedFif;
        controls.requestedFif = 0;
        // ImGui 입력 칸이 키보드를 쓰는 중이면 단축키를 넘긴다. F1은 언제나 받는다.
        const bool shortcuts = !debugUi.WantsKeyboard();
        for (const Platform::KeyPress& press : window.ConsumeKeyPresses())
        {
            if (press.key == VK_F1)
            {
                debugUi.SetVisible(!debugUi.Visible());
                Log::Info("Stats panel {} (frame {})", debugUi.Visible() ? "shown" : "hidden", renderThread.NextFrameIndex());
            }
            else if (!shortcuts)
            {
                continue;
            }
            else if (press.key >= '1' && press.key <= '0' + Renderer::kMaxFramesInFlight)
            {
                requestedFif = press.key - '0';
            }
            else if (press.key == 'C')
            {
                controls.highlight = !controls.highlight;
                inputCheck = InputCheck{ renderThread.NextFrameIndex(), press.qpc, controls.highlight };
            }
            else if (press.key == 'V' && loadedScene.active)
            {
                cameraIndex = (cameraIndex + 1) % CameraPresets::Count();
                cameraHistory.valid = false;
                LogCamera(loadedScene, cameraIndex);
            }
            else if (press.key == 'R' && !options.scenePath.empty() && !reload.running)
            {
                loadScene();
            }
        }
        if (options.fifCycle != 0 && frameCount != 0 && frameCount % options.fifCycle == 0)
        {
            requestedFif = gameFif % Renderer::kMaxFramesInFlight + 1;
        }
        if (requestedFif != 0 && requestedFif != gameFif)
        {
            // 렌더 쪽이 이 프레임을 그리기 전에 바꾸고, 새 swapchain에서 다시 기다린다 (RenderFrame이 BeginFrame을 다시 한다).
            // 이 프레임은 측정에서 빠진다 (FrameTiming::kFlagFifChanged).
            commands.SetFramesInFlight(requestedFif);
            gameFif = requestedFif;
        }

        // 기능 변경 (패널은 앞 프레임에 고쳤다). 렌더 쪽이 이 프레임을 그리기 전에 바꾼다 (SetFramesInFlight와 같은 자리).
        if (options.featureCycle != 0 && frameCount != 0 && frameCount % options.featureCycle == 0)
        {
            controls.features = options.features;
            const char* name = "start settings";
            if (featureCycleStep % 2 == 0)
            {
                const uint32_t variant = options.featureCycleVariant >= 0
                    ? static_cast<uint32_t>(options.featureCycleVariant) : static_cast<uint32_t>(featureCycleStep / 2);
                name = ApplyFeatureVariant(controls.features, variant);
            }
            Log::Info("Feature cycle step {} at frame {}: {}", featureCycleStep, renderThread.NextFrameIndex(), name);
            ++featureCycleStep;
        }
        {
            RenderFeatures effective = controls.features;
            NormalizeRenderFeatures(effective);
            if (!(effective == controls.applied))
            {
                commands.SetRenderFeatures(effective);
                controls.applied = effective;
            }
        }

        if (const auto size = window.ConsumeResize())
        {
            // 렌더 쪽이 이 프레임을 그리기 전에 GPU를 기다려 back buffer와 깊이 버퍼를 다시 만든다.
            commands.Resize(size->width, size->height);
        }

        // 부하 설정 (실행 인자, 패널). 패널에서 바꾼 값은 다음 프레임의 여기서 적용된다.
        if (!loadApplied || controls.load != appliedLoad)
        {
            scene.SetObjectCount(controls.load.objects);
            scene.SetDrawMode(controls.load.drawMode);
            scene.SetPixelShaderIterations(controls.load.pixelShaderIterations);
            LogLoadSettings(controls.load, loadApplied ? "changed" : "start");
            appliedLoad = controls.load;
            loadApplied = true;
        }
        scene.SetHighlight(controls.highlight);
        measurement.SetConditions(renderThread.NextFrameIndex(), { appliedLoad, debugUi.Visible() });

        // CPU 부하는 입력 샘플링과 제출 사이에 둔다. 입력을 받은 뒤의 게임 로직처럼 지연에 들어간다 (결정 0012).
        SpinCpu(appliedLoad.cpuLoadMs);

        const Platform::WindowSize clientSize = window.ClientSize();
        const float aspect = clientSize.height > 0 ? static_cast<float>(clientSize.width) / static_cast<float>(clientSize.height) : 1.0f;
        scene.Update(std::chrono::duration<double>(SteadyClock::now() - startTime).count(), aspect);

        const UiDrawSnapshot* ui = nullptr;
        if (debugUi.Visible())
        {
            PROFILE_SCOPE("Build UI");
            debugUi.BeginFrame();
            // 렌더 쪽 값은 우편함의 마지막 상태다 (렌더 스레드에서는 한두 프레임 늦다).
            const RenderStatus renderStatus = renderThread.Status();
            StatsPanel::Status status;
            status.build = MYENGINE_BUILD_CONFIG;
            status.framesInFlight = gameFif;
            status.vsync = options.vsync;
            status.width = clientSize.width;
            status.height = clientSize.height;
            status.frameIndex = renderStatus.frameIndex;
            status.renderThread = renderThread.Threaded();
            status.gameLead = renderThread.GameLead();
            status.uploadRing = renderStatus.uploadRing;
            status.descriptors = renderStatus.descriptors;
            controls.sceneLoaded = loadedScene.active;
            panel.Draw(status, controls);
            // 렌더 쪽이 그리는 동안 다음 NewFrame이 그리기 데이터를 바꾸므로 복사해 넘긴다 (결정 0023).
            ui = renderThread.CaptureUi(debugUi.EndFrame());
        }
        // 이 프레임의 명령을 넣는다: 프록시 생성·갱신·파괴, 캡처 요청, 프레임 그리기 (결정 0021, 0022).
        const int64_t enqueueStart = Clock::Now();
        // 렌더러는 씬을 그리면 큐브 프록시도 같은 패스에서 그린다 (M9-1, 결정 0050). 그래서 씬이 있는 동안 DemoScene(M4 큐브 장면)의
        // 프록시는 놓고, 큐브 프록시는 --scene-cubes만 둔다 (없으면 씬 화면이 M6 그대로).
        if (loadedScene.active)
        {
            scene.ReleaseProxies(commands);
            sceneCubes.Sync(commands, options.sceneCubes, frameCount, loadedScene.boundsMin, loadedScene.boundsMax);
            sceneSkinned.Sync(commands, options.sceneSkinned, frameCount, loadedScene.boundsMin, loadedScene.boundsMax, flushRenderingCommands);
        }
        else
        {
            sceneCubes.Release(commands);
            sceneSkinned.Release(commands);
            scene.SyncProxies(commands, options.proxyUpdate);
        }
        if (loadedScene.active && options.proxyUpdate == ProxyUpdateMode::Snapshot)
        {
            // 씬 노드는 움직이지 않으므로 Dirty면 보낼 것이 없다. Snapshot은 프레임마다 전부 보낸다.
            commands.UpdateProxies(loadedScene.proxies, loadedScene.objects);
        }
        FrameDesc frame;
        frame.view = scene.View();
        if (loadedScene.active)
        {
            frame.view.drawScene = true;
            // 시점: 고정 시점, 또는 프레임 번호로 정하는 카메라 경로 (M5-4). 경로가 없으면 고정 시점 그대로다 (같은 식, 같은 값).
            // 캐스케이드 섀도우 분할용 투영 값 (M5-3). reversed-Z(0005 측정용, 디퍼드 + 그림자 켬)면 투영을 바꿔 넣는다.
            const CameraPose pose = CameraPath::Evaluate(options.cameraPath, cameraIndex, frameCount, loadedScene.boundsMin, loadedScene.boundsMax);
            const CameraSetup camera = CameraPresets::SetupLookAt(pose.eye, pose.target, aspect);
            frame.view.viewProjection = CameraPresets::ViewProjection(camera, controls.applied.depthMode == DepthMode::Reversed);
            frame.view.cameraView = camera.view;
            frame.view.cameraFovY = camera.fovY;
            frame.view.cameraAspect = camera.aspect;
            frame.view.cameraNearZ = camera.nearZ;
            frame.view.cameraFarZ = camera.farZ;
            frame.view.cameraPosition = pose.eye;
            // 앞 프레임 행렬 (모션 벡터). 이어지지 않으면 지금 행렬을 넣는다 (모션 0, TAA history 버림).
            frame.view.cameraCut = !cameraHistory.valid || cameraHistory.aspect != aspect;
            frame.view.previousViewProjection = frame.view.cameraCut ? frame.view.viewProjection : cameraHistory.viewProjection;
            cameraHistory = { true, aspect, frame.view.viewProjection };
            // 위에서 비스듬히 내려오는 빛 (Sponza 중정에 그림자 없이 들어온다). 고정값이다: 프레임 번호, 시간에 따라 바뀌지 않는다 (결정 0034).
            frame.view.lightDirection = options.lightDirection;
        }
        else
        {
            cameraHistory.valid = false;
        }
        if (!options.capturePath.empty() && frameCount == options.captureFrame)
        {
            commands.RequestCapture(options.capturePath);
        }
        frame.inputSampleQpc = inputSampleQpc;
        frame.ui = ui;
        frame.commandEnqueueTicks = Clock::Now() - enqueueStart;
        // 게임 프레임의 끝: 프레임 명령을 넣고 렌더 쪽에 넘긴다. 단일 스레드 모드는 여기서 실행한다(M3-1과 같은 자리).
        // 렌더 스레드 모드는 앞섬 제한(--game-lead)까지 기다린다.
        renderThread.SubmitFrame(frame);
        ++frameCount;
        ++titleFrames;

        if (options.threadCheckUnsafe && frameCount == 30)
        {
            // 시험용 틀린 코드: 게임 스레드가 렌더 쪽 함수를 직접 부른다. 렌더 스레드 모드면 소유 스레드 검사가 잡는다 (종료 코드 2).
            Log::Warning("Thread check test: calling Renderer::GetStatus from the game thread");
            (void)renderer.GetStatus();
        }

        // GPU 결과까지 나온 프레임(fif 프레임 전)의 기록을 받는다.
        renderThread.TakeCompletedFrames(completedFrames);
        for (const FrameTiming& timing : completedFrames)
        {
            measurement.Add(timing);
            panel.Add(timing);
            if (inputCheck && timing.frameIndex == inputCheck->frameIndex)
            {
                // 키 메시지 → 입력 샘플링은 정의 밖(프레임 간격 안에서 고르게 퍼진다)이고, 입력 샘플링 → GPU 끝이 측정하는 지연이다.
                Log::Info("Input check: key C (highlight {}) applied in frame {}: key message -> input sample {:.3f} ms, "
                    "input sample -> GPU frame done {:.3f} ms, key message -> GPU frame done {:.3f} ms",
                    inputCheck->highlight ? "on" : "off", timing.frameIndex,
                    Clock::ToMilliseconds(timing.inputSampleQpc - inputCheck->keyQpc),
                    timing.HasInputLatency() ? Clock::ToMilliseconds(timing.InputLatencyTicks()) : -1.0,
                    timing.HasGpu() ? Clock::ToMilliseconds(timing.GpuFrame().qpcEnd - inputCheck->keyQpc) : -1.0);
                inputCheck.reset();
            }
        }
        renderThread.TakeDisplaySamples(displaySamples);
        measurement.AddDisplaySamples(displaySamples);
        if (stopWhenMeasured && measurement.HasCompleteSection())
        {
            window.RequestClose();
        }

        const SteadyClock::time_point now = SteadyClock::now();
        const double elapsed = std::chrono::duration<double>(now - titleTime).count();
        if (elapsed >= 0.5)
        {
            const double ms = elapsed * 1000.0 / static_cast<double>(titleFrames);
            window.SetTitle(std::format(L"dx12-myengine | {}x{} | {:.2f} ms | vsync {} | frames in flight {} (1/2/3) | render thread {} | stats F1",
                window.ClientSize().width, window.ClientSize().height, ms, options.vsync ? L"on" : L"off", gameFif,
                renderThread.Threaded() ? std::format(L"on, lead {}", renderThread.GameLead()) : std::wstring(L"off")));
            titleTime = now;
            titleFrames = 0;
        }

        // 씬 재로드 (--scene-reload). 프레임 사이(RenderFrame 뒤)에서 내리고 올린다. loadCycle은 지금까지 올린 횟수다.
        if (reload.running && frameCount - reload.phaseStart >= options.sceneReloadInterval)
        {
            if (!reload.unloaded)
            {
                // 올린 채 interval 프레임을 그렸다. 앞 단계에서 놓은 것(옛 씬, 업로드 원본, 밉 디스크립터)이 다 파괴된 상태다.
                const uint32_t cycle = loadCycle - 1;
                const std::string reason = std::format("scene reload {}: loaded", cycle);
                reload.loadedSnapshots.push_back(TakeReloadSnapshot(renderThread, reason, cycle, "loaded"));
                if (cycle == options.sceneReloads)
                {
                    reload.running = false;
                    // 올린 채는 처음부터, 내린 채는 첫 언로드 뒤부터 블록이 같아야 한다 (빈 블록 하나).
                    const bool loadedSame = CheckReloadSnapshots("loaded", reload.loadedSnapshots, 0);
                    const bool unloadedSame = CheckReloadSnapshots("unloaded", reload.unloadedSnapshots, 1);
                    // --release-test는 프레임마다 시험 버퍼를 큐에 넣으므로 찍는 순간 대기 항목과 할당 수가 fif에 따라 달라진다.
                    // 그때는 비교를 남기기만 하고 실패로 보지 않는다 (지연 삭제 위반은 따로 종료 코드 2).
                    const bool strict = options.releaseTestInterval == 0;
                    reloadLeak = strict && (!loadedSame || !unloadedSame);
                    Log::Info("Scene reload finished: {} reloads, {}", cycle,
                        !strict ? "snapshot check reported only (--release-test keeps test buffers in flight)"
                                : reloadLeak ? "snapshots differ (leak)" : "no leak");
                    if (options.frameLimit == 0)
                    {
                        window.RequestClose();
                    }
                }
                else
                {
                    // 직전 RenderFrame까지 GPU가 이 씬을 그리고 있다.
                    if (options.sceneReloadImmediate)
                    {
                        // Renderer::LoadScene이 옛 씬을 놓는다 (--scene-replace).
                        loadScene();
                    }
                    else
                    {
                        unloadScene();
                        reload.unloaded = true;
                    }
                    reload.phaseStart = frameCount;
                }
            }
            else
            {
                // 내린 채(큐브) interval 프레임을 그렸다. 옛 씬의 텍스처, 버퍼, 인덱스가 다 파괴된 상태다.
                const char* label = loadCycle == 0 ? "before first load" : "unloaded";
                const std::string reason = std::format("scene reload {}: {}", loadCycle, label);
                reload.unloadedSnapshots.push_back(TakeReloadSnapshot(renderThread, reason, loadCycle, label));
                loadScene();
                reload.unloaded = false;
                reload.phaseStart = frameCount;
            }
            if (reload.running && !loadedScene.active && !reload.unloaded)
            {
                Log::Error("Scene reload: load failed, stopping the reload test");
                reload.running = false;
                reloadLeak = true;
            }
        }

        if (options.frameLimit != 0 && frameCount == options.frameLimit)
        {
            window.RequestClose();
        }
    }
    if (reload.running)
    {
        Log::Warning("Scene reload stopped after {} of {} loads (window closed or --frames reached), not checked", loadCycle, options.sceneReloads + 1);
    }

    const double totalSeconds = std::chrono::duration<double>(SteadyClock::now() - startTime).count();
    Log::Info("Frames: {}, average {:.3f} ms", frameCount, frameCount > 0 ? totalSeconds * 1000.0 / static_cast<double>(frameCount) : 0.0);

    // 게임 쪽 오브젝트가 프록시를 놓고 씬을 내린다. 명령을 실행한 뒤에 렌더러를 정리한다.
    scene.ReleaseProxies(commands);
    sceneCubes.Release(commands);
    sceneSkinned.Release(commands);
    if (loadedScene.active)
    {
        ReleaseLoadedScene(commands, loadedScene);
    }
    flushRenderingCommands();

    // 렌더러 정리도 명령으로 렌더 쪽에서 한다 (GPU 객체는 모두 소유 스레드에서 놓인다). 그 뒤 렌더 스레드를 끝낸다.
    const RendererShutdownResult shutdown = ShutdownRendering(renderThread);

    // Shutdown이 마지막 슬롯들의 GPU 결과까지 읽어 우편함에 넣어 둔다.
    renderThread.TakeCompletedFrames(completedFrames);
    for (const FrameTiming& timing : completedFrames)
    {
        measurement.Add(timing);
    }
    renderThread.TakeDisplaySamples(displaySamples);
    measurement.AddDisplaySamples(displaySamples);
    measurement.Finish();
    // DX12 백엔드(Renderer::Shutdown)를 정리한 뒤 컨텍스트와 Win32 백엔드를 정리한다.
    debugUi.Shutdown();
    LogProcessMemory();

    // 지연 삭제 위반, 소유 스레드 위반, debug layer 결과로 종료 코드를 정한다 (결정 0015, 0023).
    return RenderingExitCode(shutdown, options.debugLayer, allocBenchFailed, reloadLeak);
}
