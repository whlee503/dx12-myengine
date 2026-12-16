// Renderer의 씬과 프록시: glTF 씬 올리기·내리기(LoadScene, UnloadScene), 씬 프록시 생성·갱신·파괴 (결정 0048).

#include "Renderer/Renderer.h"

#include "Core/Clock.h"
#include "Core/Log.h"

#include <algorithm>
#include <format>
#include <memory>
#include <span>
#include <string>

void Renderer::CreateProxies(ProxyMesh mesh, std::span<const ProxyId> ids, std::span<const SceneObject> data, uint32_t firstSceneObject)
{
    for (size_t i = 0; i < ids.size(); ++i)
    {
        m_proxies.Create(ids[i], mesh, firstSceneObject + static_cast<uint32_t>(i), data[i], m_frameIndex);
    }
    // TLAS 인스턴스 구성이 바뀐다 (M6-2, 결정 0043: 다음 RT 프레임은 rebuild). 큐브 프록시도 동적 인스턴스로 TLAS에 들어간다
    // (M9-5, 결정 0064). 인스턴스 순서가 오브젝트 배열 순서라 큐브가 생기면 번호가 바뀐다.
    if (!ids.empty())
    {
        ++m_rtStructureVersion;
    }
}

void Renderer::UpdateProxies(std::span<const ProxyId> ids, std::span<const SceneObject> data, bool cut)
{
    for (size_t i = 0; i < ids.size(); ++i)
    {
        // 프록시의 world가 실제로 바뀌면 Auto는 다음 RT 프레임에 refit한다 (씬 프록시와 동적 프록시 모두, M9-5). 같은 값을 다시 보낸
        // 갱신(멈춘 캐릭터, 프레임마다 보내는 레벨 물체)은 TLAS를 건드리지 않는다 (결정 0065). 색만 바뀌면 TLAS와 상관없다 (hit 셰이딩이
        // 그 프레임 오브젝트 배열에서 읽는다).
        // 스킨드 프록시도 같다 (M10-3, 결정 0075). 제자리 애니메이션처럼 world가 그대로여도 포즈가 바뀌면 스킨드 BLAS가 갱신되고,
        // 그때 PrepareTlas가 트랜스폼 표시를 켠다 (BLAS 경계가 바뀌어 TLAS refit이 필요하다).
        const bool skinned = m_proxies.IsInList(ids[i], ProxyMesh::Skinned);
        if (!m_rtTransformsDirty && m_proxies.WorldDiffers(ids[i], data[i].world))
        {
            m_rtTransformsDirty = true;
        }
        if (skinned && cut)
        {
            // 이 프레임은 앞 스킨드 위치도 읽지 않는다 (결정 0073, 0061의 cut).
            m_skinning->MarkCut(ids[i], m_frameIndex);
        }
        // 앞 world 행렬의 기준은 이 명령 뒤에 그릴 프레임 번호다 (M9-1, 결정 0051).
        m_proxies.Update(ids[i], data[i], m_frameIndex, cut);
    }
}

void Renderer::DestroyProxies(std::span<const ProxyId> ids)
{
    for (const ProxyId id : ids)
    {
        // 씬·동적·스킨드 프록시 모두 TLAS 구성을 바꾼다 (동적은 swap-remove로 배열 번호가 바뀐다, M9-5. 스킨드는 M10-3, 결정 0075).
        if (m_proxies.IsInList(id, ProxyMesh::Skinned))
        {
            // 풀 자리를 놓는다. 스킨드 BLAS 배치는 다음 PrepareTlas가 프레임 목록을 보고 다시 정한다.
            m_skinning->DestroyInstance(id);
        }
        if (m_proxies.Contains(id))
        {
            ++m_rtStructureVersion;
        }
        m_proxies.Destroy(id);
    }
}

