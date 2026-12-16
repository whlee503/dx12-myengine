#pragma once

#include "Core/ThreadCheck.h"
#include "RHI/CommandContext.h"
#include "RHI/CommandQueue.h"
#include "RHI/DebugLayer.h"
#include "RHI/DeferredRelease.h"
#include "RHI/DescriptorHeap.h"
#include "RHI/Device.h"
#include "RHI/GpuAllocator.h"
#include "RHI/GpuTimer.h"
#include "RHI/SwapChain.h"
#include "RHI/UploadRing.h"
#include "Renderer/DeferredPasses.h"
#include "Renderer/DenoisePasses.h"
#include "Renderer/DynamicRayTracingGeometry.h"
#include "Renderer/FrameTiming.h"
#include "Renderer/GpuScene.h"
#include "Renderer/GpuSkinning.h"
#include "Renderer/ImGuiPass.h"
#include "Renderer/Mesh.h"
#include "Renderer/MeshPass.h"
#include "Renderer/MipGenPass.h"
#include "Renderer/RayTracingPasses.h"
#include "Renderer/RayTracingScene.h"
#include "Renderer/RenderCommands.h"
#include "Renderer/RenderFeatures.h"
#include "Renderer/SceneProxy.h"
#include "Renderer/SceneView.h"
#include "Renderer/SkinnedBlas.h"
#include "Renderer/SyntheticGraph.h"
#include "Renderer/TemporalPasses.h"
#include "Renderer/TransientBackend.h"
#include "RenderGraph/RenderGraph.h"
#include "RenderGraph/TransientAllocator.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

struct ImDrawData;

namespace Asset
{
    struct Scene;
}

struct RendererDesc
{
    HWND hwnd = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    bool enableDebugLayer = false;
    bool enableGpuBasedValidation = false;
    bool vsync = true;
    // 1 ~ Renderer::kMaxFramesInFlight. 1은 M0(프레임마다 GPU 완료 대기)와 같은 대조군이다.
    uint32_t framesInFlight = 2;
    // 업로드 링 용량. 프레임마다 (프레임 상수 256B + 오브젝트 80B × 수)가 fif + 1프레임 동안 머문다 (결정 0008).
    uint64_t uploadRingBytes = 8ull * 1024 * 1024;
    // ImGui DX12 백엔드를 만든다. ImGui 컨텍스트가 먼저 있어야 한다 (결정 0011).
    bool enableUi = false;
    // GPU 메모리 배치 방식 (결정 0014). 비교 측정용으로 --gpu-alloc으로 바꾼다.
    RHI::AllocationMode allocationMode = RHI::AllocationMode::Default;
    // 지연 삭제 시험 (결정 0015). N프레임마다 작은 버퍼(4KiB, 256KiB 번갈아)를 만들어 그 프레임에서 복사 대상으로 쓰고,
    // 제출하기 전에 지연 삭제 큐로 넘긴다. 디스크립터 범위 하나도 함께 넘긴다. 0이면 끈다.
    uint32_t releaseTestInterval = 0;
    // 시험용 틀린 코드: 제출 직후 방금 Signal한 값을 완료 값으로 넘겨 회수한다. 큐의 검사가 위반을 잡는지 확인한다 (종료 코드 2).
    bool releaseTestUnsafe = false;
    // bindless 힙(shader-visible CBV/SRV/UAV)의 디스크립터 수 (결정 0017).
    uint32_t bindlessHeapCapacity = 65536;
    // ImGui 텍스처 SRV를 bindless 힙에 둔다. false면 ImGui 전용 힙 (결정 0011, 0018의 비교용 --imgui-heap separate).
    bool imguiSharedHeap = true;
    // render graph transient aliasing (결정 0028). false면 transient마다 따로 메모리를 잡는다 (--graph-aliasing off, 비교용).
    bool graphAliasing = true;
    // 측정용 합성 그래프 (--graph-synthetic): M5 모양의 transient와 값싼 패스를 프레임 그래프에 더한다. 화면은 바뀌지 않는다.
    bool graphSynthetic = false;
    // 비어 있지 않으면 그래프 구조를 Graphviz dot으로 한 번 쓴다 (--graph-dot, M4-4): 프레임 kGraphDotFrame의 프레임 그래프를
    // "<경로>_frame.dot"에, 패스가 있는 첫 업로드 제출의 로드 그래프를 "<경로>_load.dot"에. 렌더링은 바뀌지 않는다.
    std::filesystem::path graphDotPath;
    // 렌더링 기능 (M5-1, RenderFeatures.h). 디퍼드 경로는 glTF 씬을 그릴 때만 쓴다. 큐브 장면은 언제나 포워드다.
    RenderFeatures features;
    // 측정용 TLAS 인스턴스 복제와 움직임 (M6-2, 결정 0043). 화면에는 나오지 않는다.
    TlasTestOptions tlasTest;
    // 스킨드 프록시의 스키닝 (M10-2, 결정 0070~0073): 위치(--skinning), 스킨드 모션(--skinned-motion), 검사 프레임(--skinning-verify).
    SkinningOptions skinning;
};

// 씬 재로드 누수 확인(M2-5)용 자원 상태 한 장. 프레임 사이에 찍는다.
struct ResourceSnapshot
{
    RHI::GpuAllocator::MemoryStats memory;
    RHI::DescriptorHeap::Stats descriptors;
    // 지연 삭제 큐에 남은 항목 수와 그 GpuResource 바이트.
    uint64_t releasePending = 0;
    uint64_t releasePendingBytes = 0;
};

// 업로드 링 상태 (통계 패널용).
struct UploadRingStatus
{
    RHI::UploadRing::Stats stats;
    uint64_t capacity = 0;
    uint64_t inUseBytes = 0;
};

// 렌더 쪽 상태 한 장 (통계 패널, 창 제목). 렌더 쪽이 묶음을 실행할 때마다 만들어 RenderThread의 우편함에 넣는다 (M3-2).
struct RenderStatus
{
    // 다음에 그릴 프레임 번호.
    uint64_t frameIndex = 0;
    uint32_t framesInFlight = 0;
    bool vsync = false;
    uint32_t proxies = 0;
    UploadRingStatus uploadRing;
    RHI::DescriptorHeap::Stats descriptors;
};

// Renderer::Shutdown의 결과. 렌더 쪽에서 정리하고 게임 쪽이 flush 뒤에 읽는다 (M3-2).
struct RendererShutdownResult
{
    bool done = false;
    RHI::DebugLayer::Summary validation;
    // 지연 삭제 큐의 전체 합계 (위반 수 확인용).
    RHI::DeferredReleaseQueue::Stats releaseTotal;
};

