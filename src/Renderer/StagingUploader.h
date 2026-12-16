#pragma once

#include "RHI/CommandContext.h"
#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>

namespace RHI
{
    class CommandQueue;
    class DeferredReleaseQueue;
    class DescriptorHeap;
}

// 씬 로드처럼 큰 일회성 업로드의 원본(UPLOAD 힙)과 command list를 관리한다 (결정 0019).
// 업로드 링(결정 0008, 8MiB)은 프레임 데이터용이라 쓰지 않는다.
//
// 두 방식
// - 버퍼 하나 (bufferCount 1): 업로드 전체 크기의 UPLOAD 버퍼 하나에 모두 쓰고 한 번 제출한다. 대기는 끝에 한 번뿐이지만
//   업로드 크기만큼의 시스템 메모리(non-local)를 잠깐 잡는다.
// - 버퍼 둘 (bufferCount 2): 크기 N인 UPLOAD 버퍼 두 개를 번갈아 쓴다. 한쪽이 차면 지금까지 기록한 것을 제출하고
//   다른 쪽으로 넘어간다. 그 버퍼를 마지막으로 쓴 제출이 끝날 때까지 CPU가 기다린다. 메모리는 2N으로 묶인다.
//
// 제출은 direct 큐 하나다. 지연 삭제 큐와 업로드 링의 펜스 값이 direct 큐 기준이므로(결정 0015) 같은 시간축을 쓴다.
// Finish는 마지막 제출이 끝날 때까지 기다린다 (로드는 동기다. 스트리밍은 범위 밖).
//
// GPU 시간: 제출마다 timestamp 세 개 (시작, 복사 끝, 끝). 복사 끝과 끝 사이는 beforeSubmit이 기록한 일(밉 생성, 상태 전환)이다.
class StagingUploader
{
public:
    struct Desc
    {
        // 1이면 bufferBytes 하나에 모두 쓴다 (넘치면 Log::Fatal). 2면 bufferBytes 두 개를 번갈아 쓴다.
        uint32_t bufferCount = 1;
        uint64_t bufferBytes = 0;
    };

    struct Region
    {
        uint8_t* cpu = nullptr;
        ID3D12Resource* resource = nullptr;
        uint64_t offset = 0;
    };

    struct Stats
    {
        uint32_t submits = 0;
        uint64_t stagingCapacity = 0; // UPLOAD 버퍼 크기 합 (동시에 잡은 non-local 메모리)
        uint64_t allocatedBytes = 0;  // Allocate로 내준 바이트 (정렬 패딩 제외)
        uint32_t stalls = 0;          // 버퍼를 다시 쓰려고 GPU를 기다린 횟수 (버퍼 둘)
        int64_t stallTicks = 0;
        int64_t finishWaitTicks = 0;  // Finish의 마지막 대기
        double gpuCopyMs = 0.0;       // 제출마다 (복사 끝 − 시작)의 합
        double gpuAfterCopyMs = 0.0;  // 제출마다 (끝 − 복사 끝)의 합 (밉 생성)
        double gpuSpanMs = 0.0;       // 첫 제출 시작 → 마지막 제출 끝 (제출 사이 빈 시간 포함)
    };

    // 제출 직전에 부른다. 이번 제출에서 복사를 마친 텍스처의 밉 생성이나 상태 전환을 기록한다.
    using BeforeSubmit = std::function<void(ID3D12GraphicsCommandList*)>;

    StagingUploader(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::CommandQueue& queue,
        RHI::DeferredReleaseQueue& releaseQueue, RHI::DescriptorHeap& bindlessHeap);
    ~StagingUploader();

    StagingUploader(const StagingUploader&) = delete;
    StagingUploader& operator=(const StagingUploader&) = delete;

    bool Begin(const Desc& desc, BeforeSubmit beforeSubmit);

    // alignment는 2의 거듭제곱. 지금 버퍼에 자리가 없으면 제출하고 다음 버퍼로 넘어간다 (버퍼 둘).
    // size가 버퍼보다 크면 Log::Fatal (호출하는 쪽이 bufferBytes 이하로 나눈다).
    Region Allocate(uint64_t size, uint64_t alignment);

    // 기록 중인 command list. Allocate가 제출하면 바뀌므로 Allocate 뒤에 다시 받는다.
    ID3D12GraphicsCommandList* List() const { return m_list; }

    // 남은 것을 제출하고 GPU가 끝날 때까지 기다린 뒤, UPLOAD 버퍼와 query 리소스를 지연 삭제 큐로 넘긴다.
    // 돌려주는 값은 마지막 제출의 펜스 값이다.
    uint64_t Finish();

    const Stats& GetStats() const { return m_stats; }

private:
    static constexpr uint32_t kMaxSubmits = 1024;
    static constexpr uint32_t kQueriesPerSubmit = 3;

    void StartBatch();
    void SubmitBatch();

    ID3D12Device* m_device = nullptr;
    RHI::GpuAllocator& m_allocator;
    RHI::CommandQueue& m_queue;
    RHI::DeferredReleaseQueue& m_releaseQueue;
    RHI::DescriptorHeap& m_bindlessHeap;

    Desc m_desc;
    BeforeSubmit m_beforeSubmit;
    std::unique_ptr<RHI::CommandContext> m_context;
    std::array<RHI::GpuResource, 2> m_buffers;
    std::array<uint8_t*, 2> m_mapped{};
    std::array<uint64_t, 2> m_bufferFence{};
    uint32_t m_current = 0;
    uint64_t m_offset = 0;
    ID3D12GraphicsCommandList* m_list = nullptr;
    uint64_t m_lastFence = 0;

    RHI::ComPtr<ID3D12QueryHeap> m_queryHeap;
    RHI::GpuResource m_queryReadback;
    uint64_t m_timestampFrequency = 0;

    Stats m_stats;
};
