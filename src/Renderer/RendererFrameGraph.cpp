// Renderer의 프레임 그래프 기록: 이 프레임의 패스 선언·컴파일·실행(RecordFrameGraph)과 패스마다 Tracy·PIX·GPU timer 구간
// (GraphPassScopes, LoadPassScopes) (결정 0048). 디퍼드 경로의 패스 선언은 RendererDeferred.cpp, TLAS 패스는 RendererRayTracing.cpp.

#include "Renderer/Renderer.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/Text.h"
#include "RHI/PixEvents.h"
#include "RenderGraph/RenderGraphDot.h"
#include "Renderer/RendererInternal.h"

#include <imgui.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using RendererInternal::kReleaseTestCopyBytes;

namespace
{
    // 선형 색. RTV가 _SRGB이므로 출력 픽셀은 sRGB로 인코딩된 값(약 89, 124, 170)이 된다.
    constexpr float kClearColor[4] = { 0.10f, 0.20f, 0.40f, 1.0f };

    // 그래프 패스 이름을 프로그램 수명의 null 종료 문자열로 바꾼다. GPU timer 구간 이름은 복사하지 않고 포인터로 남아
    // fif 프레임 뒤(그리고 종료 뒤 측정 CSV)에 읽히므로 그래프 아레나의 이름(프레임마다 Reset)을 넘길 수 없다.
    // Tracy와 PIX도 null 종료 문자열이 필요하다. 패스 이름은 몇 개뿐이라 선형 탐색이면 된다. 렌더 쪽 소유 스레드에서만 부른다.
    const char* InternPassName(std::string_view name)
    {
        static std::vector<std::unique_ptr<std::string>> names;
        for (const std::unique_ptr<std::string>& entry : names)
        {
            if (*entry == name)
            {
                return entry->c_str();
            }
        }
        names.push_back(std::make_unique<std::string>(name));
        return names.back()->c_str();
    }

#if defined(MYENGINE_PIX)
    UINT32 PassColor(std::string_view name)
    {
        if (name == "Clear")
        {
            return RHI::PixColor::Clear;
        }
        if (name == "Mesh" || name == "GBuffer")
        {
            return RHI::PixColor::Mesh;
        }
        if (name == "UI")
        {
            return RHI::PixColor::Ui;
        }
        if (name == "Capture" || name == "ReleaseTest")
        {
            return RHI::PixColor::Upload;
        }
        return RHI::PixColor::Frame;
    }
#endif
}