// back buffer와 깊이 버퍼를 clear하고, 씬 프록시를 메시 패스로 그린 뒤 present한다.
//
// 게임 쪽과의 경계 (M3-1, M3-2, 결정 0021, 0022, 0023)
// - 게임 쪽(App)은 RenderCommands로 명령을 넣는다. 렌더 쪽 함수(RenderFrame, 프록시, 씬 로드, 크기·fif 변경, UI 텍스처,
//   자원 상태, Shutdown)는 private이고 ExecuteCommands가 큐를 비울 때만 불린다. 명령은 게임 쪽 데이터의 복사본을 들고 온다.
// - 오브젝트 데이터는 렌더 쪽 SceneProxyTable에 산다. 게임 쪽이 만들고, 바뀐 것만 갱신하고, 파괴한다.
// - 렌더 쪽 함수는 소유 스레드 하나에서만 불린다 (단일 스레드 모드는 메인, 렌더 스레드 모드는 렌더 스레드). debug와 profile에서
//   THREAD_CHECK로 검사한다 (Core/ThreadCheck.h). 지연 삭제 큐와 bindless 힙도 같은 소유자를 갖는다 (BindOwnerThread).
// - BeginFrame, 통계 꺼내기(TakeCompletedFrames, TakeDisplaySamples, GetStatus)는 RenderThread(Renderer/RenderThread.h)가
//   소유 스레드에서 부르고, 게임 쪽에는 잠금 있는 우편함으로 넘긴다.
//
// 프레임 데이터 (결정 0007, 0008)
// - 프레임 상수와 오브젝트 배열은 프레임마다 업로드 링(RHI::UploadRing)에 쓰고 루트 CBV/SRV로 넘긴다.
// - 링 영역은 제출 직후 그 프레임의 펜스 값에 묶이고, BeginFrame에서 슬롯 펜스를 기다린 뒤 회수한다.
// - 메시(큐브)는 Initialize에서 링을 거쳐 DEFAULT 힙 버퍼로 한 번 올린다.
//
// frames-in-flight(fif) 구조 (결정 0004)
// - 프레임 슬롯이 fif개 있고, 슬롯마다 커맨드 할당기(RHI::CommandContext)와 펜스 값이 있다.
// - 프레임 시작(BeginFrame)에서 두 가지를 기다린다.
//   1. swapchain의 frame latency waitable. 최대 프레임 지연을 fif로 두므로 DXGI 큐에도 fif개까지만 쌓인다.
//   2. 이번 슬롯의 펜스 값. 슬롯을 마지막으로 쓴 프레임(fif 프레임 전)의 GPU 작업이 끝났는지.
// - BeginFrame은 메시지 처리와 입력 샘플링 앞에서 부른다. 기다린 시간이 입력→화면 지연에 들어가지 않게 하기 위해서다.
//   렌더 스레드 모드에서는 렌더 스레드가 다음 묶음을 기다리기 전에 부른다 (RenderThread).
//
// 프레임 시간 (결정 0006)
// - 프레임마다 GPU timestamp(RHI::GpuTimer)를 남긴다. 슬롯 펜스를 기다린 뒤 그 슬롯이 fif 프레임 전에 남긴 결과를 읽는다.
// - 결과를 읽은 프레임은 CPU 쪽 시간과 합쳐 FrameTiming으로 내놓는다. TakeCompletedFrames로 가져간다.
//
// 입력→화면 지연 (결정 0010)
// - App이 메시지(입력) 처리를 끝낸 시각을 프레임 명령(FrameDesc::inputSampleQpc)으로 넘긴다. 그 프레임의 GPU "Frame" 구간 끝까지가 지연이다.
// - present가 화면에 나간 시각(DXGI 프레임 통계)은 BeginFrame에서 모아 TakeDisplaySamples로 내놓는다.
//
// glTF 씬 (M2-4, 결정 0019): LoadScene 명령이 씬 전체를 GPU로 올리고(동기, GPU 완료까지 기다린다) SceneView::drawScene이면
// 큐브 대신 그린다. UnloadScene 명령은 리소스와 bindless 인덱스를 지연 삭제 큐로 넘긴다. GPU가 아직 그 씬을 그리는 중이어도
// 되고, 재로드(UnloadScene → LoadScene)는 프레임 사이에서 한다 (M2-5, App의 --scene-reload). 게임 쪽은 로드 명령을 넣고
// FlushRenderingCommands로 끝까지 기다린다 (UE FlushRenderingCommands).
//
// render graph (M4-2, 결정 0026, 0027): 프레임 패스(Clear, 시험 복사, Mesh, UI, Capture)는 RenderFrame이 그래프(RG::RenderGraph)에
// 선언하고, 컴파일하고, 같은 커맨드 리스트에 실행한다. back buffer(PRESENT), readback 버퍼(COPY_DEST),
// 시험 버퍼(COMMON)는 import한다. 배리어는 그래프가 넣는다. 씬 텍스처, 메시 버퍼, 업로드 링은 로드 뒤 상태가 바뀌지 않으므로
// 그래프 밖에 고정 상태로 둔다 (0027). 그래프는 렌더러가 하나 가지고 프레임마다 Reset한다. 소유 스레드는 렌더러와 같다.
// transient (M4-3, 결정 0028, 0029): 깊이 버퍼는 그래프 transient다. 메모리는 RG::TransientAllocator가 수명으로 배치하고
// (aliasing), TransientBackend가 D3D12MA 힙 하나 위에 placed resource와 뷰(RTV/DSV 힙, bindless 인덱스)를 만든다. 크기 변경은
// 그래프 desc만 바뀐다 (Resize가 힙과 캐시를 놓고 다음 프레임이 새 크기로 만든다).
// 로드 시점 패스(MipGen, 업로드 뒤 상태 전이)는 로드 그래프(m_loadGraph)가 업로드 제출마다 같은 리스트에 기록한다 (M4-3).
// 디퍼드 경로 (M5-1, 결정 0033, 0034): 씬을 그리고 RendererDesc::features.renderPath가 Deferred(기본)면 Clear, Mesh 대신
// GBuffer(transient GBuffer0~2 + 깊이) → Lighting(transient SceneColorHDR) → Tonemap(back buffer) → UI. 큐브 장면과
// Forward는 M4 경로 그대로다.
// 모션 벡터와 TAA (M5-4, 결정 0039, 0040): Lighting → MotionVectors(transient Velocity) → TemporalAA(영속 history 쌍을 import,
// TemporalHistory) → Tonemap(새 history를 읽는다). jitter는 G-buffer의 viewProjection에만 넣는다 (SceneView::viewProjection은
// jitter 없는 값, 캐스케이드는 cameraView로 정한다).
//
// UI (결정 0011, 0023): 프레임 명령에 ImGui 그리기 데이터의 복사본(UiDrawSnapshot)을 넘기면 메시 패스 뒤, present 배리어
// 앞에 그린다. ImGui 텍스처 요청은 UpdateUiTextures 명령이 처리한다. 렌더 쪽은 ImGui 컨텍스트의 그리기 상태를 읽지 않는다.
//
// bindless (결정 0017, 0018)
// - shader-visible CBV/SRV/UAV 힙 하나(RHI::DescriptorHeap)를 프레임 시작에 SetDescriptorHeaps로 묶는다. 셰이더는
//   ResourceDescriptorHeap[index]로 읽는다. 인덱스 해제는 지연 삭제 큐를 거친다.
// - 오브젝트 배열은 업로드 링 전체를 덮는 고정 ByteAddressBuffer SRV 하나 + 바이트 오프셋(루트 상수)으로 가리킨다.
//   프레임마다 새 디스크립터를 만들지 않는다.
//
// GPU 메모리와 수명 (결정 0014, 0015)
// - 버퍼와 텍스처는 RHI::GpuAllocator(D3D12MA)로 만든다. 업로드 링만 committed로 고정한다.
// - GPU가 쓰고 있을 수 있는 리소스와 디스크립터는 RHI::DeferredReleaseQueue에 넘긴다. 업로드 링과 같은 펜스 값에 묶이고
//   (RenderFrame의 제출 직후 Commit), BeginFrame에서 슬롯 펜스를 기다린 직후 큐 완료 값으로 회수된다.
// - 크기 변경, fif 변경, 종료는 Flush 뒤라 큐에 남은 것을 모두 바로 파괴한다 (ReleaseAllAfterFlush).
//
// 정의 파일 (결정 0048): 선언은 이 헤더 하나이고, 멤버 정의는 책임별 .cpp로 나뉜다.
// - Renderer.cpp: 생성과 종료 (Initialize, CreateFrameResources, CreateSceneResources, UpdateUiTextures, Shutdown)
// - RendererFrameBegin.cpp: 프레임 시작 (MarkFrame, BeginFrame, ExecuteCommands)
// - RendererFrame.cpp: 프레임 기록·제출·present (RenderFrame)
// - RendererFrameGraph.cpp: 프레임 그래프 기록 (RecordFrameGraph, GraphPassScopes, LoadPassScopes)
// - RendererDeferred.cpp: 디퍼드 경로 패스 선언 (DeclareDeferredPasses)
// - RendererPassConstants.cpp: 패스 상수 업로드 (UploadShadowConstants, UploadRt*Constants, UploadDenoiseConstants)
// - RendererRayTracing.cpp: TLAS 프레임 준비 (PrepareTlas, DeclareTlasPass)
// - RendererSettings.cpp: 실행 중 설정 변경 (Resize, SetFramesInFlight, SetRenderFeatures)
// - RendererScene.cpp: 씬과 프록시 (LoadScene, UnloadScene, Create/Update/DestroyProxies)
// - RendererStats.cpp: 통계와 로그 (Collect*GpuResults, Take*, Get*, Log*)
// - RendererDiagnostics.cpp: 캡처와 지연 삭제 시험 (WriteCapture, CreateCaptureReadback, PrepareReleaseTest)
// 둘 이상의 파일이 쓰는 내부 상수·함수는 RendererInternal.h에 둔다.
class Renderer
{
public:
    static constexpr uint32_t kMaxFramesInFlight = RHI::SwapChain::kMaxFrameLatency;
    // 깊이 (그래프 transient "Depth"). 범위 [0, 1], near → 0 (결정 0005). 클리어 1.0, 비교 LESS.
    static constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;
    static constexpr float kClearDepth = 1.0f;
    // transient 뷰 힙 크기 (결정 0029). 캐시한 transient마다 밉 수만큼 쓴다.
    static constexpr uint32_t kTransientRtvCapacity = 256;
    static constexpr uint32_t kTransientDsvCapacity = 64;
    // --graph-dot가 프레임 그래프를 쓰는 프레임 (첫 프레임들의 활성화 배리어가 지난 평소 모양).
    static constexpr uint64_t kGraphDotFrame = 10;
    static_assert(kMaxFramesInFlight <= RHI::GpuTimer::kMaxSlots);

    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Initialize를 부른 스레드가 렌더 쪽 소유자가 된다.
    bool Initialize(const RendererDesc& desc);
    // Initialize 뒤, Shutdown 전.
    bool IsInitialized() const { return m_device != nullptr; }

