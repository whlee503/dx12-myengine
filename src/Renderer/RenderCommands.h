#pragma once

#include "Renderer/GpuScene.h"
#include "Renderer/GpuSkinning.h"
#include "Renderer/RenderCommandQueue.h"
#include "Renderer/RenderFeatures.h"
#include "Renderer/SceneProxy.h"
#include "Renderer/SceneView.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

struct ImTextureData;
template <class T> struct ImVector;
class Renderer;
class UiDrawSnapshot;
struct ResourceSnapshot;
struct RendererShutdownResult;

namespace Asset
{
    struct Scene;
}

using RenderCommandQueue = CommandQueue<Renderer>;

// 프레임 하나를 그리는 명령의 데이터. 값으로 복사해 큐에 들어간다.
struct FrameDesc
{
    SceneView view;
    // 이 프레임의 번호. 게임 쪽(RenderThread)이 프레임 명령을 넣은 순서로 매기고, 렌더 쪽이 자기 번호와 같은지 확인한다.
    uint64_t frameIndex = 0;
    // 입력 샘플링 시각 (결정 0010). 0이면 남기지 않는다. 게임 스레드에서 잰다.
    int64_t inputSampleQpc = 0;
    // 게임 쪽이 이 프레임의 명령을 넣는 데 쓴 시간 (QPC tick, 결정 0021의 측정). 프레임 기록에 그대로 남긴다.
    int64_t commandEnqueueTicks = 0;
    // 게임 스레드 시간 (M3-2). RenderThread::SubmitFrame이 채운다. FrameTiming의 같은 이름 항목으로 남는다.
    bool renderThread = false;
    uint32_t gameLead = 0;
    // 앞섬 대기가 렌더 스레드의 다음 BeginFrame까지 기다렸다 (GameLeadWait::Begun, 결정 0024). 단일 모드는 false.
    bool leadWaitBegun = false;
    int64_t gameStartQpc = 0;
    int64_t gameWorkTicks = 0;
    int64_t gameWaitTicks = 0;
    // ImGui 그리기 데이터의 복사본 (M3-2). 게임 쪽 RenderThread가 갖고, 이 명령이 실행될 때까지 바꾸지 않는다.
    // nullptr이면 UI를 그리지 않는다.
    const UiDrawSnapshot* ui = nullptr;
};

// 씬 로드 명령의 결과. 게임 쪽이 들고 있다가 FlushRenderingCommands 뒤에 읽는다.
struct SceneLoadResult
{
    bool loaded = false;
    SceneUploadStats stats;
};

// 게임 쪽에서 렌더러를 건드리는 유일한 길 (M3-1, 결정 0021, 0022). 함수마다 명령 하나를 큐에 넣는다.
// 명령은 게임 쪽 데이터를 가리키지 않는다. 배열은 큐 아레나로 복사하고, CPU 씬은 shared_ptr로 소유를 나눈다.
// 실행은 렌더 쪽 진입점 Renderer::ExecuteCommands가 프레임의 정해진 자리에서 한다.
//
// 프록시 번호는 여기서 고른다(게임 쪽). 파괴 명령을 넣는 순간 번호를 돌려받으므로, 같은 번호의 새 프록시 생성 명령은
// 언제나 파괴 명령 뒤에 실행된다 (큐가 순서를 지킨다).
//
// 명령을 넣는 큐는 RenderThread가 묶음마다 바꾼다 (SetQueue, M3-2). 프록시 번호 상태는 큐와 상관없이 여기 남는다.
// 결과를 돌려받는 명령(LoadScene, CaptureResourceState, Shutdown)은 게임 쪽 객체에 쓴다. 게임 쪽은 flush 뒤에 읽는다.
class RenderCommands
{
public:
    explicit RenderCommands(RenderCommandQueue& queue) : m_queue(&queue) {}

    RenderCommandQueue& Queue() { return *m_queue; }
    void SetQueue(RenderCommandQueue& queue) { m_queue = &queue; }

    // 프록시 data.size()개를 만든다. 번호는 outIds에 쓴다 (크기가 같아야 한다).
    // mesh가 Scene이면 i번째 프록시의 씬 오브젝트 번호는 firstSceneObject + i다.
    void CreateProxies(ProxyMesh mesh, std::span<const SceneObject> data, std::span<ProxyId> outIds, uint32_t firstSceneObject = 0);
    // ids[i]의 데이터를 data[i]로 바꾼다. 둘 다 복사해 간다. cut이면 이 프레임의 앞 world 행렬도 새 값으로 둔다
    // (순간이동, 재시작: 오브젝트 모션 벡터가 0, M9-1 결정 0051).
    void UpdateProxies(std::span<const ProxyId> ids, std::span<const SceneObject> data, bool cut = false);
    void DestroyProxies(std::span<const ProxyId> ids);