void Renderer::LoadSkinnedMesh(std::shared_ptr<const Asset::Scene> scene, SkinnedMeshLoadResult& result)
{
    THREAD_CHECK(m_owner, "Renderer::LoadSkinnedMesh");
    GpuScene::Context context;
    context.device = m_device->Native();
    context.allocator = m_allocator.get();
    context.queue = m_directQueue.get();
    context.releaseQueue = m_releaseQueue.get();
    context.bindlessHeap = m_bindlessHeap.get();
    context.mipGenPass = m_mipGenPass.get();
    context.loadGraph = &m_loadGraph;
    context.loadObserver = &m_loadScopes;
    m_skinning->LoadMesh(context, std::move(scene), result);
}

void Renderer::UnloadSkinnedMesh(SkinnedMeshId mesh)
{
    THREAD_CHECK(m_owner, "Renderer::UnloadSkinnedMesh");
    m_skinning->UnloadMesh(mesh, *m_releaseQueue, *m_bindlessHeap);
    // 스킨드 프록시가 모두 없어졌으면 정점 풀도 놓는다 (M10-3). 앱은 프록시를 파괴한 뒤 메시를 내리므로 여기서 본다
    // (UnloadScene은 프록시 파괴보다 앞 프레임이다). 씬 재로드 검사의 "내린 채" 상태가 풀을 만들기 전과 같아야 한다.
    m_skinning->ReleasePoolsIfUnused(*m_releaseQueue);
}

void Renderer::CreateSkinnedProxies(SkinnedMeshId mesh, std::span<const ProxyId> ids, std::span<const SceneObject> data)
{
    for (size_t i = 0; i < ids.size(); ++i)
    {
        // 프록시 표가 받지 않으면(잘못된 번호) 인스턴스도 만들지 않는다. 인스턴스가 실패한 프록시는 표에 남아도 그리지 않는다.
        if (m_proxies.Create(ids[i], ProxyMesh::Skinned, 0, data[i], m_frameIndex))
        {
            m_skinning->CreateInstance(ids[i], mesh, *m_releaseQueue);
        }
    }
    // 스킨드 프록시도 동적 인스턴스로 TLAS에 들어간다 (M10-3, 결정 0075): 구성이 바뀐다.
    if (!ids.empty())
    {
        ++m_rtStructureVersion;
    }
}

void Renderer::UpdateSkinnedPoses(std::span<const ProxyId> ids, std::span<const Math::Mat4> palettes, uint32_t jointsPerProxy)
{
    for (size_t i = 0; i < ids.size(); ++i)
    {
        m_skinning->SetPose(ids[i], palettes.subspan(i * jointsPerProxy, jointsPerProxy));
    }
}

void Renderer::LogSkinningStats() const
{
    const GpuSkinning::Stats& stats = m_skinning->GetStats();
    if (stats.frames == 0 && stats.poolGrows == 0)
    {
        return;
    }
    const double frames = static_cast<double>(std::max<uint64_t>(stats.frames, 1));
    Log::Info("Skinning ({}, motion {}): {} frames, {:.2f} proxies/frame, {:.0f} vertices/frame, previous positions in {:.1f}% of proxy-frames, "
        "upload {:.1f} KiB/frame, prepare {:.3f} ms/frame (CPU skin {:.3f}, copy {:.3f}), pools {} grows ({:.2f} MiB each), verify {} runs, {} failures",
        SkinningModeName(m_skinningOptions.mode), m_skinningOptions.skinnedMotion ? "skinned" : "rigid", stats.frames,
        static_cast<double>(stats.instanceFrames) / frames, static_cast<double>(stats.vertexFrames) / frames,
        stats.instanceFrames == 0 ? 0.0 : 100.0 * static_cast<double>(stats.previousValidFrames) / static_cast<double>(stats.instanceFrames),
        static_cast<double>(stats.uploadBytes) / frames / 1024.0, Clock::ToMilliseconds(stats.prepareTicks) / frames,
        Clock::ToMilliseconds(stats.cpuSkinTicks) / frames, Clock::ToMilliseconds(stats.cpuCopyTicks) / frames, stats.poolGrows,
        static_cast<double>(stats.poolBytes) / (1024.0 * 1024.0), stats.verifyRuns, stats.verifyFailures);
    if (stats.verifyFailures != 0)
    {
        Log::Warning("Skinning verify: {} of {} runs failed", stats.verifyFailures, stats.verifyRuns);
    }
}