    // 지금 스레드를 렌더 쪽 소유자로 정한다 (Renderer, 지연 삭제 큐, bindless 힙). 렌더 스레드가 시작할 때 부른다.
    // 넘겨주는 스레드와 이미 동기화된 자리(스레드 시작)에서만 부른다.
    void BindOwnerThread();

    // 다음 프레임의 슬롯과 present 자리가 빌 때까지 기다린다. Shutdown 뒤에는 아무것도 하지 않는다.
    // 이미 기다리고 아직 RenderFrame 명령을 실행하지 않았으면 아무것도 하지 않는다 (최소화 중 반복 호출 등).
    void BeginFrame();

    // 렌더 쪽 진입점 (M3-1, 결정 0021). 게임 쪽이 RenderCommands로 넣은 명령을 넣은 순서대로 실행하고 큐를 비운다.
    // 단일 스레드 모드에서는 게임 프레임 끝과 FlushRenderingCommands에서 메인 스레드가, 렌더 스레드 모드에서는 렌더 스레드가
    // 부른다 (RenderThread). idleTicks는 렌더 스레드가 이 묶음을 기다린 시간이다 (프레임 기록 renderIdleTicks에 더한다).
    void ExecuteCommands(RenderCommandQueue& queue, int64_t idleTicks = 0);

    // GPU 결과까지 나온 프레임 기록을 out으로 옮긴다 (out은 먼저 비운다). 프레임 번호 순서다.
    void TakeCompletedFrames(std::vector<FrameTiming>& out);

    // 화면에 나간 시각을 알아낸 present들을 out으로 옮긴다 (out은 먼저 비운다).
    void TakeDisplaySamples(std::vector<DisplaySample>& out);

