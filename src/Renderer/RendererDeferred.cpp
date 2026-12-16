// Renderer의 디퍼드 경로 패스 선언: ShadowDepth → GBuffer → RT 섀도우·반사·디노이즈 → Lighting → 합성 → 모션 벡터 → TAA → Tonemap
// (DeclareDeferredPasses) (결정 0048). 함수 하나가 30 KB를 넘어 이 파일만 30 KB 위다 (결정 0048의 결과와 대가).

#include "Renderer/Renderer.h"

#include "Core/Log.h"
#include "RHI/PixEvents.h"

#include <algorithm>

namespace
{
    // G-buffer clear 값 (셰이딩 모델 0 = 기하 없음).
    constexpr float kGBufferClear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
}

void Renderer::DeclareDeferredPasses(const FrameGraphInputs& in, RG::ResourceHandle back, RG::ResourceHandle depth, RG::ResourceHandle tlas,
    const GpuSkinning::FrameResources& skinned)
{
    // RT 디버그 보기 (M6-2): 카메라 광선으로 TLAS만 본다. G-buffer와 라이팅은 선언하지 않는다 (깊이 transient는 쓰는 패스가 없어 메모리를 받지 않는다).
    if (in.rtView && tlas.IsValid())
    {
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = in.rtv;
        const uint32_t width = in.width;
        const uint32_t height = in.height;
        const D3D12_GPU_VIRTUAL_ADDRESS constants = in.rtViewConstants;
        m_graph.AddPass("RtGeometryView", RG::PassType::Raster)
            .Read(tlas, RG::Access::AccelerationStructureRead)
            .Write(back, RG::Access::RenderTarget)
            .Execute([this, rtv, width, height, constants](ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "RT geometry view");
                m_rtPasses->RecordGeometryView(commandList, constants, width, height, rtv);
            });
        return;
    }

    // transient (결정 0033, 0034). 모두 이 프레임 안에서 쓰고 버린다 (aliasing 대상). 수명: GBuffer0~2와 깊이는 GBuffer..Lighting,
    // SceneColorHDR는 Lighting..Tonemap이라 Lighting에서 모두 겹친다. 지금 프레임 안에서는 메모리를 나눌 짝이 없다.
    static constexpr const char* kGBufferNames[DeferredPasses::kGBufferCount] = { "GBuffer0", "GBuffer1", "GBuffer2" };
    std::array<RG::ResourceHandle, DeferredPasses::kGBufferCount> gbuffer;
    for (uint32_t i = 0; i < DeferredPasses::kGBufferCount; ++i)
    {
        RG::TextureDesc desc;
        desc.width = in.width;
        desc.height = in.height;
        desc.format = m_deferred->GBufferFormat(i);
        desc.clear = RG::ClearValue::Color(kGBufferClear[0], kGBufferClear[1], kGBufferClear[2], kGBufferClear[3]);
        gbuffer[i] = m_graph.CreateTexture(kGBufferNames[i], desc);
    }
    // HDR은 라이팅이 모든 픽셀을 쓰므로 clear하지 않는다 (clear 값 없음. 첫 사용이 렌더 타깃이면 그래프가 Discard로 초기화한다).
    RG::TextureDesc hdrDesc;
    hdrDesc.width = in.width;
    hdrDesc.height = in.height;
    hdrDesc.format = m_deferred->HdrFormat();
    const RG::ResourceHandle hdr = m_graph.CreateTexture("SceneColorHDR", hdrDesc);

    const uint32_t width = in.width;
    const uint32_t height = in.height;
    const uint32_t objectCount = in.objectCount;
    const D3D12_GPU_VIRTUAL_ADDRESS frameConstants = in.frameConstants;
    const MeshPass::ObjectBuffer objectBuffer = in.objectBuffer;
    // 씬과 같이 그리는 동적 메시 프록시 (M9-1, 결정 0050): 섀도우 깊이와 G-buffer 패스에서 씬 draw 뒤에 instanced 한 번
    // (--draw-mode draw-per-object면 프록시마다 draw 하나, 씬 draw 목록에 섞는 안의 비교용). count가 0이면 기록하지 않는다.
    const MeshPass::ObjectBuffer dynamicObjectBuffer = in.dynamicObjectBuffer;
    const MeshDrawMode drawMode = in.drawMode;
    // 스킨드 프록시 (M10-2, 결정 0070~0073): 스키닝 패스(compute, CPU 경로는 복사)가 지금 풀에 쓰고, 섀도우 깊이·G-buffer·오브젝트
    // 모션이 씬·큐브 draw 뒤에 그 풀을 정점 버퍼로 읽는다 (같은 바이트라 G-buffer와 오브젝트 모션의 깊이가 같다). 앞 풀은 앞 위치를
    // 읽는 프록시가 있을 때만 import한다. 스킨드 프록시가 없으면 아무것도 선언하지 않는다. 스키닝 패스는 TLAS 앞에서 선언했다
    // (RendererFrameGraph.cpp, M10-3: 스킨드 BLAS 빌드가 그 풀을 읽는다).
    const MeshPass::ObjectBuffer skinnedObjectBuffer = in.skinnedObjectBuffer;
    const bool drawSkinned = skinned.current.IsValid();
    const bool skinnedPrevious = skinned.previous.IsValid();

    // 캐스케이드 섀도우 깊이 (M5-3, 결정 0038). transient Texture2DArray, 캐스케이드마다 슬라이스 하나. 매 프레임 다시 그린다
    // (카메라가 움직이면 캐스케이드도 움직인다). GBuffer 앞에 두어 Lighting과의 사이에 패스가 하나 있다 (split barrier 후보, M5-5).
    RG::ResourceHandle shadowMap;
    if (in.cascades > 0)
    {
        const uint32_t mapSize = m_features.shadows.mapSize;
        RG::TextureDesc shadowDesc;
        shadowDesc.width = mapSize;
        shadowDesc.height = mapSize;
        shadowDesc.arraySize = static_cast<uint16_t>(in.cascades);
        shadowDesc.format = DeferredPasses::kShadowMapFormat;
        shadowDesc.clear = RG::ClearValue::Depth(DeferredPasses::kShadowClearDepth);
        shadowMap = m_graph.CreateTexture("ShadowMap", shadowDesc);
        const uint32_t cascades = in.cascades;
        std::array<D3D12_GPU_VIRTUAL_ADDRESS, DeferredPasses::kMaxCascades> cascadeConstants{};
        std::copy(std::begin(in.cascadeFrameConstants), std::end(in.cascadeFrameConstants), cascadeConstants.begin());
        RG::PassBuilder shadowPass = m_graph.AddPass("ShadowDepth", RG::PassType::Raster);
        shadowPass.Write(shadowMap, RG::Access::DepthWrite);
        if (drawSkinned)
        {
            shadowPass.Read(skinned.current, RG::Access::VertexOrConstant);
        }
        shadowPass.Execute([this, shadowMap, mapSize, cascades, cascadeConstants, objectBuffer, dynamicObjectBuffer, drawMode, skinnedObjectBuffer,
                drawSkinned](ID3D12GraphicsCommandList* commandList)
            {
                const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(mapSize), static_cast<float>(mapSize), 0.0f, 1.0f };
                const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(mapSize), static_cast<LONG>(mapSize) };
                for (uint32_t cascade = 0; cascade < cascades; ++cascade)
                {
                    PIX_GPU_SCOPE(commandList, RHI::PixColor::Mesh, "Shadow cascade %u", cascade);
                    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_graph.Dsv(shadowMap, 0, cascade);
                    commandList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, DeferredPasses::kShadowClearDepth, 0, 0, nullptr);
                    commandList->RSSetViewports(1, &viewport);
                    commandList->RSSetScissorRects(1, &scissor);
                    commandList->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
                    m_meshPass->RecordScene(commandList, cascadeConstants[cascade], objectBuffer, m_proxies.SceneSlots(), *m_scene,
                        m_deferred->ShadowPipelines());
                    m_meshPass->Record(commandList, cascadeConstants[cascade], dynamicObjectBuffer, drawMode, *m_cubeMesh,
                        m_deferred->MeshShadowPipeline());
                    if (drawSkinned)
                    {
                        // 씬 섀도우 PSO 그대로 (같은 정점 배치, 알파 테스트도 같은 머티리얼 식).
                        m_skinning->RecordDraws(commandList, *m_meshPass, cascadeConstants[cascade], skinnedObjectBuffer,
                            m_deferred->ShadowPipelines(), GpuSkinning::Streams::Current);
                    }
                }
            });
    }

    // 모션 벡터 (M5-4, 결정 0039). --motion-vectors gbuffer면 G-buffer 패스가 네 번째 타깃으로 쓴다 (clear 0: 기하가 없는 픽셀은 0).
    // depth면 라이팅 뒤 MotionVectors 패스가 만든다 (수명이 G-buffer·섀도우맵과 겹치지 않아 그 메모리를 aliasing으로 쓸 수 있다).
    RG::ResourceHandle velocity;
    const bool gbufferMotion = m_deferred->GBufferWritesMotion();
    if (gbufferMotion)
    {
        RG::TextureDesc velocityDesc;
        velocityDesc.width = in.width;
        velocityDesc.height = in.height;
        velocityDesc.format = TemporalPasses::kVelocityFormat;
        velocityDesc.clear = RG::ClearValue::Color(0.0f, 0.0f, 0.0f, 0.0f);
        velocity = m_graph.CreateTexture("Velocity", velocityDesc);
    }

    const float sceneClearDepth = m_deferred->ReversedZ() ? 0.0f : kClearDepth;
    RG::PassBuilder gbufferPass = m_graph.AddPass("GBuffer", RG::PassType::Raster);
    gbufferPass.Write(gbuffer[0], RG::Access::RenderTarget)
        .Write(gbuffer[1], RG::Access::RenderTarget)
        .Write(gbuffer[2], RG::Access::RenderTarget)
        .Write(depth, RG::Access::DepthWrite);
    if (gbufferMotion)
    {
        gbufferPass.Write(velocity, RG::Access::RenderTarget);
    }
    if (drawSkinned)
    {
        gbufferPass.Read(skinned.current, RG::Access::VertexOrConstant);
        if (gbufferMotion && skinnedPrevious)
        {
            gbufferPass.Read(skinned.previous, RG::Access::VertexOrConstant);
        }
    }
    gbufferPass.Execute([this, gbuffer, depth, velocity, gbufferMotion, width, height, objectCount, frameConstants, objectBuffer, sceneClearDepth,
            dynamicObjectBuffer, drawMode, skinnedObjectBuffer, drawSkinned](ID3D12GraphicsCommandList* commandList)
        {
            PIX_GPU_SCOPE(commandList, RHI::PixColor::Mesh, "GBuffer pass (%u objects)", objectCount);
            D3D12_CPU_DESCRIPTOR_HANDLE rtvs[DeferredPasses::kGBufferCount + 1];
            for (uint32_t i = 0; i < DeferredPasses::kGBufferCount; ++i)
            {
                rtvs[i] = m_graph.Rtv(gbuffer[i]);
                commandList->ClearRenderTargetView(rtvs[i], kGBufferClear, 0, nullptr);
            }
            uint32_t targets = DeferredPasses::kGBufferCount;
            if (gbufferMotion)
            {
                rtvs[targets] = m_graph.Rtv(velocity);
                commandList->ClearRenderTargetView(rtvs[targets], kGBufferClear, 0, nullptr);
                ++targets;
            }
            const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_graph.Dsv(depth);
            commandList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, sceneClearDepth, 0, 0, nullptr);
            const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
            const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
            commandList->RSSetViewports(1, &viewport);
            commandList->RSSetScissorRects(1, &scissor);
            commandList->OMSetRenderTargets(targets, rtvs, FALSE, &dsv);
            m_meshPass->RecordScene(commandList, frameConstants, objectBuffer, m_proxies.SceneSlots(), *m_scene,
                m_deferred->GBufferPipelines());
            m_meshPass->Record(commandList, frameConstants, dynamicObjectBuffer, drawMode, *m_cubeMesh, m_deferred->MeshGBufferPipeline());
            if (drawSkinned)
            {
                m_skinning->RecordDraws(commandList, *m_meshPass, frameConstants, skinnedObjectBuffer, m_deferred->SkinnedGBufferPipelines(),
                    gbufferMotion ? GpuSkinning::Streams::CurrentAndPrevious : GpuSkinning::Streams::Current);
            }
        });

    const D3D12_GPU_VIRTUAL_ADDRESS deferredConstants = in.deferredConstants;
    const D3D12_GPU_VIRTUAL_ADDRESS shadowConstants = in.shadowConstants;

    // RT 섀도우 마스크 (M6-3, 결정 0045). GBuffer 뒤 compute: 깊이 + 노멀로 위치를 복원해 빛 쪽으로 광선 하나. 마스크는 transient R8
    // (수명 RtShadows..Lighting). 라이팅은 섀도우맵 자리에서 이 마스크를 읽는다. M6-5 디노이즈가 이 사이에 들어온다.
    const bool rtShadows = in.rtShadows && tlas.IsValid();
    RG::ResourceHandle shadowMask;
    if (rtShadows && in.rtShadowMask)
    {
        RG::TextureDesc maskDesc;
        maskDesc.width = in.width;
        maskDesc.height = in.height;
        maskDesc.format = DeferredPasses::kShadowMaskFormat;
        shadowMask = m_graph.CreateTexture("RtShadowMask", maskDesc);
        m_graph.AddPass("RtShadows", RG::PassType::Compute)
            .Read(tlas, RG::Access::AccelerationStructureRead)
            .Read(gbuffer[1], RG::Access::SrvNonPixel)
            .Read(depth, RG::Access::SrvNonPixel)
            .Write(shadowMask, RG::Access::Uav)
            .Execute([this, gbuffer, depth, shadowMask, width, height, deferredConstants, shadowConstants](ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "RT shadows (mask)");
                DeferredPasses::Resources resources;
                resources.gbuffer[1] = m_graph.Srv(gbuffer[1]);
                resources.depth = m_graph.Srv(depth);
                resources.hdrOutput = m_graph.Uav(shadowMask);
                resources.width = width;
                resources.height = height;
                DeferredPasses::ShadowBinding shadow;
                shadow.constants = shadowConstants;
                m_deferred->RecordRtShadowMask(commandList, deferredConstants, resources, shadow);
            });
    }

    // RT 반사 (M6-4, 결정 0046). GBuffer 뒤 compute: 깊이 + G-buffer로 위치·노멀·roughness를 읽어 반사 광선 하나. 반사 텍스처는
    // transient RGBA16F (rgb = 들어오는 빛, a = hit 거리, 수명 RtReflections..합성). M6-5 디노이즈가 이 사이에 들어온다.
    const bool rtReflections = in.rtReflections && tlas.IsValid();
    const uint32_t reflectionShift = in.rtReflectionShift;
    const D3D12_GPU_VIRTUAL_ADDRESS reflectionConstants = in.rtReflectionConstants;
    // 스킨드 인스턴스 hit (M10-3, 결정 0075)는 지금 풀에서 정점을 읽는다.
    const bool reflectionReadsSkinned = in.tlasSkinnedInstances > 0 && drawSkinned;
    RG::ResourceHandle reflection;
    if (rtReflections)
    {
        const uint32_t step = 1u << reflectionShift;
        RG::TextureDesc reflectionDesc;
        reflectionDesc.width = (in.width + step - 1) >> reflectionShift;
        reflectionDesc.height = (in.height + step - 1) >> reflectionShift;
        reflectionDesc.format = RayTracingPasses::kReflectionFormat;
        reflection = m_graph.CreateTexture("RtReflection", reflectionDesc);
        RG::PassBuilder reflectionPass = m_graph.AddPass("RtReflections", RG::PassType::Compute);
        if (reflectionReadsSkinned)
        {
            reflectionPass.Read(skinned.current, RG::Access::SrvNonPixel);
        }
        reflectionPass.Read(tlas, RG::Access::AccelerationStructureRead)
            .Read(gbuffer[1], RG::Access::SrvNonPixel)
            .Read(gbuffer[2], RG::Access::SrvNonPixel)
            .Read(depth, RG::Access::SrvNonPixel)
            .Write(reflection, RG::Access::Uav)
            .Execute([this, gbuffer, depth, reflection, width, height, reflectionShift, reflectionConstants](ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "RT reflections");
                RayTracingPasses::ReflectionResources resources;
                resources.gbuffer[1] = m_graph.Srv(gbuffer[1]);
                resources.gbuffer[2] = m_graph.Srv(gbuffer[2]);
                resources.depth = m_graph.Srv(depth);
                resources.reflectionOutput = m_graph.Uav(reflection);
                resources.width = width;
                resources.height = height;
                m_rtPasses->RecordReflections(commandList, reflectionConstants, resources, reflectionShift);
            });
    }

    // RT 반사 디노이즈 (M6-5, 결정 0047): RtReflections와 Lighting 사이. 라이팅과 반사 보기·합성 패스는 결과(reflectionResult)를 읽는다.
    // history 색이 결과인 경우(Temporal + Pair)는 import한 텍스처라 SRV를 history가 가진 인덱스로 넘긴다 (reflectionResultSrv).
    RG::ResourceHandle reflectionResult = reflection;
    uint32_t reflectionResultSrv = RG::kInvalidIndex;
    if (rtReflections && in.rtDenoise != RtDenoiseMode::Off && m_denoise)
    {
        const uint32_t step = 1u << reflectionShift;
        const uint32_t textureWidth = (in.width + step - 1) >> reflectionShift;
        const uint32_t textureHeight = (in.height + step - 1) >> reflectionShift;
        RG::TextureDesc colorDesc;
        colorDesc.width = textureWidth;
        colorDesc.height = textureHeight;
        colorDesc.format = DenoisePasses::kColorFormat;
        RG::TextureDesc auxDesc = colorDesc;
        auxDesc.format = DenoisePasses::kAuxFormat;
        const D3D12_GPU_VIRTUAL_ADDRESS denoiseConstants = in.rtDenoiseConstants;
        const bool historyValid = in.rtDenoiseHistoryValid;
        const bool copy = in.rtDenoiseHistory == RtDenoiseHistory::Copy;
        const DenoiseHistory::Slot& current = m_denoiseHistory.Current();
        const DenoiseHistory::Slot& previous = m_denoiseHistory.Previous();
        // 실행 람다는 bindless 인덱스만 캡처한다 (슬롯은 렌더러가 가진다).
        const uint32_t currentColorUav = current.colorUav;
        const uint32_t currentAuxUav = current.auxUav;
        const uint32_t previousColorSrv = previous.colorSrv;
        const uint32_t previousAuxSrv = previous.auxSrv;
        const RG::ImportState historyState =
            RG::ImportState::Keep(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        // 새 history: Pair면 이번 슬롯(import), Copy면 transient (뒤의 복사 패스가 슬롯으로 옮긴다).
        RG::ResourceHandle accumColor;
        RG::ResourceHandle accumAux;
        RG::ResourceHandle historyColor; // Copy: 슬롯 하나 (앞 history로 읽고 복사로 쓴다)
        RG::ResourceHandle historyAux;
        if (copy)
        {
            accumColor = m_graph.CreateTexture("ReflectionAccum", colorDesc);
            accumAux = m_graph.CreateTexture("ReflectionAccumAux", auxDesc);
            historyColor = m_graph.ImportTexture("ReflectionHistory", current.color.Get(), colorDesc, historyState);
            historyAux = m_graph.ImportTexture("ReflectionHistoryAux", current.aux.Get(), auxDesc, historyState);
        }
        else
        {
            accumColor = m_graph.ImportTexture("ReflectionHistory", current.color.Get(), colorDesc, historyState);
            accumAux = m_graph.ImportTexture("ReflectionHistoryAux", current.aux.Get(), auxDesc, historyState);
        }
        RG::PassBuilder temporalPass = m_graph.AddPass("ReflectionTemporal", RG::PassType::Compute);
        temporalPass.Read(reflection, RG::Access::SrvNonPixel)
            .Read(depth, RG::Access::SrvNonPixel)
            .Read(gbuffer[1], RG::Access::SrvNonPixel)
            .Write(accumColor, RG::Access::Uav)
            .Write(accumAux, RG::Access::Uav);
        if (historyValid)
        {
            if (copy)
            {
                temporalPass.Read(historyColor, RG::Access::SrvNonPixel).Read(historyAux, RG::Access::SrvNonPixel);
            }
            else
            {
                const RG::ResourceHandle previousColor =
                    m_graph.ImportTexture("ReflectionHistoryPrevious", previous.color.Get(), colorDesc, historyState);
                const RG::ResourceHandle previousAux =
                    m_graph.ImportTexture("ReflectionHistoryPreviousAux", previous.aux.Get(), auxDesc, historyState);
                temporalPass.Read(previousColor, RG::Access::SrvNonPixel).Read(previousAux, RG::Access::SrvNonPixel);
            }
        }
        temporalPass.Execute([this, reflection, depth, gbuffer, accumColor, accumAux, copy, historyValid, currentColorUav, currentAuxUav,
            previousColorSrv, previousAuxSrv, textureWidth, textureHeight, denoiseConstants](ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Reflection temporal");
                DenoisePasses::Resources resources;
                resources.depth = m_graph.Srv(depth);
                resources.gbuffer1 = m_graph.Srv(gbuffer[1]);
                resources.input = m_graph.Srv(reflection);
                resources.historyColor = historyValid ? previousColorSrv : RG::kInvalidIndex;
                resources.historyAux = historyValid ? previousAuxSrv : RG::kInvalidIndex;
                resources.outputColor = copy ? m_graph.Uav(accumColor) : currentColorUav;
                resources.outputAux = copy ? m_graph.Uav(accumAux) : currentAuxUav;
                m_denoise->RecordTemporal(commandList, denoiseConstants, resources, textureWidth, textureHeight);
            });
        if (copy)
        {
            // history 수명 비교안 (결정 0047): 이번 결과를 슬롯 하나로 복사한다. 앞 history 읽기(temporal) 뒤라 같은 텍스처를 덮어써도 된다.
            m_graph.AddPass("ReflectionHistoryCopy", RG::PassType::Copy)
                .Read(accumColor, RG::Access::CopySrc)
                .Read(accumAux, RG::Access::CopySrc)
                .Write(historyColor, RG::Access::CopyDst)
                .Write(historyAux, RG::Access::CopyDst)
                .Execute([this, accumColor, accumAux, historyColor, historyAux](ID3D12GraphicsCommandList* commandList)
                {
                    PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Reflection history copy");
                    commandList->CopyResource(m_graph.GetResource(historyColor), m_graph.GetResource(accumColor));
                    commandList->CopyResource(m_graph.GetResource(historyAux), m_graph.GetResource(accumAux));
                });
        }
        reflectionResult = accumColor;
        reflectionResultSrv = copy ? RG::kInvalidIndex : current.colorSrv;

        // spatial (Full): à-trous 3x3, 간격 1, 2, 4, 8. aux는 이번 프레임 것 (기하 노멀과 카메라 거리).
        static constexpr const char* kSpatialNames[] = { "ReflectionSpatial1", "ReflectionSpatial2", "ReflectionSpatial3", "ReflectionSpatial4" };
        static constexpr const char* kSpatialOutputNames[] = { "RtReflectionDenoised1", "RtReflectionDenoised2", "RtReflectionDenoised3",
            "RtReflectionDenoised4" };
        const uint32_t spatialPasses = std::min<uint32_t>(in.rtDenoiseSpatialPasses, static_cast<uint32_t>(std::size(kSpatialNames)));
        const uint32_t auxSrv = copy ? RG::kInvalidIndex : current.auxSrv;
        for (uint32_t i = 0; i < spatialPasses; ++i)
        {
            const RG::ResourceHandle input = reflectionResult;
            const uint32_t inputSrv = reflectionResultSrv;
            const RG::ResourceHandle output = m_graph.CreateTexture(kSpatialOutputNames[i], colorDesc);
            const uint32_t spatialStep = 1u << i;
            m_graph.AddPass(kSpatialNames[i], RG::PassType::Compute)
                .Read(input, RG::Access::SrvNonPixel)
                .Read(accumAux, RG::Access::SrvNonPixel)
                .Read(depth, RG::Access::SrvNonPixel)
                .Read(gbuffer[1], RG::Access::SrvNonPixel)
                .Read(gbuffer[2], RG::Access::SrvNonPixel)
                .Write(output, RG::Access::Uav)
                .Execute([this, input, inputSrv, accumAux, auxSrv, output, depth, gbuffer, spatialStep, textureWidth, textureHeight,
                    denoiseConstants](ID3D12GraphicsCommandList* commandList)
                {
                    PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Reflection spatial (step %u)", spatialStep);
                    DenoisePasses::Resources resources;
                    resources.depth = m_graph.Srv(depth);
                    resources.gbuffer1 = m_graph.Srv(gbuffer[1]);
                    resources.gbuffer2 = m_graph.Srv(gbuffer[2]);
                    resources.input = inputSrv != RG::kInvalidIndex ? inputSrv : m_graph.Srv(input);
                    resources.historyAux = auxSrv != RG::kInvalidIndex ? auxSrv : m_graph.Srv(accumAux);
                    resources.outputColor = m_graph.Uav(output);
                    resources.step = spatialStep;
                    m_denoise->RecordSpatial(commandList, denoiseConstants, resources, textureWidth, textureHeight);
                });
            reflectionResult = output;
            reflectionResultSrv = RG::kInvalidIndex;
        }
    }
    const bool reflectionInLighting = rtReflections && in.rtReflectionInLighting;

    // 라이팅: 풀스크린 PS(렌더 타깃) 또는 compute(UAV). 결정 0034.
    const bool compute = m_features.lightingPass == LightingPassType::Compute;
    const RG::Access read = compute ? RG::Access::SrvNonPixel : RG::Access::SrvPixel;
    RG::PassBuilder lighting = m_graph.AddPass("Lighting", compute ? RG::PassType::Compute : RG::PassType::Raster);
    lighting.Read(gbuffer[0], read)
        .Read(gbuffer[1], read)
        .Read(gbuffer[2], read)
        .Read(depth, read)
        .Write(hdr, compute ? RG::Access::Uav : RG::Access::RenderTarget);
    if (shadowMap.IsValid())
    {
        lighting.Read(shadowMap, read);
    }
    if (shadowMask.IsValid())
    {
        lighting.Read(shadowMask, read);
    }
    else if (rtShadows)
    {
        lighting.Read(tlas, RG::Access::AccelerationStructureRead); // inline: 라이팅 셰이더가 광선을 쏜다
    }
    if (reflectionInLighting)
    {
        lighting.Read(reflectionResult, read); // 라이팅 안 합성 (M6-4), 디노이즈면 그 결과 (M6-5)
    }
    // 섀도우 텍스처 자리: 캐스케이드 배열 또는 RT 마스크 (inline이면 없음).
    const RG::ResourceHandle shadowTexture = shadowMap.IsValid() ? shadowMap : shadowMask;
    lighting.Execute([this, gbuffer, depth, hdr, shadowTexture, rtShadows, width, height, compute, deferredConstants, shadowConstants,
        reflectionResult, reflectionResultSrv, reflectionInLighting, reflectionConstants](ID3D12GraphicsCommandList* commandList)
        {
            PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Lighting (%s)", compute ? "compute" : "pixel");
            DeferredPasses::Resources resources;
            for (uint32_t i = 0; i < DeferredPasses::kGBufferCount; ++i)
            {
                resources.gbuffer[i] = m_graph.Srv(gbuffer[i]);
            }
            resources.depth = m_graph.Srv(depth);
            resources.hdrOutput = compute ? m_graph.Uav(hdr) : RG::kInvalidIndex;
            resources.width = width;
            resources.height = height;
            DeferredPasses::ShadowBinding shadow;
            shadow.constants = shadowConstants;
            shadow.shadowMap = shadowTexture.IsValid() ? m_graph.Srv(shadowTexture) : RG::kInvalidIndex;
            if (reflectionInLighting)
            {
                shadow.reflection = reflectionResultSrv != RG::kInvalidIndex ? reflectionResultSrv : m_graph.Srv(reflectionResult);
                shadow.reflectionConstants = reflectionConstants;
            }
            m_deferred->RecordLighting(commandList, deferredConstants, resources, shadow,
                compute ? D3D12_CPU_DESCRIPTOR_HANDLE{} : m_graph.Rtv(hdr), rtShadows, reflectionInLighting);
        });

    // RT 반사 합성 (M6-4, 결정 0046): 라이팅 뒤 HDR에 가산 블렌드 (반사 항 − 라이팅의 앰비언트 반사). 반사 보기면 덮어쓴다.
    // 라이팅 안 합성이면 반사 보기일 때만 선언한다. TAA 앞이라 반사도 TAA를 거친다.
    if (rtReflections && (!reflectionInLighting || in.rtReflectionView))
    {
        const bool view = in.rtReflectionView;
        const DXGI_FORMAT hdrFormat = m_deferred->HdrFormat();
        m_graph.AddPass(view ? "ReflectionView" : "ReflectionComposite", RG::PassType::Raster)
            .Read(gbuffer[0], RG::Access::SrvPixel)
            .Read(gbuffer[1], RG::Access::SrvPixel)
            .Read(gbuffer[2], RG::Access::SrvPixel)
            .Read(depth, RG::Access::SrvPixel)
            .Read(reflectionResult, RG::Access::SrvPixel)
            .Write(hdr, RG::Access::RenderTarget)
            .Execute([this, gbuffer, depth, reflectionResult, reflectionResultSrv, hdr, width, height, reflectionConstants, hdrFormat, view](
                ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "%s", view ? "Reflection view" : "Reflection composite");
                RayTracingPasses::ReflectionResources resources;
                for (uint32_t i = 0; i < DeferredPasses::kGBufferCount; ++i)
                {
                    resources.gbuffer[i] = m_graph.Srv(gbuffer[i]);
                }
                resources.depth = m_graph.Srv(depth);
                resources.reflection = reflectionResultSrv != RG::kInvalidIndex ? reflectionResultSrv : m_graph.Srv(reflectionResult);
                resources.width = width;
                resources.height = height;
                m_rtPasses->RecordReflectionComposite(commandList, reflectionConstants, resources, m_graph.Rtv(hdr), hdrFormat, view);
            });
    }

    // 모션 벡터 (M5-4, 결정 0039): 깊이 재투영 풀스크린 패스. TAA나 모션 벡터 보기가 읽을 때만 선언한다.
    const D3D12_GPU_VIRTUAL_ADDRESS temporalConstants = in.temporalConstants;
    if (m_features.motionVectors == MotionVectorMode::Depth && (in.taa || in.motionView))
    {
        RG::TextureDesc velocityDesc;
        velocityDesc.width = in.width;
        velocityDesc.height = in.height;
        velocityDesc.format = TemporalPasses::kVelocityFormat;
        velocity = m_graph.CreateTexture("Velocity", velocityDesc);
        m_graph.AddPass("MotionVectors", RG::PassType::Raster)
            .Read(depth, RG::Access::SrvPixel)
            .Write(velocity, RG::Access::RenderTarget)
            .Execute([this, depth, velocity, width, height, temporalConstants](ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Motion vectors");
                TemporalPasses::Resources resources;
                resources.depth = m_graph.Srv(depth);
                resources.width = width;
                resources.height = height;
                m_temporal->RecordMotionVectors(commandList, temporalConstants, resources, m_graph.Rtv(velocity));
            });
    }

    // 오브젝트 모션 (M9-1, 결정 0051): 카메라 모션을 쓴 Velocity에서 동적 프록시가 보이는 픽셀만 오브젝트 모션(지금 world × 지금 행렬,
    // 앞 world × 앞 행렬)으로 덮어쓴다. 깊이는 읽기 전용 DSV로 EQUAL 검사만 한다 (G-buffer 패스와 같은 precise 위치 식).
    if (in.objectMotion && velocity.IsValid())
    {
        RG::PassBuilder objectMotionPass = m_graph.AddPass("ObjectMotion", RG::PassType::Raster);
        objectMotionPass.Read(depth, RG::Access::DepthRead)
            .Write(velocity, RG::Access::RenderTarget);
        if (drawSkinned)
        {
            objectMotionPass.Read(skinned.current, RG::Access::VertexOrConstant);
            if (skinnedPrevious)
            {
                objectMotionPass.Read(skinned.previous, RG::Access::VertexOrConstant);
            }
        }
        objectMotionPass.Execute([this, depth, velocity, width, height, frameConstants, dynamicObjectBuffer, drawMode, skinnedObjectBuffer, drawSkinned](
                ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Object motion (%u objects, %u skinned)", dynamicObjectBuffer.count,
                    drawSkinned ? skinnedObjectBuffer.count : 0u);
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_graph.Rtv(velocity);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_graph.DsvReadOnly(depth);
                const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
                const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
                commandList->RSSetViewports(1, &viewport);
                commandList->RSSetScissorRects(1, &scissor);
                commandList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
                m_meshPass->Record(commandList, frameConstants, dynamicObjectBuffer, drawMode, *m_cubeMesh, m_deferred->ObjectMotionPipeline());
                if (drawSkinned)
                {
                    m_skinning->RecordDraws(commandList, *m_meshPass, frameConstants, skinnedObjectBuffer,
                        m_deferred->SkinnedObjectMotionPipelines(), GpuSkinning::Streams::CurrentAndPrevious);
                }
            });
    }

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = in.rtv;
    if (in.motionView)
    {
        // 모션 벡터 디버그 보기: 톤매핑 대신 back buffer에 쓴다 (라이팅은 읽는 패스가 없어 빠진다).
        m_graph.AddPass("MotionView", RG::PassType::Raster)
            .Read(velocity, RG::Access::SrvPixel)
            .Write(back, RG::Access::RenderTarget)
            .Execute([this, velocity, rtv, width, height, temporalConstants](ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Motion view");
                TemporalPasses::Resources resources;
                resources.velocity = m_graph.Srv(velocity);
                resources.width = width;
                resources.height = height;
                m_temporal->RecordMotionView(commandList, temporalConstants, resources, rtv);
            });
        return;
    }

    // TAA (M5-4, 결정 0040): 장면 색 + 앞 history + 모션 벡터 + 깊이 → 새 history. history는 렌더러가 가진 텍스처 쌍(TemporalHistory)을
    // 프레임마다 import한다 (Keep(PIXEL_SHADER_RESOURCE): 새 history만 RENDER_TARGET을 거쳐 돌아온다). 앞 history가 없으면 읽기를
    // 선언하지 않는다. 톤매핑은 새 history를 읽는다.
    uint32_t tonemapInputSrv = RG::kInvalidIndex;
    RG::ResourceHandle tonemapInput = hdr;
    if (in.taa)
    {
        RG::TextureDesc historyDesc;
        historyDesc.width = in.width;
        historyDesc.height = in.height;
        historyDesc.format = m_deferred->HdrFormat();
        const TemporalHistory::Texture& current = m_history.Current();
        const TemporalHistory::Texture& previous = m_history.Previous();
        const RG::ImportState historyState = RG::ImportState::Keep(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        const RG::ResourceHandle historyOut = m_graph.ImportTexture("TAAHistory", current.resource.Get(), historyDesc, historyState);
        const bool historyValid = in.historyValid;
        RG::PassBuilder temporalPass = m_graph.AddPass("TemporalAA", RG::PassType::Raster);
        temporalPass.Read(hdr, RG::Access::SrvPixel)
            .Read(velocity, RG::Access::SrvPixel)
            .Read(depth, RG::Access::SrvPixel)
            .Write(historyOut, RG::Access::RenderTarget);
        if (historyValid)
        {
            const RG::ResourceHandle historyIn = m_graph.ImportTexture("TAAHistoryPrevious", previous.resource.Get(), historyDesc, historyState);
            temporalPass.Read(historyIn, RG::Access::SrvPixel);
        }
        const uint32_t previousSrv = historyValid ? previous.srv : RG::kInvalidIndex;
        const D3D12_CPU_DESCRIPTOR_HANDLE historyRtv = current.rtv;
        temporalPass.Execute([this, hdr, velocity, depth, previousSrv, historyRtv, width, height, temporalConstants](
            ID3D12GraphicsCommandList* commandList)
            {
                PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Temporal AA");
                TemporalPasses::Resources resources;
                resources.depth = m_graph.Srv(depth);
                resources.sceneColor = m_graph.Srv(hdr);
                resources.history = previousSrv;
                resources.velocity = m_graph.Srv(velocity);
                resources.width = width;
                resources.height = height;
                m_temporal->RecordTemporalAA(commandList, temporalConstants, resources, historyRtv);
            });
        tonemapInput = historyOut;
        tonemapInputSrv = current.srv;
    }

    // 톤매핑: HDR(TAA면 새 history) → back buffer (_SRGB RTV). UI는 이 뒤에 같은 back buffer에 그린다.
    m_graph.AddPass("Tonemap", RG::PassType::Raster)
        .Read(tonemapInput, RG::Access::SrvPixel)
        .Write(back, RG::Access::RenderTarget)
        .Execute([this, tonemapInput, tonemapInputSrv, rtv, width, height, deferredConstants](ID3D12GraphicsCommandList* commandList)
        {
            PIX_GPU_SCOPE(commandList, RHI::PixColor::Frame, "Tonemap");
            DeferredPasses::Resources resources;
            resources.hdr = tonemapInputSrv != RG::kInvalidIndex ? tonemapInputSrv : m_graph.Srv(tonemapInput);
            resources.width = width;
            resources.height = height;
            m_deferred->RecordTonemap(commandList, deferredConstants, resources, DeferredPasses::ShadowBinding{}, rtv);
        });
}
