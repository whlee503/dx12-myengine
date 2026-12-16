// Renderer의 프레임 기록·제출·present (RenderFrame) (결정 0048). 슬롯과 present 자리 대기(BeginFrame)와 명령 묶음 실행
// (ExecuteCommands)은 RendererFrameBegin.cpp, 그래프 선언과 실행은 RendererFrameGraph.cpp, 패스 상수는 RendererPassConstants.cpp.

#include "Renderer/Renderer.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "RHI/PixEvents.h"
#include "Renderer/DenoiseMath.h"
#include "Renderer/TemporalMath.h"
#include "Renderer/UiDrawSnapshot.h"

#include <imgui.h>

#include <algorithm>
#include <cstring>
#include <span>

namespace
{
    // 디퍼드 라이팅의 고정 조명 (결정 0034). 프레임 번호, 시간과 상관없다. 방향은 SceneView::lightDirection (App이 고정값을 넣는다).
    // 빛 색 × 조도: 흰 표면(albedo 1)이 빛을 정면으로 받으면 확산 1.27 (= 4 / π). 앰비언트는 고정 색 하나 (IBL 없음)이고
    // SceneView::ambientColor로 받는다 (기본은 약간 푸른 (0.26, 0.29, 0.34), M11-3 결정 0087).
    constexpr float kSunIlluminance = 4.0f;
    constexpr Math::Vec3 kSunColor{ 1.0f, 0.96f, 0.90f };
    constexpr float kExposure = 1.0f;
    // 기하가 없는 픽셀의 HDR 값 (포워드 clear 색과 같은 선형 값, 톤매핑을 거친다).
    constexpr Math::Vec3 kBackgroundColor{ 0.10f, 0.20f, 0.40f };
}