    // 렌더 쪽 상태 한 장 (통계 패널, 창 제목용).
    RenderStatus GetStatus() const;

    // GPU 완료를 기다리고 RHI 객체를 모두 해제한다. debug layer가 켜져 있으면 남은 객체 보고까지 포함한 결과를 돌려준다.
    // 아직 내놓지 않은 프레임 기록은 완료 목록에 넣으므로, 이 뒤에도 TakeCompletedFrames로 가져갈 수 있다.
    // 게임 쪽은 RenderCommands::Shutdown 명령으로 부른다. 소멸자도 부른다 (이미 정리했으면 아무것도 하지 않는다).
    RendererShutdownResult Shutdown();

    // 할당 비용 측정(--alloc-bench)이 같은 device로 자기 할당기를 만들 때 쓴다. 렌더 스레드를 띄우기 전에만 쓴다.
    RHI::Device* Device() const { return m_device.get(); }

private:
    friend class RenderCommands;

    // ---- 렌더 쪽 명령 (RenderCommands가 큐에 넣고 ExecuteCommands 안에서만 불린다) ----

    // 기록, 제출, present. BeginFrame()을 하지 않았으면 여기서 한다.
    // 오브젝트 배열은 프록시 테이블(씬을 그리면 Scene 목록, 아니면 Cube 목록)을 업로드 링으로 복사한다.
    // frame.ui가 nullptr이 아니면 메시 패스 뒤에 그린다 (게임 쪽이 복사한 ImGui 그리기 데이터).
    void RenderFrame(const FrameDesc& frame);

    // 모든 슬롯의 GPU 작업을 기다린 뒤 back buffer를 다시 만든다.
    void Resize(uint32_t width, uint32_t height);

    // 큐를 비우고 슬롯(할당기)과 swapchain을 새 개수로 다시 만든다. 바꾸기 전 개수의 통계를 로그로 남긴다.
    void SetFramesInFlight(uint32_t count);

    // 렌더링 기능을 바꾼다 (M5-5, 결정 0041). 다음 RenderFrame부터 적용한다. GPU를 기다리지 않는다:
    // PSO가 바뀌면(RenderFeaturesNeedPipelines) 새로 만들고 옛 것은 지연 삭제 큐로 넘긴다. 그래프 모양이 바뀌는 것은 다음 프레임
    // 그래프가 새로 Compile한다. 바뀐 프레임은 FrameTiming::kFlagFeaturesChanged로 측정에서 빠진다.
    void SetRenderFeatures(const RenderFeatures& features);

    // ImGui 텍스처 요청을 DX12 백엔드로 처리한다 (ImGui_ImplDX12_UpdateTexture). 백엔드는 자기 펜스로 GPU를 기다린다.
    void UpdateUiTextures(ImVector<ImTextureData*>* textures);

    UploadRingStatus GetUploadRingStatus() const;
    // 디스크립터 사용 수 (통계 패널용).
    RHI::DescriptorHeap::Stats GetDescriptorStats() const;

    // 지연 삭제 통계를 남기고 전체 합계에 더한 뒤 구간 통계를 비운다. fif 변경, 종료, 씬 재로드 주기마다 부른다.
    void LogReleaseStats(const char* reason);
    // 스키닝 통계 (M10-2): 프레임·프록시·정점 수, 업로드 바이트, Prepare와 CPU 경로의 스키닝·복사 시간, 풀, 검사 결과.
    void LogSkinningStats() const;

    // GPU 메모리(D3D12MA, DXGI), bindless 힙, 지연 삭제 큐의 지금 상태 (씬 재로드 누수 확인, M2-5).
    ResourceSnapshot GetResourceSnapshot() const;

    void CreateProxies(ProxyMesh mesh, std::span<const ProxyId> ids, std::span<const SceneObject> data, uint32_t firstSceneObject);
    void UpdateProxies(std::span<const ProxyId> ids, std::span<const SceneObject> data, bool cut);
    void DestroyProxies(std::span<const ProxyId> ids);
    // 스킨드 메시와 프록시 (M10-2, 결정 0072). 메시는 GpuSkinning이 올리고(GPU 완료까지 기다린다) 번호를 result에 쓴다.
    // 스킨드 프록시는 프록시 표(ProxyMesh::Skinned)와 GpuSkinning 인스턴스 둘에 산다. 파괴는 DestroyProxies, 순간이동·재시작 cut은
    // UpdateProxies(cut)가 함께 한다. 스킨드 프록시는 TLAS에 들어가지 않는다 (M10-3).
    void LoadSkinnedMesh(std::shared_ptr<const Asset::Scene> scene, SkinnedMeshLoadResult& result);
    void UnloadSkinnedMesh(SkinnedMeshId mesh);
    void CreateSkinnedProxies(SkinnedMeshId mesh, std::span<const ProxyId> ids, std::span<const SceneObject> data);
    // palettes는 프록시마다 jointsPerProxy개 (ids 순서).
    void UpdateSkinnedPoses(std::span<const ProxyId> ids, std::span<const Math::Mat4> palettes, uint32_t jointsPerProxy);

    // glTF 씬을 올린다. 이미 있으면 먼저 UnloadScene하고, options.flushPreviousScene(기본)이면 GPU를 기다려 옛 씬을
    // 파괴한 뒤 올린다 (결정 0020). 텍스처 업로드와 밉 생성 방식은 options (결정 0019).
    // 모든 복사와 밉 생성이 GPU에서 끝난 뒤 돌아온다. 실패하면 false이고 씬은 없는 상태다 (큐브 경로).
    // 프레임 사이(RenderFrame 명령 뒤, 또는 BeginFrame 뒤 RenderFrame 명령 앞)에 실행된다.
    // 씬 오브젝트(메시 노드)의 프록시는 게임 쪽이 따로 만든다 (ProxyMesh::Scene).
    bool LoadScene(const Asset::Scene& scene, const SceneUploadOptions& options, SceneUploadStats& stats);
    // 씬의 리소스와 bindless 인덱스를 지연 삭제 큐로 넘긴다. GPU가 아직 그리고 있어도 된다.
    void UnloadScene();

