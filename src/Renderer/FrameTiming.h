#pragma once

#include "RHI/GpuTimer.h"

#include <cstdint>
#include <cstring>

// 프레임 하나의 CPU/GPU 시간 기록. 시각은 모두 QPC(Core/Clock.h) 값이고, 시간은 QPC tick이다.
// GPU 결과가 fif 프레임 늦게 나오므로 Renderer는 GPU 결과를 읽은 뒤에 이 기록을 내놓는다.
// CSV 형식과 정의: docs/decisions/0006-gpu-timing-and-frame-measurement.md
struct FrameTiming
{
    enum Flags : uint32_t
    {
        // 이 프레임 직전에 fif를 바꿨다 (할당기, swapchain 재생성).
        kFlagFifChanged = 1u << 0,
        // 이 프레임 안에서 크기를 바꿨다 (Flush + ResizeBuffers 비용이 프레임 간격에 들어간다).
        kFlagResized = 1u << 1,
        // 이 프레임 직전에 렌더링 기능을 바꿨다 (M5-5, 결정 0041). PSO 생성이 CPU 작업에, 새 그래프의 첫 Compile과 transient 생성이 들어간다.
        kFlagFeaturesChanged = 1u << 2,
    };

    uint64_t frameIndex = 0;
    uint32_t framesInFlight = 0;
    uint32_t flags = 0;
    uint32_t width = 0;
    uint32_t height = 0;

    // BeginFrame 시작 시각과 다음 프레임의 BeginFrame 시작 시각. 둘의 차이가 이 프레임의 CPU 프레임 간격이다.
    // nextStartQpc가 0이면 다음 프레임이 시작되지 않은 채 끝났다.
    int64_t startQpc = 0;
    int64_t nextStartQpc = 0;
    // BeginFrame 안의 두 대기.
    int64_t latencyWaitTicks = 0;
    int64_t fenceWaitTicks = 0;
    // 입력 샘플링 시각. 이 프레임에 반영되는 입력(메시지)을 다 처리한 시각이다. App이 프레임 명령(FrameDesc)으로 넘긴다.
    // 0이면 남기지 않았다. 입력→화면 지연의 시작점이다 (결정 0010).
    int64_t inputSampleQpc = 0;
    // 렌더 커맨드 큐 (M3-1, 결정 0021, 0022). 게임 쪽이 이 프레임의 명령을 넣은 시간, 렌더 쪽이 프레임 명령 앞의 명령들을
    // 실행한 시간(프록시 생성·갱신·파괴 등, 프레임 그리기 자체는 빼고), 그 묶음의 명령 수와 아레나 바이트.
    int64_t commandEnqueueTicks = 0;
    int64_t commandExecuteTicks = 0;
    uint32_t commandCount = 0;
    uint64_t commandBytes = 0;
    // 스레드별 CPU 시간 (M3-2, 결정 0023의 "CPU 시간 정의"). 단일 스레드 모드에서는 한 스레드가 게임 쪽과 렌더 쪽을 차례로 한다.
    // renderThread: 이 프레임을 렌더 스레드가 그렸다. gameLead: 게임 스레드가 앞설 수 있는 프레임 수 (단일이면 0).
    bool renderThread = false;
    uint32_t gameLead = 0;
    // 앞섬 대기 방식 (M3-3, 결정 0024): 렌더 스레드의 다음 BeginFrame까지 기다렸으면 true (begun), F-N 완료까지만이면 false.
    bool leadWaitBegun = false;
    // 게임 쪽: 이 프레임의 게임 프레임 시작 시각(앞 프레임을 넘긴 직후), 게임 쪽 작업 시간(입력, 갱신, UI, 명령 넣기),
    // 렌더 쪽을 기다린 시간(렌더 스레드: 앞섬 제한 + flush. 단일: BeginFrame + flush). 프레임 명령(FrameDesc)으로 넘어온다.
    int64_t gameStartQpc = 0;
    int64_t gameWorkTicks = 0;
    int64_t gameWaitTicks = 0;
    // 렌더 쪽: 이 프레임의 렌더 작업 시간(BeginFrame의 대기 밖 일 + 명령 실행: 프록시, 씬 로드, 기록, 제출, present)과
    // 게임 쪽 묶음을 기다린 시간(렌더 스레드만. 단일은 0). 슬롯과 present 자리 대기는 위 latencyWaitTicks, fenceWaitTicks다.
    int64_t renderWorkTicks = 0;
    int64_t renderIdleTicks = 0;
    // ExecuteCommandLists 직전 시각. GPU 구간은 이 뒤에 시작해야 한다.
    int64_t submitQpc = 0;
    int64_t presentTicks = 0;
    // 표시 시각(Renderer::TakeDisplaySamples)과 맞춰 볼 present 번호. 상위 32비트는 swapchain 세대, 하위는 그 swapchain의 present 번호다.
    uint64_t presentId = 0;