bool Renderer::LoadScene(const Asset::Scene& scene, const SceneUploadOptions& options, SceneUploadStats& stats)
{
    THREAD_CHECK(m_owner, "Renderer::LoadScene");
    double replaceWaitMs = 0.0;
    if (m_scene && options.flushPreviousScene)
    {
        // 앞 프레임들이 아직 옛 씬을 그리고 있을 수 있다. 업로드도 끝에 GPU 완료를 기다리므로, 먼저 기다려 옛 씬을 파괴하고
        // 그 메모리(D3D12MA 블록)에 새 씬을 올린다. 기다리지 않으면 두 씬이 함께 있다가 새 씬이 새 블록에 흩어진다 (결정 0020).
        const int64_t start = Clock::Now();
        UnloadScene();
        m_directQueue->Flush();
        m_releaseQueue->ReleaseAllAfterFlush();
        replaceWaitMs = Clock::ToMilliseconds(Clock::Now() - start);
        Log::Info("Scene replace: previous scene destroyed after waiting for the GPU ({:.2f} ms)", replaceWaitMs);
    }
    UnloadScene();
    m_scene = std::make_unique<GpuScene>();
    GpuScene::Context context;
    context.device = m_device->Native();
    context.allocator = m_allocator.get();
    context.queue = m_directQueue.get();
    context.releaseQueue = m_releaseQueue.get();
    context.bindlessHeap = m_bindlessHeap.get();
    context.mipGenPass = m_mipGenPass.get();
    context.loadGraph = &m_loadGraph;
    context.loadObserver = &m_loadScopes;
    // --graph-dot: 첫 로드의 로드 그래프만 쓴다.
    context.loadGraphDot = std::move(m_loadGraphDot);
    m_loadGraphDot.clear();
    SceneUploadOptions uploadOptions = options;
    if (uploadOptions.rayTracing.enabled && !m_device->IsRayQuerySupported())
    {
        // 렌더러의 레이트레이싱은 inline RayQuery(DXR 1.1)만 쓴다 (결정 0042). 그보다 낮으면 BLAS를 만들지 않는다.
        Log::Warning("Ray tracing disabled: raytracing tier {} < 1.1, the scene BLAS is not built",
            static_cast<int>(m_device->RaytracingTier()));
        uploadOptions.rayTracing.enabled = false;
    }
    const bool uploaded = m_scene->Upload(context, scene, uploadOptions, stats);
    stats.replaceWaitMs = replaceWaitMs; // Upload가 stats를 비운다
    if (!uploaded)
    {
        Log::Error("Scene upload failed, falling back to the cube");
        UnloadScene();
        return false;
    }
    constexpr double kMiB = 1024.0 * 1024.0;
    Log::Info("Scene upload (mips {}, staging {}): {} textures ({} mip levels, {:.1f} MiB pixels, {:.1f} MiB allocated, {} committed), "
        "buffers {:.1f} MiB, {} materials, {} draws, {} descriptors",
        MipGenerationName(options.mips),
        options.stagingBufferBytes == 0 ? std::string("one buffer")
            : std::format("two {:.0f} MiB buffers", static_cast<double>(options.stagingBufferBytes) / kMiB),
        stats.textures, stats.mipLevels, static_cast<double>(stats.texturePixelBytes) / kMiB,
        static_cast<double>(stats.textureAllocatedBytes) / kMiB, stats.committedTextures,
        static_cast<double>(stats.bufferAllocatedBytes) / kMiB, stats.materials, stats.draws, stats.descriptors);
    Log::Info("Scene upload timings: total {:.2f} ms (cpu mips {:.2f} ms on {} threads, create {:.2f} ms, write + record {:.2f} ms, "
        "final wait {:.2f} ms), GPU copy {:.2f} ms, GPU mips {:.2f} ms ({} dispatches, {} barriers), GPU span {:.2f} ms, "
        "{} submits, staging {:.1f} MiB capacity / {:.1f} MiB written, stalls {} ({:.2f} ms), load graph {} passes, {} barrier calls, "
        "declare + compile {:.3f} ms",
        stats.totalMs, stats.cpuMipMs, stats.cpuMipThreads, stats.createMs, stats.recordMs, stats.waitMs, stats.gpuCopyMs,
        stats.gpuMipMs, stats.mipGenDispatches, stats.mipGenBarriers, stats.gpuSpanMs, stats.submits,
        static_cast<double>(stats.stagingCapacity) / kMiB, static_cast<double>(stats.stagingBytes) / kMiB,
        stats.stagingStalls, stats.stagingStallMs, stats.loadGraphPasses, stats.loadGraphBarrierCalls, stats.loadGraphMs);
    Log::Info("Scene upload memory: DXGI local {:.1f} -> {:.1f} MiB (+{:.1f}), non-local {:.1f} -> {:.1f} MiB while staging is alive",
        static_cast<double>(stats.localBefore) / kMiB, static_cast<double>(stats.localAfter) / kMiB,
        (static_cast<double>(stats.localAfter) - static_cast<double>(stats.localBefore)) / kMiB,
        static_cast<double>(stats.nonLocalBefore) / kMiB, static_cast<double>(stats.nonLocalPeak) / kMiB);
    if (stats.blas.built)
    {
        const BlasBuildStats& blas = stats.blas;
        const BlasBuildOptions& rt = uploadOptions.rayTracing;
        Log::Info("Scene BLAS (unit {}, compaction {}, scratch budget {}): {} BLAS, {} geometries ({} alpha-tested), {} instances, "
            "{} triangles; result {:.3f} MiB (allocated {:.3f}), compacted {:.3f} MiB (allocated {:.3f}), scratch buffer {:.3f} MiB "
            "(sum {:.3f}, largest {:.3f}, {} batches), table {} bytes; GPU build {:.3f} ms, GPU compact {:.3f} ms, "
            "CPU {:.2f} ms (prebuild {:.2f}, create {:.2f}, record + submit {:.2f}), wait {:.2f} ms, total {:.2f} ms",
            RayTracing::BlasGranularityName(rt.granularity), rt.compaction ? "on" : "off",
            rt.scratchBudgetBytes == 0 ? std::string("none") : std::format("{:.1f} MiB", static_cast<double>(rt.scratchBudgetBytes) / kMiB),
            blas.blases, blas.geometries, blas.alphaTestedGeometries, blas.instances, blas.triangles,
            static_cast<double>(blas.resultBytes) / kMiB, static_cast<double>(blas.resultAllocatedBytes) / kMiB,
            static_cast<double>(blas.compactedBytes) / kMiB, static_cast<double>(blas.compactedAllocatedBytes) / kMiB,
            static_cast<double>(blas.scratchBufferBytes) / kMiB, static_cast<double>(blas.scratchTotalBytes) / kMiB,
            static_cast<double>(blas.scratchLargestBytes) / kMiB, blas.scratchBatches, blas.tableBytes,
            blas.gpuBuildMs, blas.gpuCompactMs, blas.cpuMs, blas.prebuildMs, blas.createMs, blas.recordMs, blas.waitMs, blas.totalMs);
    }
    if (stats.blas.built)
    {
        // 동적 메시 프록시(큐브)의 BLAS (M9-5, 결정 0064). 씬 BLAS와 같은 옵션·같은 자리(로드 때, 그래프 밖, GPU 완료 대기)에서 만든다.
        // 실패하면 동적 인스턴스 없이 씬만 TLAS에 넣는다.
        RayTracingGeometry::Context rtContext;
        rtContext.device = m_device->Native();
        rtContext.allocator = m_allocator.get();
        rtContext.queue = m_directQueue.get();
        rtContext.releaseQueue = m_releaseQueue.get();
        rtContext.bindlessHeap = m_bindlessHeap.get();
        BlasBuildStats cube;
        if (m_rtDynamic.Build(rtContext, uploadOptions.rayTracing, cube))
        {
            Log::Info("Dynamic BLAS (cube, compaction {}): {} triangles, compacted {} bytes (result {}), scratch {} bytes; GPU build {:.3f} ms, "
                "GPU compact {:.3f} ms, CPU {:.2f} ms, wait {:.2f} ms, total {:.2f} ms",
                uploadOptions.rayTracing.compaction ? "on" : "off", cube.triangles, cube.compactedBytes, cube.resultBytes, cube.scratchBufferBytes,
                cube.gpuBuildMs, cube.gpuCompactMs, cube.cpuMs, cube.waitMs, cube.totalMs);
        }
        else
        {
            Log::Warning("Ray tracing: the dynamic cube BLAS failed; dynamic proxies stay out of the TLAS");
            m_rtDynamic.ReleaseTo(*m_releaseQueue, *m_bindlessHeap);
        }
    }
    m_allocator->LogMemoryStats("after scene load");
    LogDescriptorStats("after scene load");
    return true;
}