    // render graph 통계 (fif 구간마다, LogGraphStats). QPC tick.
    struct GraphStats
    {
        uint64_t frames = 0;
        uint64_t barriers = 0;
        uint64_t barrierCalls = 0;
        uint32_t barriersMax = 0;
        uint32_t barrierCallsMax = 0;
        uint64_t passes = 0;
        int64_t declareTicks = 0;
        int64_t compileTicks = 0;
        int64_t executeTicks = 0;
        // transient (M4-3)
        uint64_t aliasingBarriers = 0;
        uint64_t discards = 0;
        uint64_t cacheHits = 0;
        uint64_t cacheMisses = 0;
        uint64_t transients = 0;
        uint64_t heapBytesMax = 0;
        uint64_t requiredBytesMax = 0;
        uint64_t unaliasedBytesMax = 0;
    };

    // 그래프 Execute가 패스마다 부른다. 패스 이름으로 Tracy zone, PIX 이벤트, GPU timer 구간을 감싼다.
    // 합성 그래프 패스("Synth."로 시작)는 GPU timer 구간을 패스마다 두지 않고 이어진 것 전체를 "Synthetic" 하나로 잰다
    // (GpuTimer 구간은 프레임당 16개). Execute 뒤 Finish가 열린 구간을 닫는다.
    class GraphPassScopes final : public RG::PassObserver
    {
    public:
        explicit GraphPassScopes(Renderer& renderer) : m_renderer(&renderer) {}
        void ExecutePass(const RG::PassInfo& pass, ID3D12GraphicsCommandList* list, const RG::ExecuteThunk& execute) override;
        void Finish(ID3D12GraphicsCommandList* list);

    private:
        Renderer* m_renderer;
        uint32_t m_groupScope = RHI::GpuTimer::kInvalidScope;
    };

    // 로드 그래프용: Tracy zone과 PIX 이벤트만 (GPU timer는 프레임 슬롯에 묶여 있어 쓰지 않는다. 로드 GPU 시간은 StagingUploader가 잰다).
    class LoadPassScopes final : public RG::PassObserver
    {
    public:
        void ExecutePass(const RG::PassInfo& pass, ID3D12GraphicsCommandList* list, const RG::ExecuteThunk& execute) override;
    };

    // RenderFrame이 그래프에 넘기는 이 프레임의 값.
    struct FrameGraphInputs
    {
        ID3D12Resource* backBuffer = nullptr;
        uint32_t backBufferIndex = 0;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        uint32_t width = 0;
        uint32_t height = 0;
        bool drawScene = false;
        MeshDrawMode drawMode = MeshDrawMode::Instanced;
        uint32_t objectCount = 0;
        D3D12_GPU_VIRTUAL_ADDRESS frameConstants = 0;
        MeshPass::ObjectBuffer objectBuffer;
        // 씬과 같이 그리는 동적 메시 프록시(큐브) 배열 (M9-1, 결정 0050). 씬을 그릴 때만, count가 0이면 그리지 않는다.
        // previousByteOffset은 오브젝트 모션이 쓰는 앞 world 행렬 배열 (결정 0051).
        MeshPass::ObjectBuffer dynamicObjectBuffer;
        // 스킨드 프록시 배열 (M10-2, 결정 0072). 디퍼드 경로에서만, count가 0이면 스키닝 패스도 그리기도 없다.
        MeshPass::ObjectBuffer skinnedObjectBuffer;
        // MotionVectors(깊이 재투영) 뒤에 ObjectMotion 패스를 넣는다 (결정 0051).
        bool objectMotion = false;
        ImDrawData* ui = nullptr;
        // 캡처 프레임이면 readback 버퍼를 만들어 "Capture" 패스를 넣는다. 버퍼는 RecordFrameGraph가 돌려주고 제출 뒤 WriteCapture가 받는다.
        bool capture = false;
        // 디퍼드 경로 (M5-1): 씬을 그리고 RenderPath::Deferred면 Clear, Mesh 대신 GBuffer → Lighting → Tonemap.
        bool deferred = false;
        D3D12_GPU_VIRTUAL_ADDRESS deferredConstants = 0;
        // 캐스케이드 섀도우 (M5-3, 결정 0038). cascades가 0이면 그림자 없음. 캐스케이드마다 메시 패스 프레임 상수(viewProjection이
        // 그 캐스케이드의 섀도우 행렬)를 따로 올린다.
        uint32_t cascades = 0;
        D3D12_GPU_VIRTUAL_ADDRESS shadowConstants = 0;
        D3D12_GPU_VIRTUAL_ADDRESS cascadeFrameConstants[DeferredPasses::kMaxCascades] = {};
        // 모션 벡터와 TAA (M5-4, 결정 0039, 0040). temporalConstants는 TemporalPasses::Constants (업로드 링).
        bool taa = false;
        bool historyValid = false;
        bool motionView = false;
        D3D12_GPU_VIRTUAL_ADDRESS temporalConstants = 0;
        // TLAS (M6-2, 결정 0043, 0044). tlas가 참이면 TLAS를 import하고, action이 Skip이 아니면 TlasBuild 패스를 넣는다.
        // rtView는 RT 디버그 보기 (라이팅·TAA·톤매핑 대신 back buffer에 쓴다).
        bool tlas = false;
        RayTracing::TlasAction tlasAction = RayTracing::TlasAction::Skip;
        bool tlasAllowUpdate = false;
        D3D12_GPU_VIRTUAL_ADDRESS tlasInstances = 0;
        uint32_t tlasInstanceCount = 0;
        // 동적 인스턴스가 있어 TlasBuild가 큐브 BLAS 버퍼도 읽는다 (M9-5, 결정 0064).
        bool tlasDynamic = false;
        // TLAS의 동적 인스턴스 수: 큐브(동적 번호 0..), 스킨드(그 뒤, M10-3 결정 0075). 반사 hit의 동적 인스턴스 표가 이 수만큼이다.
        uint32_t tlasCubeInstances = 0;
        uint32_t tlasSkinnedInstances = 0;
        // 스킨드 BLAS가 TLAS에 들어간다: SkinnedBLAS를 import하고(갱신할 BLAS가 있으면 SkinnedBlasBuild 패스), TlasBuild가 읽는다.
        bool tlasSkinned = false;
        bool rtView = false;
        D3D12_GPU_VIRTUAL_ADDRESS rtViewConstants = 0;
        // RT 섀도우 (M6-3, 결정 0045). 참이면 캐스케이드 대신 TLAS로 그림자를 만든다 (shadowConstants에 RT 값). rtShadowMask면
        // RtShadows 패스가 마스크를 쓰고 Lighting이 읽고, 아니면 Lighting이 TLAS를 바로 읽는다 (inline).
        bool rtShadows = false;
        bool rtShadowMask = false;
        // RT 반사 (M6-4, 결정 0046). 참이면 RtReflections 패스가 반사 텍스처(화면 >> rtReflectionShift)를 쓰고, rtReflectionInLighting이면
        // Lighting이 읽고(라이팅 안 합성), 아니면 ReflectionComposite 패스가 HDR에 더한다. rtReflectionView면 ReflectionView가 덮어쓴다.
        bool rtReflections = false;
        bool rtReflectionInLighting = false;
        bool rtReflectionView = false;
        uint32_t rtReflectionShift = 0;
        D3D12_GPU_VIRTUAL_ADDRESS rtReflectionConstants = 0;
        // RT 반사 디노이즈 (M6-5, 결정 0047). Off가 아니면 RtReflections와 Lighting 사이에 ReflectionTemporal(+ Full이면
        // ReflectionSpatial N번, Copy면 ReflectionHistoryCopy)이 들어가고, 라이팅·반사 보기가 그 결과를 읽는다.
        RtDenoiseMode rtDenoise = RtDenoiseMode::Off;
        RtDenoiseHistory rtDenoiseHistory = RtDenoiseHistory::Pair;
        uint32_t rtDenoiseSpatialPasses = 0;
        bool rtDenoiseHistoryValid = false;
        D3D12_GPU_VIRTUAL_ADDRESS rtDenoiseConstants = 0;
    };

