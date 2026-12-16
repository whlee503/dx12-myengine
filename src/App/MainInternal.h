// App 내부 헤더 (결정 0048): Main.cpp를 나눈 파일들이 함께 쓰는 타입과 함수. 이름 있는 namespace MainInternal에 둔다.
// 이 파일은 App의 Main*.cpp만 include한다. 함수 정의는 아래 파일에 있다.
//   MainOptions.cpp       명령줄 해석 (ParseCommandLine)과 실행 인자 도움말 주석
//   MainFeatureCycle.cpp  --feature-cycle의 변형 (ApplyFeatureVariant)
//   MainLog.cpp           실행 로그 헬퍼 (Build, GPU memory, Bindless, Load, Camera, Process memory)
//   MainScene.cpp         씬 경로 찾기, 씬 로드 CSV, 씬 내리기
//   MainReloadCheck.cpp   씬 재로드 누수 확인 (스냅숏과 비교)
//   Main.cpp              wWinMain (초기화, 메인 루프, 종료)
// LoadScene은 flush 콜백을 템플릿 인자로 받으므로 정의가 이 헤더에 있다 (본문은 원본 그대로).
#pragma once

#include "App/AllocBenchmark.h"
#include "App/CameraPath.h"
#include "App/CameraPresets.h"
#include "App/CommandBenchmark.h"
#include "App/DemoScene.h"
#include "App/DescriptorBenchmark.h"
#include "App/SceneCubes.h"
#include "App/SceneSkinned.h"
#include "App/LoadSettings.h"
#include "Asset/GltfLoader.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Renderer/RenderCommands.h"
#include "Renderer/RenderFeatures.h"
#include "Renderer/Renderer.h"
#include "Renderer/RenderThread.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace MainInternal
{
#if defined(MYENGINE_DEBUG)
    constexpr bool kDebugBuild = true;
#else
    constexpr bool kDebugBuild = false;
#endif

    struct Options
    {
        // 디퍼드 라이팅의 고정 빛 방향 (빛이 나아가는 방향). --light-direction X,Y,Z로 바꾼다 (M5-3, 그림자 확인용).
        Math::Vec3 lightDirection{ 0.25f, -1.0f, 0.35f };
        bool debugLayer = kDebugBuild;
        bool gpuValidation = kDebugBuild;
        bool vsync = true;
        uint32_t width = 1280;
        uint32_t height = 720;
        uint64_t frameLimit = 0;
        uint32_t framesInFlight = 2;
        uint64_t fifCycle = 0;
        // N프레임마다 기능 설정을 바꾼다 (M5-5, 결정 0041). 0이면 끔.
        uint64_t featureCycle = 0;
        int32_t featureCycleVariant = -1; // -1이면 변형을 모두 차례로
        std::filesystem::path measurePath;
        bool ui = true;
        LoadSettings load;
        RHI::AllocationMode allocationMode = RHI::AllocationMode::Default;
        uint32_t releaseTestInterval = 0;
        bool releaseTestUnsafe = false;
        AllocBenchmarkDesc allocBench;
        bool runAllocBench = false;
        uint32_t bindlessCapacity = 65536;
        bool imguiSharedHeap = true;
        bool graphAliasing = true;
        bool graphSynthetic = false;
        std::filesystem::path graphDotPath;
        DescriptorBenchmarkDesc descriptorBench;
        bool runDescriptorBench = false;
        std::filesystem::path scenePath;
        SceneUploadOptions sceneUpload;
        bool rtBlasGiven = false;        // --rt-blas를 직접 줬나 (아니면 TLAS를 켜는 설정이 BLAS도 켠다, M6-2)
        TlasTestOptions tlasTest;        // --rt-tlas-instances, --rt-tlas-motion (M6-2, 결정 0043)
        std::filesystem::path sceneLoadCsv;
        uint32_t camera = 0;
        CameraPathSettings cameraPath;
        SceneCubes::Settings sceneCubes; // --scene-cubes (M9-1)
        SceneSkinned::Settings sceneSkinned; // --scene-skinned (M10-2)
        SkinningOptions skinning;            // --skinning, --skinned-motion, --skinning-verify (M10-2)
        uint64_t uploadRingBytes = 8ull * 1024 * 1024; // --upload-ring-mib (M10-2: CPU 스키닝 비교)
        std::filesystem::path capturePath;
        uint64_t captureFrame = 60;
        uint32_t sceneReloads = 0;
        uint32_t sceneReloadInterval = 30;
        bool sceneReloadImmediate = false;
        bool sceneReloadFromMemory = false;
        ProxyUpdateMode proxyUpdate = ProxyUpdateMode::Dirty;
        bool staticObjects = false;
        CommandBenchmarkDesc commandBench;
        bool runCommandBench = false;
        bool renderThread = true;
        uint32_t gameLead = 1;
        GameLeadWait leadWait = GameLeadWait::Begun;
        bool threadCheckUnsafe = false;
        RenderFeatures features;
        HandoffBenchmarkDesc handoffBench;
        bool runHandoffBench = false;
    };

    // 명령줄 해석 (MainOptions.cpp). 잘못된 인자는 경고를 남기고 건너뛴다.
    Options ParseCommandLine();

    // --feature-cycle의 변형 (MainFeatureCycle.cpp).
    const char* ApplyFeatureVariant(RenderFeatures& f, uint32_t variant);

    // 실행 로그 헬퍼 (MainLog.cpp).
    void LogBuildConfiguration(const Options& options);
    void LogMemoryOptions(const Options& options);
    void LogBindlessOptions(const Options& options);
    void LogLoadSettings(const LoadSettings& load, const char* reason);

    // 게임 쪽 glTF 씬: 메시 노드의 트랜스폼(렌더 데이터의 원본)과 그 프록시 번호. 렌더 쪽 GPU 씬은 Renderer가 갖는다.
    struct LoadedScene
    {
        bool active = false;
        Math::Vec3 boundsMin;
        Math::Vec3 boundsMax;
        // 씬 오브젝트 번호(Asset::Scene::meshNodes 순서)마다 하나.
        std::vector<SceneObject> objects;
        std::vector<ProxyId> proxies;
    };

    void LogCamera(const LoadedScene& scene, uint32_t index);
    void LogProcessMemory();

    // 씬 경로와 씬 로드 CSV, 씬 내리기 (MainScene.cpp). 정의에 설명이 있다.
    std::filesystem::path ResolveScenePath(const std::filesystem::path& argument);
    void AppendSceneLoadCsv(const std::filesystem::path& path, const std::filesystem::path& scenePath, const SceneUploadOptions& upload,
        const Asset::GltfLoadStats& load, const SceneUploadStats& stats, uint32_t cycle, const char* cpuSource, double loadTotalMs);
    void ReleaseLoadedScene(RenderCommands& commands, LoadedScene& loaded);

    // CPU 로드(glTF 파싱, 이미지 디코드) 뒤 GPU로 올린다. 어느 단계든 실패하면 오류 로그를 남기고 큐브로 간다.
    // cpuScene이 있으면 디스크를 읽지 않고 그것을 올린다. keepCpuScene이면 디스크에서 읽은 CPU 씬을 cpuScene에 남긴다
    // (--scene-reload-source memory, 결정 0020). 아니면 CPU 씬은 업로드 명령이 끝나면 놓인다.
    // 올리기는 명령으로 넣고 flush(FlushRenderingCommands)로 끝까지 기다린다. 이미 올린 씬이 있으면 그 프록시를 먼저
    // 파괴하는 명령을 넣는다. 옛 GPU 씬은 렌더 쪽 LoadScene이 options.sceneUpload.flushPreviousScene대로 놓는다 (결정 0020).
    template <class Flush>
    LoadedScene LoadScene(RenderCommands& commands, Flush&& flush, const Options& options, LoadedScene& previous,
        std::shared_ptr<const Asset::Scene>& cpuScene, bool keepCpuScene, uint32_t cycle)
    {
        if (previous.active)
        {
            commands.DestroyProxies(previous.proxies);
            previous.proxies.clear();
            previous.active = false;
        }
        LoadedScene result;
        const int64_t start = Clock::Now();
        const std::filesystem::path path = ResolveScenePath(options.scenePath);
        Asset::Scene diskScene;
        Asset::GltfLoadStats loadStats;
        const bool fromMemory = cpuScene != nullptr;
        if (!fromMemory)
        {
            std::string error;
            if (!Asset::LoadGltfFile(path, Asset::GltfLoadOptions{}, diskScene, loadStats, error))
            {
                Log::Error("Scene load failed ({}): {}. Drawing the cube instead", path.string(), error);
                return result;
            }
            for (const std::string& warning : loadStats.warnings)
            {
                Log::Warning("glTF: {}", warning);
            }
            const Asset::GltfLoadTimings& t = loadStats.timings;
            Log::Info("Scene loaded on the CPU ({}): {} primitives, {} materials, {} images, {} vertices, {} indices; "
                "parse {:.2f} ms, buffers {:.2f} ms, scene {:.2f} ms, image read {:.2f} ms, decode {:.2f} ms ({} threads), total {:.2f} ms",
                path.filename().string(), loadStats.primitives, loadStats.materials, loadStats.images, loadStats.vertices, loadStats.indices,
                t.parseMs, t.buffersMs, t.sceneMs, t.imageReadMs, t.imageDecodeMs, loadStats.decodeThreads, t.totalMs);
        }
        // 명령이 CPU 씬을 소유해 간다 (렌더 쪽이 다 읽을 때까지). 디스크에서 읽은 것은 옮긴다.
        const std::shared_ptr<const Asset::Scene> scene = fromMemory ? cpuScene : std::make_shared<const Asset::Scene>(std::move(diskScene));
        SceneLoadResult load;
        commands.LoadScene(scene, options.sceneUpload, &load);
        flush();
        const SceneUploadStats& uploadStats = load.stats;
        if (!load.loaded)
        {
            return result;
        }
        const double totalMs = Clock::ToMilliseconds(Clock::Now() - start);
        Log::Info("Scene load {} ({}): CPU {:.2f} ms, previous scene wait {:.2f} ms, upload {:.2f} ms, total {:.2f} ms", cycle,
            fromMemory ? "CPU scene kept in memory" : "read from disk", loadStats.timings.totalMs, uploadStats.replaceWaitMs, uploadStats.totalMs, totalMs);
        if (!options.sceneLoadCsv.empty())
        {
            AppendSceneLoadCsv(options.sceneLoadCsv, path, options.sceneUpload, loadStats, uploadStats, cycle, fromMemory ? "memory" : "disk", totalMs);
        }
        result.active = true;
        result.boundsMin = scene->worldBounds.min;
        result.boundsMax = scene->worldBounds.max;
        // 메시 노드마다 프록시 하나 (씬 오브젝트 번호 = meshNodes 안의 순서, GpuScene의 draw와 같은 번호).
        result.objects.reserve(scene->meshNodes.size());
        for (const uint32_t nodeIndex : scene->meshNodes)
        {
            result.objects.push_back({ scene->nodes[nodeIndex].world, Math::Vec4(1.0f, 1.0f, 1.0f, 1.0f) });
        }
        result.proxies.resize(result.objects.size(), kInvalidProxyId);
        commands.CreateProxies(ProxyMesh::Scene, result.objects, result.proxies, 0);
        if (!fromMemory && keepCpuScene)
        {
            cpuScene = scene;
        }
        return result;
    }

    // 씬 재로드 누수 확인 (M2-5, 결정 0020). 한 단계(올린 채, 내린 채)를 interval 프레임 그린 뒤, 그 단계 앞에서 놓은 것이
    // 지연 삭제 큐를 다 빠져나간 상태를 찍는다. 같은 단계의 상태끼리 같아야 한다.
    struct ReloadSnapshot
    {
        uint32_t cycle = 0;
        uint64_t frame = 0;
        ResourceSnapshot gpu;
        uint64_t privateBytes = 0;
    };

    // 씬 재로드 누수 확인 (MainReloadCheck.cpp).
    ReloadSnapshot TakeReloadSnapshot(RenderThread& renderThread, const std::string& reason, uint32_t cycle, const char* label);
    bool CheckReloadSnapshots(const char* label, const std::vector<ReloadSnapshot>& snapshots, size_t blockReference);

    struct SceneReloadState
    {
        bool running = false;
        bool unloaded = false;
        uint64_t phaseStart = 0;
        std::vector<ReloadSnapshot> loadedSnapshots;
        std::vector<ReloadSnapshot> unloadedSnapshots;
    };
}