void Renderer::RenderFrame(const FrameDesc& frame)
{
    THREAD_CHECK(m_owner, "Renderer::RenderFrame");
    BeginFrame();

    PIX_CPU_SCOPE(RHI::PixColor::Frame, "Frame %llu", m_frameIndex);
    const SceneView& view = frame.view;
    ImDrawData* ui = frame.ui != nullptr ? frame.ui->Data() : nullptr;
    if (frame.frameIndex != m_frameIndex)
    {
        // 게임 쪽 번호(프레임 명령을 넣은 순서)와 렌더 쪽 번호가 어긋났다. 입력 확인과 측정 조건이 다른 프레임에 붙는다.
        if (m_frameIndexMismatches++ == 0)
        {
            Log::Error("Frame index mismatch: game side {}, render side {}", frame.frameIndex, m_frameIndex);
        }
    }

    if (m_device->IsDebugLayerEnabled())
    {
        RHI::DebugLayer::PollDxgiMessages();
    }

    FrameTiming& timing = TimingFor(m_frameIndex);
    timing.inputSampleQpc = frame.inputSampleQpc;
    timing.commandEnqueueTicks = frame.commandEnqueueTicks;
    // 이 묶음에서 프레임 명령 앞에 실행한 명령들의 시간 (ExecuteCommands 밖에서 불리면 0).
    timing.commandExecuteTicks = m_commandBatchStart != 0 ? Clock::Now() - m_commandBatchStart : 0;
    timing.commandCount = m_commandBatchCommands;
    timing.commandBytes = m_commandBatchBytes;
    timing.renderThread = frame.renderThread;
    timing.gameLead = frame.gameLead;
    timing.leadWaitBegun = frame.leadWaitBegun;
    timing.gameStartQpc = frame.gameStartQpc;
    timing.gameWorkTicks = frame.gameWorkTicks;
    timing.gameWaitTicks = frame.gameWaitTicks;
    const uint32_t slot = static_cast<uint32_t>(m_frameIndex % m_framesInFlight);
    const uint32_t index = m_swapChain->CurrentBackBufferIndex();
    ID3D12Resource* backBuffer = m_swapChain->BackBuffer(index);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_swapChain->Rtv(index);
    const uint32_t width = m_swapChain->Width();
    const uint32_t height = m_swapChain->Height();
    // 씬을 그리면 오브젝트 배열은 씬 메시 노드의 프록시다. 아니면 큐브 프록시다 (M4 경로).
    const bool drawScene = view.drawScene && m_scene != nullptr;
    const std::span<const SceneObject> objects = m_proxies.Objects(drawScene ? ProxyMesh::Scene : ProxyMesh::Cube);
    const uint32_t objectCount = static_cast<uint32_t>(objects.size());
    // 씬과 같이 그리는 동적 메시 프록시 (M9-1, 결정 0050): 씬을 그리면 큐브 프록시도 같은 패스(G-buffer, 섀도우 깊이, 포워드 씬)에서
    // 씬 draw 뒤에 그린다. 오브젝트 배열은 따로 올린다. 큐브 프록시가 없으면 그래프와 업로드가 M6 그대로다.
    const std::span<const SceneObject> dynamicObjects = drawScene ? m_proxies.Objects(ProxyMesh::Cube) : std::span<const SceneObject>{};
    const uint32_t dynamicCount = static_cast<uint32_t>(dynamicObjects.size());

    // 디퍼드 경로는 씬을 그릴 때만 (큐브 장면과 --render-path forward는 M4 경로).
    const bool deferred = drawScene && m_features.renderPath == RenderPath::Deferred;
    // 스킨드 프록시 (M10-2, 결정 0072): 디퍼드 경로의 G-buffer, 섀도우 깊이, 오브젝트 모션 패스에서 씬·큐브 뒤에 그린다. 오브젝트 배열은
    // 따로 올리고, 그 순서(프록시 표의 Skinned 목록)대로 GpuSkinning이 이 프레임의 스키닝을 준비한다. 포워드 경로는 그리지 않는다.
    const std::span<const SceneObject> skinnedObjects = deferred ? m_proxies.Objects(ProxyMesh::Skinned) : std::span<const SceneObject>{};
    const uint32_t skinnedCount = static_cast<uint32_t>(skinnedObjects.size());

    // 모션 벡터와 TAA (M5-4, 결정 0039, 0040). jitter는 G-buffer의 viewProjection(과 라이팅의 위치 복원)에만 넣는다.
    // 캐스케이드는 jitter 없는 cameraView와 투영 값으로 정하고, 모션 벡터는 jitter 없는 두 행렬로 계산한다.
    // --debug-view motion은 TAA 패스 대신 모션 벡터를 보인다. jitter는 TAA 설정대로 남긴다 (jitter한 깊이에서 정지 카메라 모션 0 확인).
    const bool motionView = deferred && m_features.debugView == DebugView::Motion;
    const bool jitterOn = deferred && m_features.taa.enabled;
    const bool taa = jitterOn && !motionView;
    const bool temporal = deferred && (taa || motionView || m_deferred->GBufferWritesMotion());
    // 오브젝트 모션 (M9-1, 결정 0051). 깊이 재투영이면 MotionVectors 뒤 ObjectMotion 패스가 동적 프록시 픽셀을 덮어쓰고, G-buffer
    // 타깃이면 동적 프록시 G-buffer PSO가 앞 world 행렬로 쓴다. 둘 다 앞 world 행렬 배열을 올린다 (끄면 G-buffer 타깃은 지금 world).
    // 스킨드 프록시도 같은 패스를 쓴다 (결정 0073: 앞 위치는 앞 프레임 스킨드 정점). 큐브도 스킨드도 없으면 M9 그대로다.
    const bool objectMotionPass = deferred && (dynamicCount > 0 || skinnedCount > 0) && m_features.objectMotion
        && m_features.motionVectors == MotionVectorMode::Depth && (taa || motionView);
    const bool uploadPreviousWorlds = objectMotionPass || (deferred && dynamicCount > 0 && m_deferred->GBufferWritesMotion());
    const bool uploadSkinnedPreviousWorlds = skinnedCount > 0 && (objectMotionPass || m_deferred->GBufferWritesMotion());
    bool historyValid = false;
    if (taa)
    {
        // 크기·포맷이 바뀌었으면 다시 만든다. 앞 프레임에 쓰지 않았거나(첫 프레임, 씬을 그리지 않은 프레임 뒤, 씬 재로드 뒤)
        // 카메라가 끊겼으면 앞 history를 읽지 않는다.
        const bool existed = m_history.Prepare(width, height, m_deferred->HdrFormat());
        const bool written = existed && m_frameIndex > 0 && m_history.WrittenInFrame(m_frameIndex - 1);
        historyValid = written && !view.cameraCut;
        if (!historyValid && m_historyResetLogs < 8)
        {
            ++m_historyResetLogs;
            Log::Info("TAA history reset at frame {} ({})", m_frameIndex,
                !existed ? "created" : !written ? "not written in the previous frame" : "camera cut");
        }
    }
    const TemporalMath::Float2 jitter = jitterOn ? TemporalMath::JitterPixels(m_frameIndex, m_features.taa.jitterSamples) : TemporalMath::Float2{};
    const Math::Mat4 sceneViewProjection = jitter.x != 0.0f || jitter.y != 0.0f
        ? TemporalMath::ApplyJitter(view.viewProjection, jitter, width, height) : view.viewProjection;

    // 프레임 상수와 오브젝트 배열을 업로드 링에 쓴다. 이 영역은 제출 뒤 이 프레임의 펜스 값에 묶인다.
    D3D12_GPU_VIRTUAL_ADDRESS frameConstantsAddress = 0;
    D3D12_GPU_VIRTUAL_ADDRESS deferredConstantsAddress = 0;
    D3D12_GPU_VIRTUAL_ADDRESS temporalConstantsAddress = 0;
    MeshPass::ObjectBuffer objectBuffer;
    objectBuffer.descriptorIndex = m_uploadRingSrv;
    objectBuffer.count = objectCount;
    MeshPass::ObjectBuffer dynamicObjectBuffer;
    dynamicObjectBuffer.descriptorIndex = m_uploadRingSrv;
    dynamicObjectBuffer.count = dynamicCount;
    MeshPass::ObjectBuffer skinnedObjectBuffer;
    skinnedObjectBuffer.descriptorIndex = m_uploadRingSrv;
    skinnedObjectBuffer.count = skinnedCount;
    ShadowFrame shadowFrame;
    bool rtShadows = false;
    bool rtReflections = false;
    D3D12_GPU_VIRTUAL_ADDRESS rtReflectionConstants = 0;
    RtDenoiseMode denoiseMode = RtDenoiseMode::Off;
    bool denoiseHistoryValid = false;
    D3D12_GPU_VIRTUAL_ADDRESS denoiseConstants = 0;
    const bool rtViewRequested = deferred && m_features.debugView == DebugView::RayTracingGeometry;
    FrameGraphInputs tlasFrame;
    {
        PROFILE_SCOPE("Upload frame data");
        PIX_CPU_SCOPE(RHI::PixColor::Upload, "Upload frame data (%u objects)", objectCount);
        MeshPass::FrameConstants constants;
        constants.viewProjection = sceneViewProjection;
        constants.lightDirection = Math::Normalize(view.lightDirection);
        constants.motionViewProjection = view.viewProjection;
        constants.previousViewProjection = view.previousViewProjection;
        constants.time = view.timeSeconds;
        constants.pixelShaderIterations = view.pixelShaderIterations;
        const RHI::UploadRing::Allocation frameConstants = m_uploadRing->Allocate(sizeof(constants), RHI::UploadRing::kConstantBufferAlignment);
        std::memcpy(frameConstants.cpu, &constants, sizeof(constants));
        frameConstantsAddress = frameConstants.gpu;
        if (skinnedCount > 0)
        {
            // 팔레트(GPU 경로)나 스킨드 정점(CPU 경로)을 업로드 링에 쓴다 (결정 0070). 스킨드 BLAS(PrepareTlas)가 이 프레임의 포즈 번호와
            // 풀 자리를 읽으므로 TLAS 준비 앞에 둔다 (M10-3).
            m_skinning->Prepare(m_frameIndex, m_proxies.Ids(ProxyMesh::Skinned), *m_uploadRing);
        }
        // TLAS (M6-2, 결정 0043). 씬을 그리고 TLAS를 켰고 BLAS가 있을 때만. RT 디버그 보기는 TLAS가 있어야 한다 (없으면 보통 경로).
        // 스킨드 프록시는 스키닝 패스가 있는 디퍼드 경로에서만 TLAS에 넣는다 (M10-3, 결정 0075).
        PrepareTlas(drawScene, objects, deferred && skinnedCount > 0, tlasFrame);
        tlasFrame.rtView = rtViewRequested && tlasFrame.tlas && m_rtPasses != nullptr;
        if (tlasFrame.rtView)
        {
            RayTracingPasses::ViewConstants viewConstants;
            viewConstants.inverseViewProjection = sceneViewProjection.Inverse();
            viewConstants.cameraPosition[0] = view.cameraPosition.x;
            viewConstants.cameraPosition[1] = view.cameraPosition.y;
            viewConstants.cameraPosition[2] = view.cameraPosition.z;
            viewConstants.tlas = m_rtScene->Srv();
            viewConstants.width = width;
            viewConstants.height = height;
            const RHI::UploadRing::Allocation allocation =
                m_uploadRing->Allocate(sizeof(viewConstants), RHI::UploadRing::kConstantBufferAlignment);
            std::memcpy(allocation.cpu, &viewConstants, sizeof(viewConstants));
            tlasFrame.rtViewConstants = allocation.gpu;
        }
        if (objectCount > 0)
        {
            // ByteAddressBuffer 주소는 4바이트 정렬이면 된다. float4로 읽으므로 16으로 둔다.
            const RHI::UploadRing::Allocation objectData = m_uploadRing->Allocate(objects.size_bytes(), 16);
            std::memcpy(objectData.cpu, objects.data(), objects.size_bytes());
            objectBuffer.byteOffset = static_cast<uint32_t>(objectData.offset);
        }
        if (dynamicCount > 0)
        {
            const RHI::UploadRing::Allocation dynamicData = m_uploadRing->Allocate(dynamicObjects.size_bytes(), 16);
            std::memcpy(dynamicData.cpu, dynamicObjects.data(), dynamicObjects.size_bytes());
            dynamicObjectBuffer.byteOffset = static_cast<uint32_t>(dynamicData.offset);
            if (uploadPreviousWorlds)
            {
                // 앞 world 행렬 (결정 0051): 이 프레임에 갱신된 프록시는 갱신 전 world, 아니면 지금 world. 링에 바로 쓴다.
                const RHI::UploadRing::Allocation previousData = m_uploadRing->Allocate(sizeof(Math::Mat4) * dynamicCount, 16);
                m_proxies.PreviousWorlds(ProxyMesh::Cube, m_features.objectMotion ? m_frameIndex : SceneProxyTable::kNoPreviousFrame,
                    std::span<Math::Mat4>(reinterpret_cast<Math::Mat4*>(previousData.cpu), dynamicCount));
                dynamicObjectBuffer.previousByteOffset = static_cast<uint32_t>(previousData.offset);
            }
        }
        if (skinnedCount > 0)
        {
            const RHI::UploadRing::Allocation skinnedData = m_uploadRing->Allocate(skinnedObjects.size_bytes(), 16);
            std::memcpy(skinnedData.cpu, skinnedObjects.data(), skinnedObjects.size_bytes());
            skinnedObjectBuffer.byteOffset = static_cast<uint32_t>(skinnedData.offset);
            if (uploadSkinnedPreviousWorlds)
            {
                const RHI::UploadRing::Allocation previousData = m_uploadRing->Allocate(sizeof(Math::Mat4) * skinnedCount, 16);
                m_proxies.PreviousWorlds(ProxyMesh::Skinned, m_features.objectMotion ? m_frameIndex : SceneProxyTable::kNoPreviousFrame,
                    std::span<Math::Mat4>(reinterpret_cast<Math::Mat4*>(previousData.cpu), skinnedCount));
                skinnedObjectBuffer.previousByteOffset = static_cast<uint32_t>(previousData.offset);
            }
        }
        if (deferred)
        {
            // 라이팅·톤매핑 상수 (결정 0034). transient의 bindless 인덱스는 그래프 Compile 뒤에 정해지므로 루트 상수로 따로 넘긴다.
            DeferredPasses::Constants deferredConstants;
            deferredConstants.inverseViewProjection = sceneViewProjection.Inverse();
            deferredConstants.cameraPosition = view.cameraPosition;
            // RT 디버그 보기는 라이팅을 쓰지 않는다 (TLAS가 없어 보통 경로로 그릴 때도 채널 보기 없이).
            deferredConstants.debugView = static_cast<uint32_t>(rtViewRequested ? DebugView::None : m_features.debugView);
            deferredConstants.lightDirection = constants.lightDirection;
            deferredConstants.normalEncoding = m_deferred->NormalEncoding();
            deferredConstants.lightColor = Math::Vec3(kSunColor.x * kSunIlluminance, kSunColor.y * kSunIlluminance, kSunColor.z * kSunIlluminance);
            deferredConstants.exposure = kExposure;
            deferredConstants.ambientColor = view.ambientColor;
            deferredConstants.backgroundColor = kBackgroundColor;
            const RHI::UploadRing::Allocation allocation =
                m_uploadRing->Allocate(sizeof(deferredConstants), RHI::UploadRing::kConstantBufferAlignment);
            std::memcpy(allocation.cpu, &deferredConstants, sizeof(deferredConstants));
            deferredConstantsAddress = allocation.gpu;
            // RT 섀도우 (M6-3, 결정 0045): 설정이 RT이고 이 프레임에 TLAS가 있으면. 없으면(BLAS 없이 로드) CSM으로 그린다.
            rtShadows = m_deferred->RayTracedShadows() && tlasFrame.tlas && !rtViewRequested && view.cameraFovY > 0.0f;
            if (m_deferred->RayTracedShadows() && !tlasFrame.tlas)
            {
                ++m_rtShadowFallbackFrames;
                if (!m_rtShadowFallbackLogged)
                {
                    m_rtShadowFallbackLogged = true;
                    Log::Warning("RT shadows: no TLAS at frame {} (scene loaded without BLAS?), drawing cascaded shadow maps", m_frameIndex);
                }
            }
            // RT 반사 (M6-4, 결정 0046): 설정이 RT이고 이 프레임에 TLAS가 있으면. 없으면 반사 없이 (고정 앰비언트) 그린다.
            const bool reflectionsRequested = UsesRayTracedReflections(m_features) && m_rtPasses != nullptr && !rtViewRequested;
            rtReflections = reflectionsRequested && tlasFrame.tlas && view.cameraFovY > 0.0f;
            if (reflectionsRequested && !tlasFrame.tlas)
            {
                ++m_rtReflectionFallbackFrames;
                if (!m_rtReflectionFallbackLogged)
                {
                    m_rtReflectionFallbackLogged = true;
                    Log::Warning("RT reflections: no TLAS at frame {} (scene loaded without BLAS?), drawing without reflections", m_frameIndex);
                }
            }
            if (rtReflections)
            {
                rtReflectionConstants = UploadRtReflectionConstants(view, deferredConstants, height, dynamicObjectBuffer, skinnedObjectBuffer, tlasFrame);
                // 반사 디노이즈 (M6-5, 결정 0047). history는 반사 텍스처 크기(화면 >> shift)다. 앞 프레임에 썼고, 카메라가 이어지고,
                // 반사·디노이즈 설정이 그대로일 때만 앞 history를 읽는다. 크기·수명 방식이 바뀌면 Prepare가 다시 만든다.
                denoiseMode = m_denoise ? ResolveRtDenoiseMode(m_features.reflections) : RtDenoiseMode::Off;
                if (denoiseMode != RtDenoiseMode::Off)
                {
                    const uint32_t shift = m_features.reflections.resolution == RtReflectionResolution::Half ? 1u : 0u;
                    const uint32_t step = 1u << shift;
                    const uint32_t slots = m_features.reflections.denoise.history == RtDenoiseHistory::Pair ? 2u : 1u;
                    const bool existed = m_denoiseHistory.Prepare((width + step - 1) >> shift, (height + step - 1) >> shift, slots);
                    const bool written = existed && m_frameIndex > 0 && m_denoiseHistory.WrittenInFrame(m_frameIndex - 1);
                    const DenoiseMath::ResetReason reason =
                        DenoiseMath::HistoryResetReason(existed, written, view.cameraCut, m_denoiseSettingsChanged);
                    denoiseHistoryValid = reason == DenoiseMath::ResetReason::None;
                    if (!denoiseHistoryValid)
                    {
                        ++m_denoiseResets[static_cast<size_t>(reason)];
                        if (m_denoiseResetLogs < 16)
                        {
                            ++m_denoiseResetLogs;
                            Log::Info("Reflection denoise history reset at frame {} ({})", m_frameIndex, DenoiseMath::ResetReasonName(reason));
                        }
                    }
                    ++m_denoiseFrames;
                    denoiseConstants = UploadDenoiseConstants(view, deferredConstants, width, height, denoiseHistoryValid);
                }
            }
            if (rtShadows)
            {
                UploadRtShadowConstants(view, height, shadowFrame);
            }
            else if (m_deferred->ShadowsEnabled() && view.cameraFovY > 0.0f)
            {
                UploadShadowConstants(view, constants, shadowFrame);
            }
            if (temporal)
            {
                TemporalPasses::Constants temporalConstants;
                temporalConstants.inverseViewProjection = deferredConstants.inverseViewProjection;
                temporalConstants.viewProjection = view.viewProjection;
                temporalConstants.previousViewProjection = view.previousViewProjection;
                temporalConstants.blend = m_features.taa.blend;
                temporalConstants.historyValid = historyValid ? 1u : 0u;
                temporalConstants.clamp = static_cast<uint32_t>(m_features.taa.clamp);
                temporalConstants.historyFilter = static_cast<uint32_t>(m_features.taa.historyFilter);
                temporalConstants.dilate = m_features.taa.dilate ? 1u : 0u;
                temporalConstants.lumaWeight = m_features.taa.lumaWeight ? 1u : 0u;
                temporalConstants.reconstruction = m_features.taa.reconstruction ? 1u : 0u;
                temporalConstants.reversedZ = m_deferred->ReversedZ() ? 1u : 0u;
                temporalConstants.jitterX = jitter.x;
                temporalConstants.jitterY = jitter.y;
                const RHI::UploadRing::Allocation temporalAllocation =
                    m_uploadRing->Allocate(sizeof(temporalConstants), RHI::UploadRing::kConstantBufferAlignment);
                std::memcpy(temporalAllocation.cpu, &temporalConstants, sizeof(temporalConstants));
                temporalConstantsAddress = temporalAllocation.gpu;
            }
        }
    }

    // 설정 변경은 이 프레임까지만 본다 (디노이즈를 하지 않은 프레임이면 다음 디노이즈 프레임이 "앞 프레임에 쓰지 않음"으로 버린다).
    m_denoiseSettingsChanged = false;

    ID3D12GraphicsCommandList* list = nullptr;
    const bool capture = !m_capturePath.empty();
    RHI::GpuResource captureReadback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT captureFootprint{};
    {
        PROFILE_SCOPE("Record");
        list = m_context->Begin(slot);
        // bindless 힙. DIRECTLY_INDEXED 루트 시그니처를 묶기 전에 묶여 있어야 한다. 프레임 내내 이 힙 하나다 (결정 0018).
        ID3D12DescriptorHeap* heaps[] = { m_bindlessHeap->Native() };
        list->SetDescriptorHeaps(1, heaps);
        m_gpuTimer->BeginFrame(slot, m_frameIndex);
        // 프레임 전체 구간. 리스트의 첫 명령부터 resolve 앞의 마지막 명령까지다.
        const uint32_t frameScope = m_gpuTimer->BeginScope(list, "Frame");
        {
            // GPU 이벤트는 command list를 닫기 전에 끝나야 하므로 블록으로 감싼다.
            PIX_GPU_SCOPE(list, RHI::PixColor::Frame, "Frame %llu", m_frameIndex);

            FrameGraphInputs inputs;
            inputs.backBuffer = backBuffer;
            inputs.backBufferIndex = index;
            inputs.rtv = rtv;
            inputs.width = width;
            inputs.height = height;
            inputs.drawScene = drawScene;
            inputs.drawMode = view.drawMode;
            inputs.objectCount = objectCount;
            inputs.frameConstants = frameConstantsAddress;
            inputs.objectBuffer = objectBuffer;
            inputs.dynamicObjectBuffer = dynamicObjectBuffer;
            inputs.skinnedObjectBuffer = skinnedObjectBuffer;
            inputs.objectMotion = objectMotionPass;
            inputs.ui = ui;
            inputs.capture = capture;
            inputs.deferred = deferred;
            inputs.deferredConstants = deferredConstantsAddress;
            inputs.cascades = shadowFrame.cascades;
            inputs.shadowConstants = shadowFrame.constants;
            std::copy(std::begin(shadowFrame.cascadeFrameConstants), std::end(shadowFrame.cascadeFrameConstants),
                std::begin(inputs.cascadeFrameConstants));
            inputs.taa = taa;
            inputs.historyValid = historyValid;
            inputs.motionView = motionView;
            inputs.temporalConstants = temporalConstantsAddress;
            inputs.tlas = tlasFrame.tlas;
            inputs.tlasAction = tlasFrame.tlasAction;
            inputs.tlasAllowUpdate = tlasFrame.tlasAllowUpdate;
            inputs.tlasInstances = tlasFrame.tlasInstances;
            inputs.tlasInstanceCount = tlasFrame.tlasInstanceCount;
            inputs.tlasDynamic = tlasFrame.tlasDynamic;
            inputs.tlasCubeInstances = tlasFrame.tlasCubeInstances;
            inputs.tlasSkinnedInstances = tlasFrame.tlasSkinnedInstances;
            inputs.tlasSkinned = tlasFrame.tlasSkinned;
            inputs.rtView = tlasFrame.rtView;
            inputs.rtViewConstants = tlasFrame.rtViewConstants;
            inputs.rtShadows = rtShadows;
            inputs.rtShadowMask = rtShadows && m_deferred->RtShadowMaskPass();
            inputs.rtReflections = rtReflections;
            inputs.rtReflectionInLighting = rtReflections && m_deferred->LightingComposesReflections();
            inputs.rtReflectionView = rtReflections && m_features.debugView == DebugView::Reflection;
            inputs.rtReflectionShift = m_features.reflections.resolution == RtReflectionResolution::Half ? 1u : 0u;
            inputs.rtReflectionConstants = rtReflectionConstants;
            inputs.rtDenoise = denoiseMode;
            inputs.rtDenoiseHistory = m_features.reflections.denoise.history;
            inputs.rtDenoiseSpatialPasses = denoiseMode == RtDenoiseMode::Full ? m_features.reflections.denoise.spatialPasses : 0u;
            inputs.rtDenoiseHistoryValid = denoiseHistoryValid;
            inputs.rtDenoiseConstants = denoiseConstants;
            captureReadback = RecordFrameGraph(list, inputs, timing, captureFootprint);
            if (taa)
            {
                // 이번 프레임이 Current()를 썼다. 다음 프레임은 그것을 앞 history로 읽는다.
                m_history.MarkWritten(m_frameIndex);
            }
            if (denoiseMode != RtDenoiseMode::Off)
            {
                m_denoiseHistory.MarkWritten(m_frameIndex);
            }
        }
        m_gpuTimer->EndScope(list, frameScope);
        m_gpuTimer->EndFrame(list);
        m_context->End();
    }

    {
        PROFILE_SCOPE("Execute");
        timing.submitQpc = Clock::Now();
        m_directQueue->Execute(list);
        // 이 슬롯의 할당기는 이 값이 완료된 뒤에만 다시 쓴다 (fif 프레임 뒤의 BeginFrame).
        m_slotFenceValues[slot] = m_directQueue->Signal();
        // 이번 프레임에 쓴 업로드 링 영역도 같은 값에 묶는다.
        m_uploadRing->Commit(m_slotFenceValues[slot]);
        // 지난 Commit 뒤에 지연 삭제 큐에 넣은 것도 같은 값에 묶는다 (결정 0015).
        m_releaseQueue->Commit(m_slotFenceValues[slot], m_frameIndex);
        if (m_releaseTestFrameIndex != RHI::DescriptorHeap::kInvalidIndex)
        {
            m_releaseTestIndexFence[m_releaseTestFrameIndex] = m_slotFenceValues[slot];
            m_releaseTestFrameIndex = RHI::DescriptorHeap::kInvalidIndex;
        }
        if (m_releaseTestUnsafe)
        {
            // 시험용 틀린 코드: 제출 직후에 방금 Signal한 값을 "완료 값"으로 넘겨 회수한다. GPU는 이 프레임을 아직 돌고 있다.
            // 큐는 파괴 직전에 실제 완료 값을 다시 읽어 위반을 잡고, GPU를 기다린 뒤 파괴한다 (종료 코드 2).
            m_releaseQueue->Retire(m_directQueue->LastSignaledValue(), m_frameIndex);
        }
        if (capture)
        {
            WriteCapture(std::move(captureReadback), captureFootprint, m_slotFenceValues[slot]);
        }
        if (skinnedCount > 0)
        {
            // --skinning-verify 프레임이면 GPU를 기다려 풀을 CPU 기준과 비교한다.
            m_skinning->FinishFrame(*m_directQueue, m_slotFenceValues[slot], *m_releaseQueue);
        }
    }
    m_timingPending[m_frameIndex % kTimingRingSize] = true;

    {
        PROFILE_SCOPE("Present");
        PIX_CPU_SCOPE(RHI::PixColor::Present, "Present");
        const int64_t presentStart = Clock::Now();
        m_swapChain->Present(m_vsync);
        timing.presentTicks = Clock::Now() - presentStart;
        const uint32_t presentId = m_swapChain->LastPresentId();
        timing.presentId = presentId != 0 ? (static_cast<uint64_t>(m_swapChainGeneration) << 32) | presentId : 0;
    }
    PROFILE_FRAME_MARK();

    // 렌더 쪽 시간 (M3-2). 이 묶음에서 RenderFrame까지의 실행 + 앞 묶음들(flush)의 실행 + BeginFrame의 대기 밖 일.
    const int64_t frameEnd = Clock::Now();
    timing.renderWorkTicks = m_frameExecuteTicks + (m_commandBatchStart != 0 ? frameEnd - m_commandBatchStart : 0) + m_beginFrameWorkTicks;
    timing.renderIdleTicks = m_frameIdleTicks;
    m_frameExecuteTicks = 0;
    m_frameIdleTicks = 0;
    m_beginFrameWorkTicks = 0;
    m_renderFrameEnd = frameEnd;

    ++m_stats.frames;
    m_frameBegun = false;
    ++m_frameIndex;
}