    // fif 값 하나로 실행한 구간의 대기 시간 통계. QPC tick.
    struct FifStats
    {
        uint64_t frames = 0;
        uint64_t waits = 0;
        uint64_t intervals = 0;
        int64_t intervalTicks = 0;
        int64_t latencyWaitTicks = 0;
        int64_t fenceWaitTicks = 0;
        int64_t lastFrameStart = 0;
        // 대기 직후 DXGI 큐에 남은 present 수 (통계를 얻은 프레임만).
        uint64_t queuedSamples = 0;
        uint64_t queuedSum = 0;
        int32_t queuedMax = 0;
    };

    // 제출했지만 GPU 결과를 아직 읽지 않은 프레임 기록을 담는다. fif 상한 + 기록 중인 프레임 하나보다 크면 된다.
    static constexpr uint32_t kTimingRingSize = 8;
    static_assert(kTimingRingSize > kMaxFramesInFlight + 1);

    bool CreateFrameResources(uint32_t width, uint32_t height);
    void ReleaseFrameResources();
    // 메시 패스 PSO와 큐브 메시. 큐브는 업로드 링을 거쳐 슬롯 0의 할당기로 복사를 제출한다.
    bool CreateSceneResources();
    void LogFifStats() const;
    void LogUploadRingStats() const;
    // 이 프레임의 그래프를 선언, 컴파일, 실행한다 (Frame 구간 안). 캡처 프레임이면 readback 버퍼를 돌려준다.
    RHI::GpuResource RecordFrameGraph(ID3D12GraphicsCommandList* list, const FrameGraphInputs& in, FrameTiming& timing,
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT& captureFootprint);
    // 디퍼드 경로의 패스: [ShadowDepth] → GBuffer(타깃 셋 + 깊이 clear와 씬 그리기) → [RtShadows] → [RtReflections] → Lighting
    // → [ReflectionComposite | ReflectionView] → [MotionVectors] → [TemporalAA] → Tonemap(back buffer) 또는 MotionView.
    // 결정 0033, 0034, 0038, 0039, 0040, 0045, 0046.
    // tlas는 이번 프레임에 import한 TLAS (없으면 무효). RT 디버그 보기(in.rtView)는 다른 패스 대신 RtGeometryView 하나만 넣는다.
    void DeclareDeferredPasses(const FrameGraphInputs& in, RG::ResourceHandle back, RG::ResourceHandle depth, RG::ResourceHandle tlas,
        const GpuSkinning::FrameResources& skinned);
    // TLAS (M6-2, 결정 0043): 이번 프레임의 동작을 고르고, 빌드·갱신이면 인스턴스 desc를 업로드 링에 쓴다. in.tlas* 를 채운다.
    // 스킨드 BLAS 통계 로그 (M10-3, 종료 때). 스킨드 프록시가 TLAS에 들어간 적이 없으면 남기지 않는다.
    void LogSkinnedBlasStats() const;
    void PrepareTlas(bool drawScene, std::span<const SceneObject> objects, bool skinnedInTlas, FrameGraphInputs& in);
    // TLAS import와 TlasBuild 패스 (결정 0044). TLAS 핸들을 돌려준다 (TLAS가 없으면 무효).
    RG::ResourceHandle DeclareTlasPass(const FrameGraphInputs& in, RG::ResourceHandle skinnedBlas);
    void LogRayTracingStats() const;
    // 이 프레임의 캐스케이드 섀도우 상수 (M5-3). 업로드 링 주소.
    struct ShadowFrame
    {
        uint32_t cascades = 0;
        D3D12_GPU_VIRTUAL_ADDRESS constants = 0;
        D3D12_GPU_VIRTUAL_ADDRESS cascadeFrameConstants[DeferredPasses::kMaxCascades] = {};
    };
    // 캐스케이드를 계산하고(CascadeShadows) 라이팅의 ShadowConstants와 캐스케이드마다 메시 패스 프레임 상수를 업로드 링에 쓴다.
    void UploadShadowConstants(const SceneView& view, const MeshPass::FrameConstants& sceneConstants, ShadowFrame& out);
    // RT 섀도우 상수 (M6-3, 결정 0045). ShadowConstants의 RT 칸을 채운다 (캐스케이드 0).
    void UploadRtShadowConstants(const SceneView& view, uint32_t height, ShadowFrame& out);
    // RT 반사 상수 (M6-4, 결정 0046). 업로드 링 주소. deferredConstants의 위치 복원·빛·앰비언트 값을 같이 쓴다.
    // dynamicObjects·skinnedObjects는 그 프레임 큐브·스킨드 오브젝트 배열이고, tlasFrame의 동적 인스턴스 수만큼 동적 인스턴스 표를
    // 업로드 링에 쓴다 (M9-5 결정 0064, M10-3 결정 0075). 수가 0이면 표를 쓰지 않는다.
    D3D12_GPU_VIRTUAL_ADDRESS UploadRtReflectionConstants(const SceneView& view, const DeferredPasses::Constants& deferredConstants,
        uint32_t height, const MeshPass::ObjectBuffer& dynamicObjects, const MeshPass::ObjectBuffer& skinnedObjects,
        const FrameGraphInputs& tlasFrame);
    // RT 반사 디노이즈 상수 (M6-5, 결정 0047). 업로드 링 주소.
    D3D12_GPU_VIRTUAL_ADDRESS UploadDenoiseConstants(const SceneView& view, const DeferredPasses::Constants& deferredConstants,
        uint32_t width, uint32_t height, bool historyValid);
    void LogGraphShape(uint64_t frameIndex);
    void LogGraphStats() const;
    void LogTransientLayout(uint64_t frameIndex);
    void LogTransientStats(const char* label) const;
    // releaseTestInterval 프레임마다 버퍼 하나와 그 SRV(bindless 인덱스)를 만들어 바로 지연 삭제 큐로 넘긴다.
    // 이 프레임의 그래프 패스("ReleaseTest")가 그 버퍼에 복사한다. 버퍼는 이 프레임의 펜스 값까지 산다.
    struct ReleaseTestCopy
    {
        ID3D12Resource* buffer = nullptr;
        uint64_t size = 0;
        ID3D12Resource* source = nullptr;
        uint64_t sourceOffset = 0;
    };
    ReleaseTestCopy PrepareReleaseTest();
    void LogDescriptorStats(const char* label) const;
    void LogCalibrationStats() const;
    // back buffer 복사용 readback 버퍼를 만든다 (COPY_DEST). 복사와 전이는 그래프의 "Capture" 패스가 한다. 버퍼는 제출 뒤 WriteCapture에 넘긴다.
    RHI::GpuResource CreateCaptureReadback(ID3D12Resource* backBuffer, D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, uint64_t& totalBytes);
    void WriteCapture(RHI::GpuResource&& readback, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, uint64_t fenceValue);