    // render graph (M4-2, 결정 0027). 이 프레임의 ResourceBarrier 호출 수와 배리어 개수, 남은 패스 수,
    // 선언(Reset 뒤 패스·리소스 선언), Compile, Execute(배리어 + 패스 기록 전체) 시간.
    uint32_t barrierCalls = 0;
    uint32_t barriers = 0;
    uint32_t graphPasses = 0;
    int64_t graphDeclareTicks = 0;
    int64_t graphCompileTicks = 0;
    int64_t graphExecuteTicks = 0;
    // transient 메모리 (M4-3, 결정 0028). 메모리를 받은 transient 수, 지금 힙 크기, aliasing 없이 따로 잡았을 때의 합,
    // 캐시 적중과 새로 만든 수, aliasing 배리어 수(barriers에 들어 있다), 첫 사용 초기화(DiscardResource) 수.
    uint32_t transients = 0;
    uint64_t transientHeapBytes = 0;
    uint64_t transientUnaliasedBytes = 0;
    uint32_t transientCacheHits = 0;
    uint32_t transientCacheMisses = 0;
    uint32_t aliasingBarriers = 0;
    uint32_t transientDiscards = 0;

    // GPU 구간. 0 "Frame"(리스트 전체) 다음은 render graph 패스의 실행 순서다 (M4-2). M4의 프레임은 "Clear", 시험 복사를 한 프레임만
    // "ReleaseTest", "Mesh", --graph-synthetic이면 합성 패스 전체 "Synthetic"(M4-3), UI를 그린 프레임만 "UI", 캡처 프레임만 "Capture"다.
    // 통계 패널과 --measure는 이름을 미리 알지 않고 프레임에 있는 구간을 모두 보여 준다 (M5-2, 결정 0035). 같은 이름이 한 프레임에
    // 여러 번 나오면 두 번째부터 "이름#2"처럼 구분한다 (GpuScopeOccurrence). 구간 밖 몫은 GpuOutsideScopesMs.
    RHI::GpuTimer::FrameResult gpu;
    // GPU 결과를 읽은 시각. GPU 끝 시각은 이 앞이어야 한다.
    int64_t collectQpc = 0;

    bool HasGpu() const { return gpu.scopeCount > 0; }
    const RHI::GpuTimer::Scope& GpuFrame() const { return gpu.scopes[0]; }

    // 이름으로 GPU 구간을 찾는다. 없으면 nullptr.
    const RHI::GpuTimer::Scope* FindGpuScope(const char* name) const
    {
        for (uint32_t i = 0; i < gpu.scopeCount; ++i)
        {
            if (gpu.scopes[i].name != nullptr && std::strcmp(gpu.scopes[i].name, name) == 0)
            {
                return &gpu.scopes[i];
            }
        }
        return nullptr;
    }

    // i번 구간이 이 프레임에서 같은 이름의 몇 번째인가 (1부터). 이름이 없으면 0.
    uint32_t GpuScopeOccurrence(uint32_t index) const
    {
        const char* name = gpu.scopes[index].name;
        if (name == nullptr)
        {
            return 0;
        }
        uint32_t occurrence = 1;
        for (uint32_t i = 1; i < index; ++i)
        {
            if (gpu.scopes[i].name != nullptr && std::strcmp(gpu.scopes[i].name, name) == 0)
            {
                ++occurrence;
            }
        }
        return occurrence;
    }

    // "Frame" 구간에서 나머지 구간(패스)의 합을 뺀 값: 패스 밖의 배리어, 첫 사용 초기화, 패스 사이 틈.
    // 패스 구간이 겹치지 않는다는 전제다 (GraphPassScopes는 패스마다 열고 닫는다). 패스 구간이 없으면 음수.
    double GpuOutsideScopesMs() const
    {
        if (gpu.scopeCount < 2)
        {
            return -1.0;
        }
        double sum = 0.0;
        for (uint32_t i = 1; i < gpu.scopeCount; ++i)
        {
            sum += gpu.scopes[i].milliseconds;
        }
        return gpu.scopes[0].milliseconds - sum;
    }

    // 입력→화면 지연: 입력 샘플링부터 그 프레임의 GPU "Frame" 구간 끝(present 배리어까지 끝난 시각)까지. QPC tick.
    // 입력 샘플링이나 GPU 결과가 없으면 false.
    bool HasInputLatency() const { return inputSampleQpc != 0 && HasGpu(); }
    int64_t InputLatencyTicks() const { return GpuFrame().qpcEnd - inputSampleQpc; }
};

// present 하나가 화면에 나간 시각 (DXGI GetFrameStatistics, 결정 0010). vblank 단위라 vsync를 켰을 때만 의미가 있다.
struct DisplaySample
{
    // FrameTiming::presentId와 같은 형식.
    uint64_t presentId = 0;
    int64_t displayQpc = 0;
};