RHI::GpuResource Renderer::RecordFrameGraph(ID3D12GraphicsCommandList* list, const FrameGraphInputs& in, FrameTiming& timing,
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT& captureFootprint)
{
    // 선언. 그래프는 앞 프레임의 Execute 뒤에 Reset되어 비어 있다.
    const int64_t declareStart = Clock::Now();
    RHI::GpuResource captureReadback;
    {
        PROFILE_SCOPE("Graph declare");
        RG::TextureDesc backDesc;
        backDesc.width = in.width;
        backDesc.height = in.height;
        backDesc.format = RHI::SwapChain::kBufferFormat;
        const RG::ResourceHandle back = m_graph.ImportTexture("BackBuffer", in.backBuffer, backDesc,
            RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        // 깊이는 transient다 (M4-3). 첫 사용(Clear)이 DEPTH_WRITE라 그 상태로 만들어지고, 그래프 경계에서도 그 상태다 (결정 0028).
        // 메모리와 DSV는 Compile이 붙인다. 셰이더에서 읽지 않으므로 DENY_SHADER_RESOURCE로 만든다.
        RG::TextureDesc depthDesc;
        depthDesc.width = in.width;
        depthDesc.height = in.height;
        depthDesc.format = kDepthFormat;
        // reversed-Z (0005 측정용)는 디퍼드 + 그림자 켬에서만: clear 0.
        depthDesc.clear = RG::ClearValue::Depth(in.deferred && m_deferred->ReversedZ() ? 0.0f : kClearDepth);
        const RG::ResourceHandle depth = m_graph.CreateTexture("Depth", depthDesc);

        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = in.rtv;
        [[maybe_unused]] const uint32_t backBufferIndex = in.backBufferIndex;
        // 디퍼드 경로는 back buffer를 clear하지 않는다 (Tonemap이 모든 픽셀을 쓴다). 깊이와 G-buffer는 GBuffer 패스가 clear한다.
        if (!in.deferred)
        {
            m_graph.AddPass("Clear", RG::PassType::Raster)
                .Write(back, RG::Access::RenderTarget)
                .Write(depth, RG::Access::DepthWrite)
                .Execute([this, rtv, depth, backBufferIndex](ID3D12GraphicsCommandList* commandList)
                {
                    PIX_GPU_SCOPE(commandList, RHI::PixColor::Clear, "Clear back buffer %u and depth", backBufferIndex);
                    commandList->ClearRenderTargetView(rtv, kClearColor, 0, nullptr);
                    commandList->ClearDepthStencilView(m_graph.Dsv(depth), D3D12_CLEAR_FLAG_DEPTH, kClearDepth, 0, 0, nullptr);
                });
        }

        // 지연 삭제 시험 (결정 0015). 버퍼는 COMMON에서 복사 대상으로 암묵 승격하고 실행이 끝나면 COMMON으로 돌아간다.
        // 그래프는 COMMON 버퍼의 승격과 decay에 배리어를 넣지 않는다 (0027). 출력이 그래프 밖이라 NeverCull이다.
        if (m_releaseTestInterval != 0 && m_frameIndex % m_releaseTestInterval == 0)
        {
            const ReleaseTestCopy copy = PrepareReleaseTest();
            RG::BufferDesc bufferDesc;
            bufferDesc.size = copy.size;
            const RG::ResourceHandle buffer = m_graph.ImportBuffer("ReleaseTestBuffer", copy.buffer, bufferDesc);
            m_graph.AddPass("ReleaseTest", RG::PassType::Copy, RG::PassFlags::NeverCull)
                .Write(buffer, RG::Access::CopyDst)
                .Execute([copy](ID3D12GraphicsCommandList* commandList)
                {
                    PIX_GPU_SCOPE(commandList, RHI::PixColor::Upload, "Deferred release test");
                    commandList->CopyBufferRegion(copy.buffer, copy.size - kReleaseTestCopyBytes, copy.source, copy.sourceOffset,
                        kReleaseTestCopyBytes);
                });
        }

        // 씬 텍스처와 메시 버퍼(로드 뒤 PIXEL_SHADER_RESOURCE 등 고정 상태), 업로드 링(GENERIC_READ)은 선언하지 않는다 (0027).
        const uint32_t width = in.width;
        const uint32_t height = in.height;
        const bool drawScene = in.drawScene;
        const MeshDrawMode drawMode = in.drawMode;
        [[maybe_unused]] const uint32_t objectCount = in.objectCount;
        const D3D12_GPU_VIRTUAL_ADDRESS frameConstants = in.frameConstants;
        const MeshPass::ObjectBuffer objectBuffer = in.objectBuffer;
        const MeshPass::ObjectBuffer dynamicObjectBuffer = in.dynamicObjectBuffer;
        // TLAS 빌드·refit (M6-2, 결정 0044). 래스터 패스보다 앞에 둔다. 읽는 패스가 없어도 남는다 (import한 TLAS에 쓴다).
        // 스킨드 프록시 (M10-2, M10-3): 스키닝 패스를 TLAS 앞에 넣는다. TLAS에 들어가면 스킨드 BLAS 빌드가 지금 풀을 읽고 TlasBuild가
        // 그 BLAS를 읽는다 (Skinning → SkinnedBlasBuild → TlasBuild). 래스터 패스들도 같은 풀을 읽는다 (DeclareDeferredPasses).
        const GpuSkinning::FrameResources skinned =
            in.deferred && in.skinnedObjectBuffer.count > 0 ? m_skinning->Declare(m_graph) : GpuSkinning::FrameResources{};
        const RG::ResourceHandle skinnedBlas = in.tlasSkinned ? m_skinnedBlas.Declare(m_graph, skinned.current) : RG::ResourceHandle{};
        const RG::ResourceHandle tlas = DeclareTlasPass(in, skinnedBlas);
        if (in.deferred)
        {
            DeclareDeferredPasses(in, back, depth, tlas, skinned);
        }
        else
        {
            m_graph.AddPass("Mesh", RG::PassType::Raster)
                .Write(back, RG::Access::RenderTarget)
                .Write(depth, RG::Access::DepthWrite)
                .Execute([this, rtv, depth, width, height, drawScene, drawMode, objectCount, frameConstants, objectBuffer, dynamicObjectBuffer](
                    ID3D12GraphicsCommandList* commandList)
                {
                    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_graph.Dsv(depth);
                    PIX_GPU_SCOPE(commandList, RHI::PixColor::Mesh, "Mesh pass (%u objects, %s)", objectCount,
                        drawScene ? "scene" : drawMode == MeshDrawMode::Instanced ? "instanced" : "draw per object");
                    const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
                    const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
                    commandList->RSSetViewports(1, &viewport);
                    commandList->RSSetScissorRects(1, &scissor);
                    commandList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
                    if (drawScene)
                    {
                        m_meshPass->RecordScene(commandList, frameConstants, objectBuffer, m_proxies.SceneSlots(), *m_scene);
                        // 씬과 같이 그리는 동적 메시 프록시 (M9-1, 결정 0050). 없으면 기록하지 않는다.
                        m_meshPass->Record(commandList, frameConstants, dynamicObjectBuffer, drawMode, *m_cubeMesh);
                    }
                    else
                    {
                        m_meshPass->Record(commandList, frameConstants, objectBuffer, drawMode, *m_cubeMesh);
                    }
                });
        }

        // 측정용 합성 그래프 (--graph-synthetic): back buffer와 깊이를 건드리지 않는 M5 모양의 transient와 패스.
        if (m_synthetic)
        {
            m_synthetic->Declare(m_graph, in.width, in.height);
        }

        // UI는 메시 위에 깊이 없이 그린다. ImGui 색은 감마 공간 값이므로 UNORM RTV로 그린다 (결정 0011).
        // 같은 back buffer의 다른 뷰라 접근은 RenderTarget 그대로다.
        ImDrawData* ui = in.ui;
        if (ui != nullptr && m_uiPass && ui->CmdLists.Size > 0)
        {
            const D3D12_CPU_DESCRIPTOR_HANDLE uiRtv = m_swapChain->RtvUnorm(in.backBufferIndex);
            m_graph.AddPass("UI", RG::PassType::Raster)
                .Write(back, RG::Access::RenderTarget)
                .Execute([this, uiRtv, ui](ID3D12GraphicsCommandList* commandList)
                {
                    PIX_GPU_SCOPE(commandList, RHI::PixColor::Ui, "UI (%d draw lists)", ui->CmdLists.Size);
                    commandList->OMSetRenderTargets(1, &uiRtv, FALSE, nullptr);
                    // DX12 백엔드의 NewFrame도 렌더 쪽에서 부른다 (장치 객체가 없으면 만든다. 초기화에서 만들어 두었다).
                    m_uiPass->NewFrame();
                    m_uiPass->Record(commandList, ui);
                });
        }

        // 캡처: back buffer(UI 포함)를 readback 버퍼로 복사한다. 결과가 그래프 밖에서 쓰이므로 NeverCull이다.
        if (in.capture)
        {
            uint64_t totalBytes = 0;
            captureReadback = CreateCaptureReadback(in.backBuffer, captureFootprint, totalBytes);
            if (captureReadback)
            {
                RG::BufferDesc readbackDesc;
                readbackDesc.size = totalBytes;
                const RG::ResourceHandle readback = m_graph.ImportBuffer("CaptureReadback", captureReadback.Get(), readbackDesc,
                    RG::ImportState::Keep(D3D12_RESOURCE_STATE_COPY_DEST));
                ID3D12Resource* const source = in.backBuffer;
                ID3D12Resource* const destination = captureReadback.Get();
                const D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = captureFootprint;
                m_graph.AddPass("Capture", RG::PassType::Copy, RG::PassFlags::NeverCull)
                    .Read(back, RG::Access::CopySrc)
                    .Write(readback, RG::Access::CopyDst)
                    .Execute([source, destination, footprint](ID3D12GraphicsCommandList* commandList)
                    {
                        const CD3DX12_TEXTURE_COPY_LOCATION dst(destination, footprint);
                        const CD3DX12_TEXTURE_COPY_LOCATION src(source, 0);
                        commandList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                    });
            }
        }
    }

    const int64_t compileStart = Clock::Now();
    {
        PROFILE_SCOPE("Graph compile");
        if (!m_graph.Compile(&m_transientAllocator))
        {
            // 선언 실수는 개발 중 오류다. 실행하면 present 전이까지 빠지므로 멈춘다.
            for (const RG::GraphError& error : m_graph.Errors())
            {
                Log::Error("Render graph error {}: {}", RG::ErrorCodeName(error.code), error.message);
            }
            Log::Fatal("Render graph compile failed at frame {} ({} errors)", m_frameIndex, m_graph.Errors().size());
        }
    }
    const int64_t executeStart = Clock::Now();
    {
        PROFILE_SCOPE("Graph execute");
        m_graph.Execute(list, &m_graphScopes);
        m_graphScopes.Finish(list);
    }
    const int64_t executeEnd = Clock::Now();

    const RG::CompileStats& stats = m_graph.Stats();
    timing.barriers = stats.barriers;
    timing.barrierCalls = stats.barrierBatches;
    timing.graphPasses = stats.passes - stats.culledPasses;
    timing.graphDeclareTicks = compileStart - declareStart;
    timing.graphCompileTicks = executeStart - compileStart;
    timing.graphExecuteTicks = executeEnd - executeStart;
    ++m_graphStats.frames;
    m_graphStats.barriers += stats.barriers;
    m_graphStats.barrierCalls += stats.barrierBatches;
    m_graphStats.barriersMax = std::max(m_graphStats.barriersMax, stats.barriers);
    m_graphStats.barrierCallsMax = std::max(m_graphStats.barrierCallsMax, stats.barrierBatches);
    m_graphStats.passes += timing.graphPasses;
    m_graphStats.declareTicks += timing.graphDeclareTicks;
    m_graphStats.compileTicks += timing.graphCompileTicks;
    m_graphStats.executeTicks += timing.graphExecuteTicks;
    const RG::TransientStats& transients = stats.transients;
    timing.transients = transients.resources;
    timing.transientHeapBytes = transients.heapBytes;
    timing.transientUnaliasedBytes = transients.unaliasedBytes;
    timing.transientCacheHits = transients.cacheHits;
    timing.transientCacheMisses = transients.cacheMisses;
    timing.aliasingBarriers = stats.aliasingBarriers;
    timing.transientDiscards = stats.discards;
    m_graphStats.aliasingBarriers += stats.aliasingBarriers;
    m_graphStats.discards += stats.discards;
    m_graphStats.cacheHits += transients.cacheHits;
    m_graphStats.cacheMisses += transients.cacheMisses;
    m_graphStats.transients += transients.resources;
    m_graphStats.heapBytesMax = std::max(m_graphStats.heapBytesMax, transients.heapBytes);
    m_graphStats.requiredBytesMax = std::max(m_graphStats.requiredBytesMax, transients.requiredBytes);
    m_graphStats.unaliasedBytesMax = std::max(m_graphStats.unaliasedBytesMax, transients.unaliasedBytes);
    LogGraphShape(m_frameIndex);
    if (m_resizeGraphPending)
    {
        // 크기 변경의 나머지 몫: 새 크기의 transient 힙과 리소스·뷰는 다음 프레임 그래프의 Compile이 만든다 (결정 0028).
        m_resizeGraphPending = false;
        const TransientBackend::Stats& backend = m_transientBackend->GetStats();
        Log::Info("Frame graph after resize (frame {}): compile {:.3f} ms (heap creates {} {:.3f} ms, resources {} {:.3f} ms, views {:.3f} ms)",
            m_frameIndex, Clock::ToMilliseconds(timing.graphCompileTicks), backend.heapCreates - m_resizeBackendStats.heapCreates,
            Clock::ToMilliseconds(backend.heapCreateTicks - m_resizeBackendStats.heapCreateTicks),
            backend.resourceCreates - m_resizeBackendStats.resourceCreates,
            Clock::ToMilliseconds(backend.resourceCreateTicks - m_resizeBackendStats.resourceCreateTicks),
            Clock::ToMilliseconds(backend.viewCreateTicks - m_resizeBackendStats.viewCreateTicks));
    }
    if (!m_frameGraphDot.empty() && m_frameIndex >= kGraphDotFrame)
    {
        // 측정 출력 (--graph-dot). 위 시간 측정 밖이다.
        if (RG::WriteDot(m_graph, m_frameGraphDot))
        {
            Log::Info("Frame graph (frame {}) written to {}", m_frameIndex, Text::ToUtf8(m_frameGraphDot.wstring()));
        }
        else
        {
            Log::Error("Failed to write the frame graph to {}", Text::ToUtf8(m_frameGraphDot.wstring()));
        }
        m_frameGraphDot.clear();
    }
    if (transients.placementComputed || transients.heapCreates != 0)
    {
        LogTransientLayout(m_frameIndex);
    }

    // 클로저와 import한 리소스 포인터를 다음 프레임까지 들고 있지 않는다.
    m_graph.Reset();
    return captureReadback;
}

void Renderer::GraphPassScopes::ExecutePass(const RG::PassInfo& pass, ID3D12GraphicsCommandList* list, const RG::ExecuteThunk& execute)
{
    // GPU 구간 이름 "Clear", "Mesh", "UI"는 M1부터의 CSV 열(gpu_clear_ms 등)이 이름으로 찾는다.
    const char* name = InternPassName(pass.name);
    PROFILE_SCOPE_DYNAMIC(name);
    PIX_GPU_SCOPE(list, PassColor(pass.name), "%s", name);
    RHI::GpuTimer& timer = *m_renderer->m_gpuTimer;
    // 합성 그래프 패스는 이어진 것 전체를 "Synthetic" 구간 하나로 잰다.
    const bool synthetic = pass.name.starts_with("Synth.");
    if (synthetic)
    {
        if (m_groupScope == RHI::GpuTimer::kInvalidScope)
        {
            m_groupScope = timer.BeginScope(list, "Synthetic");
        }
        execute.Invoke(list);
        return;
    }
    Finish(list);
    const uint32_t scope = timer.BeginScope(list, name);
    execute.Invoke(list);
    timer.EndScope(list, scope);
}

void Renderer::GraphPassScopes::Finish(ID3D12GraphicsCommandList* list)
{
    if (m_groupScope != RHI::GpuTimer::kInvalidScope)
    {
        m_renderer->m_gpuTimer->EndScope(list, m_groupScope);
        m_groupScope = RHI::GpuTimer::kInvalidScope;
    }
}

void Renderer::LoadPassScopes::ExecutePass(const RG::PassInfo& pass, ID3D12GraphicsCommandList* list, const RG::ExecuteThunk& execute)
{
    // release는 Tracy와 PIX 마커가 없어 이름을 쓰지 않는다.
    [[maybe_unused]] const char* name = InternPassName(pass.name);
    PROFILE_SCOPE_DYNAMIC(name);
    PIX_GPU_SCOPE(list, RHI::PixColor::Upload, "%s", name);
    execute.Invoke(list);
}