    FrameTiming& TimingFor(uint64_t frameIndex) { return m_timings[frameIndex % kTimingRingSize]; }
    // 슬롯의 GPU 결과를 읽어 그 프레임 기록을 완료 목록에 넣는다. 슬롯의 GPU 작업이 끝나 있어야 한다.
    void CollectGpuResults(uint32_t slot);
    // Flush 뒤에 모든 슬롯의 결과를 프레임 순서로 읽는다. 슬롯 번호가 바뀌기 전(fif 변경)과 종료 때 쓴다.
    void CollectAllGpuResults();
    // 지금 프레임(BeginFrame을 했으면 그 프레임, 아니면 다음 프레임)에 플래그를 단다.
    void MarkFrame(uint32_t flag);

    // 해제 순서가 중요하므로 Shutdown()에서 명시적으로 역순 해제한다.
    std::unique_ptr<RHI::Device> m_device;
    std::unique_ptr<RHI::CommandQueue> m_directQueue;
    // 할당기는 그것으로 만든 리소스(업로드 링, 깊이 버퍼, 메시)와 지연 삭제 큐보다 나중에 해제한다.
    std::unique_ptr<RHI::GpuAllocator> m_allocator;
    std::unique_ptr<RHI::DeferredReleaseQueue> m_releaseQueue;
    // 해제 함수를 지연 삭제 큐에 등록하므로 큐를 비울 때까지 산다 (Shutdown에서 큐보다 뒤에 놓는다).
    std::unique_ptr<RHI::DescriptorHeap> m_bindlessHeap;
    // 업로드 링 전체를 덮는 ByteAddressBuffer SRV.
    uint32_t m_uploadRingSrv = RHI::DescriptorHeap::kInvalidIndex;
    std::unique_ptr<RHI::GpuTimer> m_gpuTimer;
    std::unique_ptr<RHI::UploadRing> m_uploadRing;
    std::unique_ptr<RHI::CommandContext> m_context;
    std::unique_ptr<RHI::SwapChain> m_swapChain;
    std::unique_ptr<MeshPass> m_meshPass;
    // 디퍼드 경로 PSO (M5-1). 기능 설정은 Initialize에서 정한다 (실행 중 바꾸기는 M5-5).
    RenderFeatures m_features;
    std::unique_ptr<DeferredPasses> m_deferred;
    // 모션 벡터·TAA (M5-4). history 쌍은 씬을 내리거나 크기가 바뀌면 놓는다.
    std::unique_ptr<TemporalPasses> m_temporal;
    TemporalHistory m_history;
    uint32_t m_historyResetLogs = 0;
    // 캐스케이드 분할을 마지막으로 로그에 남긴 값 (반지름이 바뀔 때만 다시 남긴다: 시작, 크기 변경으로 화면 비율이 바뀔 때).
    float m_loggedCascadeRadius = 0.0f;
    // RT 섀도우를 켰지만 TLAS가 없어 CSM으로 그린 프레임 (M6-3). 로그는 설정마다 한 번.
    uint64_t m_rtShadowFallbackFrames = 0;
    bool m_rtShadowFallbackLogged = false;
    // RT 반사를 켰지만 TLAS가 없어 반사 없이 그린 프레임 (M6-4). 로그는 설정마다 한 번.
    uint64_t m_rtReflectionFallbackFrames = 0;
    bool m_rtReflectionFallbackLogged = false;
    // RT 반사 디노이즈 (M6-5, 결정 0047). PSO는 RT 패스와 같이 DXR Tier 1.1에서만 만든다. history는 씬을 내리거나 크기가 바뀌면 놓고,
    // 반사·디노이즈 설정이 바뀌면 다음 디노이즈 프레임에 버린다.
    std::unique_ptr<DenoisePasses> m_denoise;
    DenoiseHistory m_denoiseHistory;
    bool m_denoiseSettingsChanged = false;
    uint32_t m_denoiseResetLogs = 0;
    uint64_t m_denoiseFrames = 0;
    std::array<uint64_t, 5> m_denoiseResets{}; // DenoiseMath::ResetReason마다 (None 자리는 쓰지 않는다)
    std::unique_ptr<GpuMesh> m_cubeMesh;
    std::unique_ptr<MipGenPass> m_mipGenPass;
    std::unique_ptr<GpuScene> m_scene;
    // 렌더 쪽이 소유하는 씬 프록시 (결정 0022).
    SceneProxyTable m_proxies;
    // 스킨드 메시·인스턴스·정점 풀 (M10-2). CreateSceneResources가 만든다.
    SkinningOptions m_skinningOptions;
    std::unique_ptr<GpuSkinning> m_skinning;
    // 씬 TLAS (M6-2, 결정 0043, 0044). DXR Tier 1.1을 지원할 때만 만든다. 구성 번호는 프록시 생성·파괴와 씬 교체에서 늘고,
    // 트랜스폼 표시는 씬 프록시 갱신에서 켠다 (TlasAction을 고르는 입력).
    std::unique_ptr<RayTracingScene> m_rtScene;
    std::unique_ptr<RayTracingPasses> m_rtPasses;
    // 동적 메시 프록시(큐브)의 BLAS와 hit 조회 표 (M9-5, 결정 0064). 씬 BLAS를 만든 LoadScene이 같이 만들고 UnloadScene이 놓는다.
    // 프록시 생성·파괴는 메시 종류와 상관없이 구성 번호를 올리고, 갱신은 world가 실제로 바뀌었을 때만 트랜스폼 표시를 켠다.
    DynamicRayTracingGeometry m_rtDynamic;
    // 스킨드 프록시의 BLAS (M10-3, 결정 0074). 스킨드 프록시가 TLAS에 들어가는 프레임에 PrepareTlas가 준비한다. UnloadScene이 놓는다.
    SkinnedBlas m_skinnedBlas;
    TlasTestOptions m_rtTest;
    RayTracing::TlasState m_tlasState;
    uint64_t m_rtStructureVersion = 1;
    bool m_rtTransformsDirty = false;
    bool m_rtMissingBlasLogged = false;
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> m_rtInstances;
    // ExecuteCommands가 지금 비우는 묶음: 시작 시각, 명령 수, 바이트. RenderFrame이 프레임 기록에 남긴다.
    int64_t m_commandBatchStart = 0;
    uint32_t m_commandBatchCommands = 0;
    uint64_t m_commandBatchBytes = 0;
    // 렌더 쪽 시간 (M3-2). 지난 RenderFrame 뒤로 쌓은 명령 실행 시간, 묶음을 기다린 시간, BeginFrame의 대기 밖 시간.
    // RenderFrame이 그 프레임 기록에 남기고 비운다. m_renderFrameEnd는 이번 묶음에서 RenderFrame이 끝난 시각(없으면 0).
    int64_t m_frameExecuteTicks = 0;
    int64_t m_frameIdleTicks = 0;
    int64_t m_beginFrameWorkTicks = 0;
    int64_t m_renderFrameEnd = 0;
    // 프레임 번호가 게임 쪽 번호(FrameDesc::frameIndex)와 다른 프레임 수 (0이어야 한다).
    uint64_t m_frameIndexMismatches = 0;
    // 렌더 쪽 소유 스레드 (M3-2, 결정 0023).
    ThreadCheck::Owner m_owner;
    // 다음 RenderFrame의 back buffer(UI 포함)를 PNG로 쓴다 (RenderCommands::RequestCapture). 그 프레임은 제출 직후 GPU 완료를 기다린다.
    std::filesystem::path m_capturePath;
    std::unique_ptr<ImGuiPass> m_uiPass;
    // 프레임 그래프 (M4-2). 렌더 쪽 소유 스레드에서만 쓴다 (BindOwnerThread가 함께 넘긴다).
    RG::RenderGraph m_graph;
    GraphPassScopes m_graphScopes{ *this };
    GraphStats m_graphStats;
    // transient 메모리와 뷰 (M4-3, 결정 0028, 0029). RTV/DSV 힙은 CPU 전용 RHI::DescriptorHeap이다 (back buffer RTV는 SwapChain).
    // 해제 함수를 지연 삭제 큐에 등록하므로 큐보다 늦게 놓는다.
    std::unique_ptr<RHI::DescriptorHeap> m_rtvHeap;
    std::unique_ptr<RHI::DescriptorHeap> m_dsvHeap;
    std::unique_ptr<TransientBackend> m_transientBackend;
    RG::TransientAllocator m_transientAllocator;
    uint32_t m_transientLayoutLogs = 0;
    // 로드 그래프 (M4-3). 업로드 제출마다 Reset해 쓴다 (그래프 하나 = 커맨드 리스트 하나).
    RG::RenderGraph m_loadGraph;
    LoadPassScopes m_loadScopes;
    // 측정용 합성 그래프 (--graph-synthetic).
    std::unique_ptr<SyntheticGraph> m_synthetic;
    // 그래프 모양(패스 이름, 배리어 수)이 바뀐 프레임에 로그를 남긴다. 처음 몇 번만.
    uint64_t m_graphShapeHash = 0;
    uint32_t m_graphShapeLogs = 0;
    // 크기 변경 뒤 첫 프레임 그래프의 비용을 한 줄 남긴다 (M4-4, 결정 0028의 크기 변경 비용).
    bool m_resizeGraphPending = false;
    TransientBackend::Stats m_resizeBackendStats;
    // --graph-dot (M4-4). 쓰고 나면 비운다.
    std::filesystem::path m_frameGraphDot;
    std::filesystem::path m_loadGraphDot;