    // 스킨드 메시를 올린다 (M10-2, 결정 0072). result는 flush 뒤에 읽는다 (번호는 렌더 쪽이 정한다).
    void LoadSkinnedMesh(std::shared_ptr<const Asset::Scene> scene, SkinnedMeshLoadResult* result);
    void UnloadSkinnedMesh(SkinnedMeshId mesh);
    // 스킨드 프록시 (ProxyMesh::Skinned). 파괴는 DestroyProxies, world·색과 cut은 UpdateProxies, 포즈는 UpdateSkinnedPoses.
    void CreateSkinnedProxies(SkinnedMeshId mesh, std::span<const SceneObject> data, std::span<ProxyId> outIds);
    // 관절 팔레트. palettes는 프록시마다 jointsPerProxy개 (ids 순서). 보내지 않은 프록시는 앞 포즈를 그대로 쓴다.
    void UpdateSkinnedPoses(std::span<const ProxyId> ids, std::span<const Math::Mat4> palettes, uint32_t jointsPerProxy);

    // glTF 씬을 GPU로 올린다 (Renderer의 렌더 쪽 LoadScene, 결정 0019, 0020). 결과는 result에 쓴다. result는 게임 쪽이
    // FlushRenderingCommands(동기, 단일 스레드에서는 바로 실행)로 기다린 뒤에 읽는다. 그때까지 살아 있어야 한다.
    void LoadScene(std::shared_ptr<const Asset::Scene> scene, const SceneUploadOptions& options, SceneLoadResult* result);
    // 올린 씬의 리소스와 bindless 인덱스를 렌더 쪽에서 지연 삭제 큐로 넘긴다.
    void UnloadScene();

    // 다음 RenderFrame 명령의 back buffer를 PNG로 쓴다.
    void RequestCapture(const std::filesystem::path& path);

    // back buffer와 깊이 버퍼 크기를 바꾼다 (GPU Flush 포함, M3-2에서 명령으로 옮겼다).
    void Resize(uint32_t width, uint32_t height);
    // frames in flight를 바꾼다 (GPU Flush, 슬롯과 swapchain 재생성, M3-2에서 명령으로 옮겼다).
    void SetFramesInFlight(uint32_t count);
    // 렌더링 기능을 바꾼다 (M5-5, 결정 0041). 값으로 복사해 간다. GPU를 기다리지 않는다 (Renderer::SetRenderFeatures).
    void SetRenderFeatures(const RenderFeatures& features);

    // ImGui 텍스처 요청(생성, 갱신, 파괴)을 렌더 쪽 백엔드가 처리한다. textures는 ImGui 컨텍스트의 목록이다.
    // 게임 쪽은 이 명령을 넣고 flush로 끝날 때까지 기다린다 (그동안 ImGui를 건드리지 않는다).
    void UpdateUiTextures(ImVector<ImTextureData*>* textures);

    // 지연 삭제 통계를 reason으로 남기고(LogReleaseStats) 지금 자원 상태를 out에 쓴다 (씬 재로드 확인, M2-5).
    // 게임 쪽은 flush 뒤에 out을 읽는다.
    void CaptureResourceState(std::string reason, ResourceSnapshot* out);

    // 렌더러를 정리한다 (Renderer::Shutdown). 결과는 out에 쓴다. 이 뒤에는 명령을 넣지 않는다.
    void Shutdown(RendererShutdownResult* out);

    // 프레임 하나를 그린다 (기록, 제출, present). 프레임의 마지막 명령이다.
    void RenderFrame(const FrameDesc& frame);

    // 게임 쪽에서 본 살아 있는 프록시 수 (만들기 명령을 넣었고 파괴 명령을 넣지 않은 것).
    uint32_t LiveProxies() const { return m_liveProxies; }

private:
    ProxyId AllocateId();

    RenderCommandQueue* m_queue;
    std::vector<ProxyId> m_freeIds;
    ProxyId m_nextId = 0;
    uint32_t m_liveProxies = 0;
};
