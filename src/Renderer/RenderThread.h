#pragma once

#include "Renderer/CommandHandoff.h"
#include "Renderer/FrameTiming.h"
#include "Renderer/RenderCommands.h"
#include "Renderer/Renderer.h"
#include "Renderer/UiDrawSnapshot.h"

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

struct ImDrawData;

// 앞섬 대기가 렌더 스레드의 어디까지 기다리나 (M3-3, 결정 0024). 정의는 RenderThread 설명.
enum class GameLeadWait : uint8_t
{
    // 렌더 스레드가 F-N을 끝내고 F-N+1의 BeginFrame(슬롯과 present 자리 대기)까지 마칠 때까지 (기본).
    Begun,
    // 렌더 스레드가 F-N을 끝낼 때까지 (M3-2). GPU-bound에서 입력을 샘플링한 묶음이 렌더 쪽 BeginFrame 대기를 통째로 기다린다.
    Finished,
};

const char* GameLeadWaitName(GameLeadWait wait);

struct RenderThreadDesc
{
    // false면 단일 스레드 모드 (M3-1 경로): 게임 스레드가 정해진 자리에서 명령을 바로 실행한다.
    bool threaded = true;
    // 게임 스레드가 렌더 스레드보다 앞설 수 있는 프레임 수 (1~kMaxGameLead). 정의는 RenderThread 설명.
    uint32_t gameLead = 1;
    GameLeadWait leadWait = GameLeadWait::Begun;
};

// 게임 스레드와 렌더 스레드의 경계 (M3-2, 결정 0021, 0023). UE의 렌더 스레드(FRenderingThread)와 FFrameEndSync에 해당한다.
//
// 명령 큐는 gameLead + 1개를 돌려 쓴다. 게임 쪽은 지금 큐(Commands())에 명령을 넣고 묶음 하나가 끝나면 넘긴다.
// - SubmitFrame: 게임 프레임의 끝. 프레임 명령을 넣고 넘긴 뒤, 앞섬 제한을 지키도록 기다리고 다음 큐로 넘어간다.
// - Flush: UE FlushRenderingCommands. 지금 큐를 넘기고 렌더 쪽이 그것까지 다 실행할 때까지 기다린다. 씬 로드처럼 결과를
//   읽어야 하는 곳, UI 텍스처 갱신, 종료가 쓴다.
//
// 앞섬 N(gameLead)의 정의
// - 게임 스레드는 프레임 F를 넘긴 직후, 렌더 스레드가 프레임 F-N까지 다 실행(present까지)하고 F-N+1의 BeginFrame(슬롯과
//   present 자리 대기)까지 마칠 때까지 기다린 뒤 F+1을 시작한다 (GameLeadWait::Begun, 결정 0024).
// - BeginFrame까지 기다리는 이유: 렌더 스레드는 다음 묶음을 받기 전에 BeginFrame을 한다. F-N 완료만 기다리면 GPU-bound에서
//   게임이 입력을 샘플링한 F+1이 렌더 쪽의 슬롯 대기를 통째로 기다려 지연이 GPU 프레임 하나 더 는다. 대기를 입력 샘플링 앞에
//   두는 결정 0004의 원칙을 렌더 스레드에서도 지키려는 것이다. M3-2의 방식(F-N 완료만)은 GameLeadWait::Finished로 남겨 둔다.
// - 그래서 게임이 F+1을 만들기 시작할 때 렌더 쪽에 넘겼지만 끝나지 않은 프레임은 최대 N개(F-N+1 ~ F)다.
//   N=1이면 렌더 스레드가 F를 그리는 동안 게임 스레드가 F+1을 만든다 (UE의 한 프레임 지연과 같다).
// - 대기는 묶음 수로 센다 (flush 묶음 포함). flush는 언제나 모두 끝날 때까지 기다리므로 프레임 단위 제한은 그대로다.
// - 큐 F+1은 F-N이 쓰던 큐다. 위 대기가 그 큐가 비었다는 것도 보장한다.
//
// 렌더 스레드 (threaded)
// - 시작하면 렌더 쪽 소유를 넘겨받는다 (Renderer::BindOwnerThread). 그 뒤 게임 스레드는 Renderer를 부르지 않는다.
// - 루프: Renderer::BeginFrame(슬롯과 present 자리 대기) → 다음 묶음 대기 → Renderer::ExecuteCommands → 우편함에 결과.
// - 종료: 게임 쪽이 Shutdown 명령을 넣고 Flush한 뒤 Stop으로 스레드를 끝낸다. GPU 객체는 모두 렌더 스레드에서 놓인다.
//
// 단일 스레드 모드
// - 같은 명령을 같은 자리(SubmitFrame, Flush)에서 게임 스레드가 바로 실행한다. BeginFrame은 BeginGameFrame이 부른다.
//
// 렌더 쪽 결과 (잠금 있는 우편함)
// - 묶음을 실행할 때마다 렌더 쪽이 완료 프레임 기록, 표시 시각, 상태 한 장(RenderStatus)을 우편함에 넣는다. 게임 쪽은
//   TakeCompletedFrames, TakeDisplaySamples, Status로 꺼낸다. 잠금은 묶음마다 렌더 쪽 한 번, 게임 쪽 꺼낼 때 한 번이다.
//
// ImGui (CaptureUi)
// - ImGui::Render 직후 그리기 데이터를 지금 큐의 복사본(UiDrawSnapshot)에 복사한다. 복사본은 큐마다 하나라 그 큐가 실행된 뒤에만
//   다시 채운다. 텍스처 요청이 있으면 먼저 UpdateUiTextures 명령을 넣고 Flush한다 (첫 프레임, 새 글리프).
class RenderThread
{
public:
    static constexpr uint32_t kMaxGameLead = 2;
    static constexpr uint32_t kMaxQueues = kMaxGameLead + 1;

