// Renderer의 생성과 종료: device·큐·할당기·힙·swapchain·PSO 만들기, 프레임 리소스, UI 텍스처, Shutdown (결정 0048).
// 다른 책임은 Renderer*.cpp에 나뉘어 있다. 나눈 원칙과 파일 목록은 Renderer.h 위의 주석과 결정 0048.

#include "Renderer/Renderer.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/PixEvents.h"
#include "Renderer/RendererInternal.h"
#include "Renderer/UiDrawSnapshot.h"

#include <imgui.h>

#include <algorithm>
#include <memory>

using RendererInternal::LogRtReflectionSettings;

Renderer::~Renderer()
{
    Shutdown();
}

bool Renderer::Initialize(const RendererDesc& desc)
{
    // Initialize를 부른 스레드가 렌더 쪽 소유자다. 지연 삭제 큐와 bindless 힙도 Initialize에서 같은 스레드에 묶인다.
    m_owner.Bind();
    m_graph.BindOwnerThread(&ThreadCheck::ReportViolation);
    m_loadGraph.BindOwnerThread(&ThreadCheck::ReportViolation);
    m_hwnd = desc.hwnd;
    m_vsync = desc.vsync;
    m_features = desc.features;
    // 맞지 않는 조합을 고친다 (TAA는 모션 벡터를 읽는다 등). App이 이미 맞춰 넘기지만 다른 호출자를 위해 여기서도 맞춘다.
    NormalizeRenderFeatures(m_features);
    m_graph.SetSplitBarriers(m_features.splitBarriers);
    m_rtTest = desc.tlasTest;
    m_skinningOptions = desc.skinning;
    m_framesInFlight = std::clamp(desc.framesInFlight, 1u, kMaxFramesInFlight);

    m_device = std::make_unique<RHI::Device>();
    if (!m_device->Initialize({ desc.enableDebugLayer, desc.enableGpuBasedValidation }))
    {
        return false;
    }

    m_directQueue = std::make_unique<RHI::CommandQueue>();
    if (!m_directQueue->Initialize(m_device->Native(), D3D12_COMMAND_LIST_TYPE_DIRECT, L"DirectQueue"))
    {
        return false;
    }

    // GPU 메모리 (결정 0014)와 지연 삭제 큐 (결정 0015).
    m_allocator = std::make_unique<RHI::GpuAllocator>();
    if (!m_allocator->Initialize(m_device->Native(), m_device->Adapter(), desc.allocationMode))
    {
        return false;
    }
    m_allocator->LogCapabilities();
    m_releaseQueue = std::make_unique<RHI::DeferredReleaseQueue>();
    m_releaseQueue->Initialize(*m_directQueue);

    // bindless 힙 (결정 0017, 0018). 해제 함수를 지연 삭제 큐에 등록한다.
    if (!m_device->CheckBindlessSupport())
    {
        return false;
    }
    m_bindlessHeap = std::make_unique<RHI::DescriptorHeap>();
    if (!m_bindlessHeap->Initialize(m_device->Native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, desc.bindlessHeapCapacity, true,
        L"BindlessHeap", *m_releaseQueue))
    {
        return false;
    }

    // transient 뷰 힙 (결정 0029). CPU 전용 RTV/DSV 힙. 해제는 bindless와 같이 지연 삭제 큐를 거친다.
    m_rtvHeap = std::make_unique<RHI::DescriptorHeap>();
    m_dsvHeap = std::make_unique<RHI::DescriptorHeap>();
    if (!m_rtvHeap->Initialize(m_device->Native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kTransientRtvCapacity, false, L"TransientRtvHeap",
            *m_releaseQueue)
        || !m_dsvHeap->Initialize(m_device->Native(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kTransientDsvCapacity, false, L"TransientDsvHeap",
            *m_releaseQueue))
    {
        return false;
    }
    // TAA history 쌍 (M5-4, 결정 0040). 첫 TAA 프레임에 만든다.
    m_history.Initialize(m_device->Native(), *m_allocator, *m_releaseQueue, *m_bindlessHeap, *m_rtvHeap);
    // RT 반사 디노이즈 history (M6-5, 결정 0047). 첫 디노이즈 프레임에 만든다.
    m_denoiseHistory.Initialize(m_device->Native(), *m_allocator, *m_releaseQueue, *m_bindlessHeap);
    // transient 메모리 (결정 0028). 힙은 첫 프레임 그래프가 필요한 크기로 만든다.
    m_transientBackend = std::make_unique<TransientBackend>();
    m_transientBackend->Initialize(m_device->Native(), *m_allocator, *m_releaseQueue, *m_bindlessHeap, *m_rtvHeap, *m_dsvHeap);
    m_transientAllocator.Initialize(*m_transientBackend,
        desc.graphAliasing ? RG::PlacementPolicy::SizeDescending : RG::PlacementPolicy::NoAliasing);
    Log::Info("Render graph transients: aliasing {} (placement {}), resource heap tier {}, synthetic graph {}, split barriers {}",
        desc.graphAliasing ? "on" : "off", RG::PlacementPolicyName(m_transientAllocator.Policy()),
        static_cast<int>(m_allocator->ResourceHeapTier()), desc.graphSynthetic ? "on" : "off", m_features.splitBarriers ? "on" : "off");

    if (!desc.graphDotPath.empty())
    {
        // 앞 프레임들은 캐시가 비어 활성화 aliasing 배리어가 더 있다. 평소 모양을 쓰려고 kGraphDotFrame까지 기다린다.
        m_frameGraphDot = desc.graphDotPath;
        m_frameGraphDot += L"_frame.dot";
        m_loadGraphDot = desc.graphDotPath;
        m_loadGraphDot += L"_load.dot";
    }

    m_releaseTestInterval = desc.releaseTestInterval;
    m_releaseTestUnsafe = desc.releaseTestInterval != 0 && desc.releaseTestUnsafe;
    if (m_releaseTestInterval != 0)
    {
        m_releaseTestIndexFence.assign(m_bindlessHeap->Capacity(), 0);
        Log::Info("Deferred release test: every {} frames, buffers of 4 KiB and 256 KiB written by a copy in the same frame, "
            "each with a bindless SRV{}",
            m_releaseTestInterval,
            m_releaseTestUnsafe ? ", UNSAFE: also retiring right after submit with the just-signaled value" : "");
    }

    // query와 readback은 fif 상한만큼 한 번 만들어 두고 fif를 바꿔도 다시 만들지 않는다.
    m_gpuTimer = std::make_unique<RHI::GpuTimer>();
    if (!m_gpuTimer->Initialize(m_device->Native(), m_directQueue->Native()))
    {
        return false;
    }

    // 업로드 링은 fif와 무관하게 하나다. fif를 바꿀 때는 Flush 뒤 처음부터 다시 쓴다 (ReleaseFrameResources).
    m_uploadRing = std::make_unique<RHI::UploadRing>();
    if (!m_uploadRing->Initialize(*m_allocator, *m_directQueue, desc.uploadRingBytes, L"UploadRing"))
    {
        return false;
    }
    // 오브젝트 배열은 링 안의 어디에나 놓이므로 링 전체를 덮는 SRV 하나를 두고 오프셋으로 가리킨다 (결정 0018).
    m_uploadRingSrv = m_bindlessHeap->CreateRawBufferSrv(m_uploadRing->Resource(), 0, m_uploadRing->Capacity());

    if (!CreateFrameResources(desc.width, desc.height))
    {
        return false;
    }

    if (!CreateSceneResources())
    {
        return false;
    }

    if (desc.graphSynthetic)
    {
        m_synthetic = std::make_unique<SyntheticGraph>();
        if (!m_synthetic->Initialize(m_device->Native(), *m_allocator))
        {
            return false;
        }
    }

    if (desc.enableUi)
    {
        // 정점/인덱스 버퍼를 fif 상한만큼 돌려 쓰면 어떤 fif에서도 다시 쓸 때 GPU가 끝나 있다.
        m_uiPass = std::make_unique<ImGuiPass>();
        if (!m_uiPass->Initialize(m_device->Native(), m_directQueue->Native(), RHI::SwapChain::kBufferFormat, kMaxFramesInFlight,
            desc.imguiSharedHeap ? m_bindlessHeap.get() : nullptr))
        {
            return false;
        }
    }

    m_allocator->LogMemoryStats("after initialization");
    LogDescriptorStats("after initialization");
    Log::Info("Renderer initialized (vsync {})", m_vsync ? "on" : "off");
    Log::Info("Frames in flight: {}", m_framesInFlight);
    return true;
}

void Renderer::BindOwnerThread()
{
    m_owner.Bind();
    m_graph.BindOwnerThread(&ThreadCheck::ReportViolation);
    m_loadGraph.BindOwnerThread(&ThreadCheck::ReportViolation);
    if (m_rtvHeap)
    {
        m_rtvHeap->BindOwnerThread();
        m_dsvHeap->BindOwnerThread();
    }
    if (m_releaseQueue)
    {
        m_releaseQueue->BindOwnerThread();
    }
    if (m_bindlessHeap)
    {
        m_bindlessHeap->BindOwnerThread();
    }
}

bool Renderer::CreateFrameResources(uint32_t width, uint32_t height)
{
    m_context = std::make_unique<RHI::CommandContext>();
    if (!m_context->Initialize(m_device->Native(), D3D12_COMMAND_LIST_TYPE_DIRECT, L"Frame", m_framesInFlight))
    {
        return false;
    }

    // DXGI 큐 깊이를 fif와 같게 둔다. fif가 지연을 정하는 유일한 변수가 되게 한다 (결정 0004).
    m_swapChain = std::make_unique<RHI::SwapChain>();
    if (!m_swapChain->Initialize(*m_device, *m_directQueue, m_hwnd, width, height, m_framesInFlight))
    {
        return false;
    }

    m_slotFenceValues.fill(0);
    m_frameBegun = false;
    m_stats = {};
    ++m_swapChainGeneration;
    return true;
}

bool Renderer::CreateSceneResources()
{
    m_meshPass = std::make_unique<MeshPass>();
    if (!m_meshPass->Initialize(m_device->Native(), RHI::SwapChain::kRtvFormat, kDepthFormat))
    {
        return false;
    }
    m_mipGenPass = std::make_unique<MipGenPass>();
    if (!m_mipGenPass->Initialize(m_device->Native()))
    {
        return false;
    }
    // RT 섀도우는 inline RayQuery가 있어야 한다 (M6-3). 없으면 CSM으로 바꾼다.
    if (UsesRayTracedShadows(m_features) && !m_device->IsRayQuerySupported())
    {
        Log::Warning("RT shadows need DXR tier 1.1 (inline RayQuery); using cascaded shadow maps");
        m_features.shadows.method = ShadowMethod::Cascaded;
    }
    if (UsesRayTracedReflections(m_features) && !m_device->IsRayQuerySupported())
    {
        Log::Warning("RT reflections need DXR tier 1.1 (inline RayQuery); reflections are off");
        m_features.reflections.method = ReflectionMethod::Off;
    }
    // 디퍼드 경로 PSO (M5-1). 큐브 장면에서도 만든다 (실행 중 씬을 올리면 바로 쓴다).
    m_deferred = std::make_unique<DeferredPasses>();
    if (!m_deferred->Initialize(m_device->Native(), m_meshPass->RootSignature(), m_features, RHI::SwapChain::kRtvFormat, kDepthFormat))
    {
        return false;
    }
    Log::Info("Render features: scene path {}, G-buffer layout {} ({} B/px + depth 4 B/px, {:.2f} MiB at 1920x1080 without depth), "
        "HDR {}, lighting pass {}, debug view {}", RenderPathName(m_features.renderPath), GBufferLayoutName(m_features.gbufferLayout),
        m_deferred->GBufferBytesPerPixel(), static_cast<double>(m_deferred->GBufferBytesPerPixel() * 1920ull * 1080ull) / (1024.0 * 1024.0),
        HdrFormatName(m_features.hdrFormat), LightingPassTypeName(m_features.lightingPass), DebugViewName(m_features.debugView));
    // 스킨드 프록시 (M10-2, 결정 0070). 큐브 장면에서도 만든다 (스킨드 메시는 씬과 따로 올린다).
    m_skinning = std::make_unique<GpuSkinning>();
    if (!m_skinning->Initialize(m_device->Native(), *m_allocator, *m_bindlessHeap, m_skinningOptions))
    {
        return false;
    }
    // 스킨드 BLAS (M10-3, 결정 0074). 버퍼는 스킨드 프록시가 TLAS에 처음 들어가는 프레임에 만든다.
    SkinnedBlas::Context skinnedBlasContext;
    skinnedBlasContext.device = m_device->Native();
    skinnedBlasContext.allocator = m_allocator.get();
    skinnedBlasContext.releaseQueue = m_releaseQueue.get();
    m_skinnedBlas.Initialize(skinnedBlasContext);
    m_temporal = std::make_unique<TemporalPasses>();
    if (!m_temporal->Initialize(m_device->Native(), m_deferred->HdrFormat(), RHI::SwapChain::kRtvFormat))
    {
        return false;
    }
    if (m_features.taa.enabled)
    {
        const TaaSettings& taa = m_features.taa;
        Log::Info("TAA: on, motion vectors {}, jitter Halton(2,3) x {}, clamp {}, history filter {}, blend {:.3f}, dilate {}, history format {}",
            MotionVectorModeName(m_features.motionVectors), taa.jitterSamples, TaaClampName(taa.clamp), TaaHistoryFilterName(taa.historyFilter),
            taa.blend, taa.dilate ? "on" : "off", HdrFormatName(m_features.hdrFormat));
    }
    else
    {
        Log::Info("TAA: off, motion vectors {}", MotionVectorModeName(m_features.motionVectors));
    }
    if (m_features.shadows.enabled)
    {
        const ShadowSettings& shadows = m_features.shadows;
        Log::Info("Shadows: {} cascades x {}x{} D32 ({:.2f} MiB), filter {}, distance {:.1f} m, split lambda {:.2f}, stabilize {}, "
            "slope bias {:.2f}, normal offset {:.2f} texels, scene depth {}", shadows.cascadeCount, shadows.mapSize, shadows.mapSize,
            static_cast<double>(shadows.cascadeCount) * shadows.mapSize * shadows.mapSize * 4.0 / (1024.0 * 1024.0),
            ShadowFilterName(shadows.filter), shadows.distance, shadows.splitLambda, shadows.stabilize ? "on" : "off",
            shadows.slopeBias, shadows.normalOffsetTexels, DepthModeName(m_features.depthMode));
    }
    else
    {
        Log::Info("Shadows: off");
    }
    if (UsesRayTracedShadows(m_features))
    {
        const RtShadowSettings& rt = m_features.shadows.rt;
        Log::Info("RT shadows: on (pass {}, alpha test {}, cull {}, cone {:.3f} deg, normal offset {:.2f} px). Frames without a TLAS "
            "use the cascaded shadow maps above", RtShadowPassName(rt.pass), rt.alphaTest ? "on" : "off", RtShadowCullName(rt.cull),
            rt.coneAngleDegrees, rt.normalOffsetPixels);
    }
    if (UsesRayTracedReflections(m_features))
    {
        LogRtReflectionSettings(m_features);
    }

    // 레이트레이싱 (M6-2, 결정 0043, 0044). inline RayQuery(DXR Tier 1.1)를 지원할 때만 TLAS와 RT 패스를 만든다.
    if (m_device->IsRayQuerySupported())
    {
        m_rtScene = std::make_unique<RayTracingScene>();
        m_rtScene->Initialize({ m_device->Native(), m_allocator.get(), m_releaseQueue.get(), m_bindlessHeap.get() });
        m_rtPasses = std::make_unique<RayTracingPasses>();
        if (!m_rtPasses->Initialize(m_device->Native(), RHI::SwapChain::kRtvFormat))
        {
            return false;
        }
        m_denoise = std::make_unique<DenoisePasses>();
        if (!m_denoise->Initialize(m_device->Native()))
        {
            return false;
        }
        const RayTracingSettings& rt = m_features.rayTracing;
        Log::Info("Ray tracing: TLAS {}, update {}, rebuild interval {}, test instances {}, test motion {:.2f} m, "
            "skinned BLAS {} (interval {}, {})",
            rt.tlas ? "on" : "off", RayTracing::TlasUpdateModeName(rt.update), rt.rebuildInterval, m_rtTest.instances, m_rtTest.motion,
            RayTracing::DeformingBlasUpdateName(rt.skinnedBlas.update), rt.skinnedBlas.rebuildInterval,
            RayTracing::BlasBuildPreferenceName(rt.skinnedBlas.preference));
    }
    else if (m_features.rayTracing.tlas)
    {
        Log::Warning("Ray tracing: --rt-tlas needs DXR tier 1.1 (inline RayQuery); TLAS is off");
    }

    // 큐브를 DEFAULT 힙으로 올린다. 프레임 0도 슬롯 0을 쓰므로, 슬롯 0의 펜스 값을 이 업로드로 두면
    // 프레임 0이 슬롯 0을 다시 쓰기 전에 복사 완료를 기다린다. 같은 큐라 그리기는 복사 뒤에 실행된다.
    const int64_t start = Clock::Now();
    m_cubeMesh = std::make_unique<GpuMesh>();
    ID3D12GraphicsCommandList* list = m_context->Begin(0);
    bool uploaded = false;
    {
        PIX_GPU_SCOPE(list, RHI::PixColor::Upload, "Upload cube mesh");
        uploaded = m_cubeMesh->Upload(*m_allocator, list, *m_uploadRing, CreateCubeMesh(0.5f), L"CubeMesh");
    }
    m_context->End();
    if (!uploaded)
    {
        return false;
    }
    const uint64_t uploadBytes = m_uploadRing->PendingBytes();
    m_directQueue->Execute(list);
    const uint64_t fenceValue = m_directQueue->Signal();
    m_uploadRing->Commit(fenceValue);
    m_releaseQueue->Commit(fenceValue, m_frameIndex);
    m_slotFenceValues[0] = fenceValue;
    // 초기 업로드는 프레임 통계에서 뺀다.
    m_uploadRing->ResetStats();
    Log::Info("Cube mesh: {} indices, {} bytes uploaded through the ring ({} bytes with alignment), recorded in {:.2f} ms",
        m_cubeMesh->IndexCount(), m_cubeMesh->UploadedBytes(), uploadBytes, Clock::ToMilliseconds(Clock::Now() - start));
    return true;
}

void Renderer::ReleaseFrameResources()
{
    // 모든 슬롯의 GPU 작업이 끝나야 할당기와 back buffer를 놓을 수 있다.
    // 마지막 Signal 값까지 기다리면 모든 슬롯의 펜스 값을 넘으므로 Flush 한 번으로 충분하다.
    m_directQueue->Flush();
    // 슬롯 번호(frameIndex % fif)가 바뀌기 전에 남은 GPU 결과를 모두 읽는다.
    CollectAllGpuResults();
    // GPU가 링의 모든 영역을 다 읽었다. 처음부터 다시 쓴다.
    if (m_uploadRing)
    {
        m_uploadRing->Retire(m_directQueue->CompletedValue());
        m_uploadRing->Reset();
    }
    // 지연 삭제 큐도 비운다. 펜스 값은 큐 하나의 시간축이라 슬롯 번호가 바뀌어도 상관없지만,
    // fif 구간마다 통계를 끊고 종료 때 남은 것이 없게 하려고 여기서 모두 파괴한다 (결정 0015).
    if (m_releaseQueue)
    {
        m_releaseQueue->ReleaseAllAfterFlush();
    }
    m_swapChain.reset();
    m_context.reset();
}

void Renderer::UpdateUiTextures(ImVector<ImTextureData*>* textures)
{
    THREAD_CHECK(m_owner, "Renderer::UpdateUiTextures");
    if (m_uiPass && textures != nullptr)
    {
        m_uiPass->NewFrame();
        m_uiPass->UpdateTextures(*textures);
    }
}

RendererShutdownResult Renderer::Shutdown()
{
    RendererShutdownResult result;
    if (m_directQueue)
    {
        THREAD_CHECK(m_owner, "Renderer::Shutdown");
        LogFifStats();
        LogUploadRingStats();
        LogGraphStats();
        LogRayTracingStats();
        m_stats = {};
        m_graphStats = {};
        if (m_allocator)
        {
            m_allocator->LogMemoryStats("before shutdown");
        }
        LogTransientStats("before shutdown");
        // transient 힙과 캐시, 합성 그래프의 sink 버퍼도 지연 삭제 큐로 넘긴다 (아래 Flush 뒤 파괴된다).
        m_transientAllocator.Trim();
        if (m_synthetic)
        {
            m_synthetic->Release(*m_releaseQueue);
        }
        // 모든 슬롯의 GPU 작업을 기다린 뒤 해제한다. 남은 GPU 결과도 여기서 읽는다. 지연 삭제 큐도 여기서 비운다.
        ReleaseFrameResources();
        // bindless 인덱스를 모두 놓는다. ImGui 백엔드도 정리하면서 텍스처 SRV 인덱스를 놓는다 (공유 힙일 때).
        // GPU는 위 Flush로 끝났으므로 큐를 한 번 더 비워 할당기로 돌려준다. 남은 인덱스가 있으면 누수다.
        UnloadScene();
        LogSkinnedBlasStats();
        if (m_skinning)
        {
            LogSkinningStats();
            m_skinning->ReleaseAll(*m_releaseQueue, *m_bindlessHeap);
        }
        // 프록시는 게임 쪽이 종료 전에 파괴 명령으로 놓아야 한다. 남아 있으면 게임 쪽 누수다.
        const SceneProxyTable::Stats& proxyStats = m_proxies.GetStats();
        Log::Info("Scene proxies: created {}, updated {}, destroyed {}, invalid ops {}, live at shutdown {}",
            proxyStats.creates, proxyStats.updates, proxyStats.destroys, proxyStats.invalidOps, m_proxies.Count());
        if (m_proxies.Count() != 0 || proxyStats.invalidOps != 0)
        {
            Log::Warning("Scene proxies: {} still alive at shutdown, {} invalid operations", m_proxies.Count(), proxyStats.invalidOps);
        }
        m_proxies.Clear();
        if (m_bindlessHeap)
        {
            m_bindlessHeap->Release(m_uploadRingSrv);
            m_uploadRingSrv = RHI::DescriptorHeap::kInvalidIndex;
        }
        m_uiPass.reset();
        if (m_releaseQueue)
        {
            m_releaseQueue->ReleaseAllAfterFlush();
        }
        LogReleaseStats("shutdown");
        LogDescriptorStats("shutdown");
        if (m_bindlessHeap && m_bindlessHeap->GetStats().allocator.live != 0)
        {
            Log::Warning("Bindless heap: {} descriptors still allocated at shutdown", m_bindlessHeap->GetStats().allocator.live);
        }
        if (m_rtvHeap)
        {
            m_rtvHeap->LogStats("shutdown");
            m_dsvHeap->LogStats("shutdown");
            if (m_rtvHeap->GetStats().allocator.live != 0 || m_dsvHeap->GetStats().allocator.live != 0)
            {
                Log::Warning("Transient view heaps: RTV {} and DSV {} descriptors still allocated at shutdown",
                    m_rtvHeap->GetStats().allocator.live, m_dsvHeap->GetStats().allocator.live);
            }
        }
        if (m_transientBackend && m_transientBackend->LiveResources() != 0)
        {
            Log::Warning("Render graph transients: {} resources still alive at shutdown", m_transientBackend->LiveResources());
        }
        if (m_gpuTimer)
        {
            LogCalibrationStats();
        }
        if (m_frameIndexMismatches != 0)
        {
            Log::Warning("Frame index mismatches between the game and render side: {}", m_frameIndexMismatches);
        }
        result.done = true;
    }
    // ImGui 백엔드의 버퍼와 텍스처도 위 Flush로 GPU가 다 썼다.
    m_uiPass.reset();
    m_cubeMesh.reset();
    m_skinning.reset();
    m_mipGenPass.reset();
    m_temporal.reset();
    m_denoise.reset();
    m_rtPasses.reset();
    m_rtScene.reset();
    m_deferred.reset();
    m_meshPass.reset();
    m_synthetic.reset();
    m_transientBackend.reset();
    m_swapChain.reset();
    m_context.reset();
    m_uploadRing.reset();
    m_gpuTimer.reset();
    // 위 리소스를 모두 놓은 뒤라 큐는 비어 있다. 할당기는 자기 할당이 모두 해제된 뒤에 놓는다.
    // bindless 힙은 큐가 해제 함수를 부를 수 있는 동안 살아 있어야 하므로 큐 다음에 놓는다.
    m_releaseQueue.reset();
    m_bindlessHeap.reset();
    m_rtvHeap.reset();
    m_dsvHeap.reset();
    m_allocator.reset();
    m_directQueue.reset();
    const bool wasInitialized = m_device != nullptr;
    m_device.reset();
    if (wasInitialized)
    {
        result.validation = RHI::DebugLayer::GetSummary();
        result.releaseTotal = m_releaseStatsTotal;
    }
    m_graph.Reset();
    m_graph.UnbindOwnerThread();
    m_loadGraph.Reset();
    m_loadGraph.UnbindOwnerThread();
    m_owner.Unbind();
    return result;
}