    HWND m_hwnd = nullptr;
    bool m_vsync = true;
    uint32_t m_framesInFlight = 2;
    // 슬롯을 마지막으로 쓴 프레임의 제출 직후 펜스 값. 0이면 기다릴 것이 없다.
    std::array<uint64_t, kMaxFramesInFlight> m_slotFenceValues{};
    bool m_frameBegun = false;
    uint64_t m_frameIndex = 0;
    FifStats m_stats;

    uint32_t m_releaseTestInterval = 0;
    bool m_releaseTestUnsafe = false;
    uint64_t m_releaseTestCount = 0;
    // 시험 SRV 인덱스마다 마지막으로 놓은 프레임의 펜스 값 (0이면 아직 놓지 않았다). 같은 인덱스가 다시 발급될 때
    // 큐의 실제 완료 값이 이 값 이상인지 본다.
    std::vector<uint64_t> m_releaseTestIndexFence;
    uint32_t m_releaseTestFrameIndex = RHI::DescriptorHeap::kInvalidIndex;
    uint64_t m_releaseTestIndexReuses = 0;
    uint64_t m_releaseTestEarlyReuses = 0;
    RHI::DeferredReleaseQueue::Stats m_releaseStatsTotal;

    std::array<FrameTiming, kTimingRingSize> m_timings{};
    // m_timings에서 제출했고 아직 내놓지 않은 항목.
    std::array<bool, kTimingRingSize> m_timingPending{};
    uint32_t m_nextFrameFlags = 0;
    std::vector<FrameTiming> m_completed;

    // swapchain을 새로 만들 때마다 늘린다. present 번호가 swapchain마다 다시 시작하므로 presentId의 상위 32비트로 쓴다.
    uint32_t m_swapChainGeneration = 0;
    // 마지막으로 남긴 표시 시각의 presentId.
    uint64_t m_lastDisplaySampleId = 0;
    std::vector<DisplaySample> m_displaySamples;
};