    struct Stats
    {
        uint64_t frames = 0;
        uint64_t batches = 0;
        uint64_t flushes = 0;
        uint64_t uiTextureFlushes = 0;
        // ImGui 그리기 데이터 복사 (게임 쪽): 횟수, 바이트 합, 시간 합.
        uint64_t uiCaptures = 0;
        uint64_t uiCaptureBytes = 0;
        int64_t uiCaptureTicks = 0;
        // 게임 쪽이 렌더 쪽을 기다린 횟수와 시간 (앞섬 제한 + flush). 기다리는 동안 보낸 메시지로 깬 횟수.
        uint64_t gameWaits = 0;
        int64_t gameWaitTicks = 0;
        uint64_t sentMessageWakeups = 0;
        // 렌더 스레드가 묶음을 기다린 시간.
        int64_t renderIdleTicks = 0;
        // 우편함에 넣는 데 쓴 시간 (렌더 쪽, 잠금 포함)과 횟수.
        uint64_t mailboxPublishes = 0;
        int64_t mailboxPublishTicks = 0;
    };

    explicit RenderThread(Renderer& renderer);
    ~RenderThread();

    RenderThread(const RenderThread&) = delete;
    RenderThread& operator=(const RenderThread&) = delete;

    // Renderer::Initialize 뒤에 부른다. threaded면 렌더 스레드를 띄운다.
    void Start(const RenderThreadDesc& desc);
    // 넘긴 묶음을 다 실행하게 하고 렌더 스레드를 끝낸다. Shutdown 명령을 Flush한 뒤에 부른다.
    void Stop();

    bool Threaded() const { return m_desc.threaded; }
    uint32_t GameLead() const { return m_desc.gameLead; }
    GameLeadWait LeadWait() const { return m_desc.leadWait; }
    uint32_t QueueCount() const { return m_queueCount; }

    // 게임 쪽 명령 입구. 지금 큐에 넣는다.
    RenderCommands& Commands() { return m_commands; }

    // 게임 프레임의 시작 (메시지 처리 앞). 단일 스레드 모드는 Renderer::BeginFrame(슬롯과 present 자리 대기)을 여기서 한다.
    // 렌더 스레드 모드는 할 일이 없다 (앞섬 대기는 앞 프레임의 SubmitFrame 끝에서 했다).
    void BeginGameFrame();

    // 게임 프레임의 끝. frame의 게임 쪽 시간과 프레임 번호를 채워 프레임 명령을 넣고 넘긴다. 단일 모드는 바로 실행한다.
    // 렌더 스레드 모드는 앞섬 제한까지 기다린다. 넘긴 프레임 번호를 돌려준다.
    uint64_t SubmitFrame(FrameDesc frame);