void Renderer::UnloadScene()
{
    THREAD_CHECK(m_owner, "Renderer::UnloadScene");
    // 동적 BLAS도 씬과 같이 놓는다 (M9-5). TLAS가 그 주소를 들고 있으므로 TLAS와 같은 때.
    m_rtDynamic.ReleaseTo(*m_releaseQueue, *m_bindlessHeap);
    // 스킨드 BLAS도 같다 (M10-3). 다음 씬의 첫 RT 프레임이 배치를 다시 정하고 빌드한다.
    m_skinnedBlas.Release();
    if (m_scene)
    {
        m_scene->ReleaseTo(*m_releaseQueue, *m_bindlessHeap);
        m_scene.reset();
        // 디퍼드 경로의 transient(G-buffer 셋, HDR, 깊이 SRV 포함 캐시와 약 42 MiB 힙)도 놓는다 (M5-1, 결정 0034). 씬이 없으면 큐브
        // 포워드 경로라 깊이 하나만 쓰는데, 힙은 줄이지 않고(0028) 캐시는 60번 할당 뒤에야 놓이므로 씬 재로드 검사의 "내린 채"
        // 상태가 처음(씬을 올리기 전)과 달라진다. 지연 삭제 큐로 넘기므로 GPU가 아직 쓰는 중이어도 된다. 다음 프레임 그래프가
        // 필요한 크기로 다시 만든다.
    }
    // 옛 씬이 없어도 비운다 (M6-2): 첫 로드 앞 큐브 단계의 깊이 transient가 캐시에 남으면, transient를 쓰지 않는 그래프
    // (RT 디버그 보기)에서 첫 주기만 할당이 하나 많아 씬 재로드 검사가 "differs"가 된다.
    m_transientAllocator.Trim();
    // TAA history 쌍도 놓는다 (M5-4, 결정 0040). 다음 씬의 첫 TAA 프레임이 다시 만든다 (history 없음).
    m_history.Release();
    // 반사 디노이즈 history도 놓는다 (M6-5, 결정 0047). 재로드 검사의 "내린 채" 상태가 처음과 같아야 한다.
    m_denoiseHistory.Release();
    // TLAS도 놓는다 (M6-2, 결정 0043): 옛 BLAS 주소를 들고 있다. 다음 씬의 첫 RT 프레임이 다시 만들고 빌드한다.
    if (m_rtScene)
    {
        m_rtScene->Release();
    }
    m_tlasState = {};
    ++m_rtStructureVersion;
    m_rtMissingBlasLogged = false;
}