    // UE FlushRenderingCommands. 지금까지 넣은 명령을 렌더 쪽이 다 실행할 때까지 기다린다.
    void Flush();

    // ImGui::Render 직후. 텍스처 요청이 있으면 처리(명령 + Flush)한 뒤 그리기 데이터를 지금 큐의 복사본에 복사한다.
    // drawData가 nullptr이면 nullptr.
    const UiDrawSnapshot* CaptureUi(ImDrawData* drawData);

    // 다음 SubmitFrame이 넘길 프레임 번호 (입력 확인, 측정 조건, 로그용).
    uint64_t NextFrameIndex() const { return m_nextFrameIndex; }

    // 우편함 (게임 쪽).
    void TakeCompletedFrames(std::vector<FrameTiming>& out);
    void TakeDisplaySamples(std::vector<DisplaySample>& out);
    // 마지막으로 실행한 묶음 뒤의 렌더 쪽 상태.
    RenderStatus Status() const;

    // Stop 뒤에 부르면 렌더 쪽 값까지 맞다.
    Stats GetStats() const;
    // 명령 큐들의 통계를 합친 것 (묶음, 명령 수는 합, 최대치는 큐 중 최대). Stop 뒤에 부른다.
    CommandArena::Stats QueueStats() const;
    void LogStats() const;

private:
    // 묶음 하나를 렌더 쪽에서 실행한다 (단일: 게임 스레드, 분리: 렌더 스레드).
    void ExecuteBatch(uint64_t batch, int64_t idleTicks);
    // 지금 큐를 넘긴다. 단일 모드는 바로 실행한다.
    void SubmitCurrentQueue();
    // 끝난 묶음이 count개가 될 때까지 기다린다 (단일 모드는 언제나 끝나 있다). 기다린 시간(QPC tick).
    int64_t WaitForBatches(uint64_t count);
    void UseQueue(uint64_t batch);

    Renderer& m_renderer;
    RenderThreadDesc m_desc;
    uint32_t m_queueCount = 2;
    std::array<RenderCommandQueue, kMaxQueues> m_queues;
    std::array<UiDrawSnapshot, kMaxQueues> m_uiSnapshots;
    RenderCommands m_commands;
    BatchHandoff m_handoff;
    bool m_started = false;

    // 게임 쪽 상태 (게임 스레드만 쓴다).
    uint64_t m_submitted = 0; // 단일 모드에서는 m_handoff 대신 이 수를 쓴다
    uint64_t m_nextFrameIndex = 0;
    int64_t m_gameFrameStart = 0;
    int64_t m_gameWaitTicks = 0;
    Stats m_gameStats;

    // 렌더 쪽 상태 (렌더 쪽 소유 스레드만 쓴다).
    std::vector<FrameTiming> m_renderFrames;
    std::vector<DisplaySample> m_renderDisplay;
    uint64_t m_renderFramesExecuted = 0;
    uint64_t m_mailboxPublishes = 0;
    int64_t m_mailboxPublishTicks = 0;

    // 우편함.
    mutable std::mutex m_mailboxMutex;
    std::vector<FrameTiming> m_mailFrames;
    std::vector<DisplaySample> m_mailDisplay;
    RenderStatus m_mailStatus;
};

// 렌더 쪽 끝내기 (myengine과 myengine_game이 같이 쓴다, M9-2 결정 0052). 게임 쪽 프록시와 씬을 놓고 flush한 뒤에 부른다.
// Shutdown 명령 → flush → 렌더 스레드 정지 → 렌더 스레드와 명령 큐 통계 로그. 이 뒤에도 우편함(TakeCompletedFrames 등)은 읽을 수 있다.
RendererShutdownResult ShutdownRendering(RenderThread& renderThread);

// 종료 결과를 로그로 남기고 종료 코드를 정한다 (myengine과 myengine_game 공용). 지연 삭제 위반은 빌드와 상관없이 실패다 (결정 0015).
// 소유 스레드 위반(결정 0023)은 debug와 profile에서만 센다. benchFailed면 1, 검증 실패나 checkFailed면 2, 아니면 0.
int RenderingExitCode(const RendererShutdownResult& shutdown, bool debugLayer, bool benchFailed, bool checkFailed);
