#pragma once

#include "Core/ThreadCheck.h"
#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

namespace RHI
{
    class CommandQueue;

    // GPU가 아직 쓰고 있을 수 있는 객체를 GPU가 다 쓴 뒤에 파괴하는 큐 (결정 0015).
    //
    // 회수는 펜스 값 단위다. 업로드 링(결정 0008)과 같은 방식, 같은 자리다.
    // - Release로 넣은 항목은 다음 Commit(fenceValue)에 묶인다. Renderer는 프레임 제출 직후 그 프레임의 펜스 값으로
    //   Commit한다. 프레임 기록 중이나 프레임 사이에 놓은 것은 다음에 제출하는 프레임의 펜스 값에 묶인다
    //   (그 리소스를 마지막으로 쓴 제출은 이 값 이하이므로 안전하다. 한 프레임 늦을 수는 있다).
    // - Renderer::BeginFrame이 슬롯 펜스를 기다린 직후 Retire(큐 완료 값)으로 완료된 항목을 파괴한다.
    // - Flush 뒤(크기 변경, fif 변경, 종료)에는 ReleaseAllAfterFlush로 남은 것을 모두 파괴한다.
    //
    // 항목은 두 종류다.
    // - 객체: D3D12MA 할당(GpuResource), ID3D12Resource, 그 밖의 COM 객체. 참조를 붙잡고 있다가 놓는다.
    // - 디스크립터 범위: RegisterDescriptorHeap으로 등록한 해제 함수를 (first, count)로 부른다.
    //   디스크립터 할당기(M2-3)가 힙마다 하나 등록한다. 인덱스는 GPU가 다 쓴 뒤에 다시 발급된다.
    //
    // 검사 (M2 완료 조건 3의 바탕)
    // - 파괴하기 직전에 펜스의 실제 완료 값(GetCompletedValue)을 다시 읽어 항목의 펜스 값 이상인지 본다.
    //   Retire에 넘긴 값이 틀렸어도(완료되지 않은 값) 여기서 잡힌다. 어기면 오류 로그를 남기고 violations를 세고,
    //   그 펜스 값까지 기다린 뒤 파괴한다 (GPU가 쓰는 중에 파괴하지는 않는다).
    //
    // 스레드 안전하지 않다. 렌더 쪽 소유 스레드 하나에서만 쓴다 (결정 0023). 게임 쪽이 놓는 것은 명령으로 렌더 쪽에 넘어오고,
    // 렌더 쪽이 그 명령을 실행하며 Release한다. debug와 profile에서 소유 스레드를 검사한다 (Core/ThreadCheck.h).
    class DeferredReleaseQueue
    {
    public:
        using DescriptorFreeFunction = std::function<void(uint32_t first, uint32_t count)>;

        struct Stats
        {
            // 넣은 항목 수 (객체 + 디스크립터 범위)와 파괴(해제 함수 호출)한 수.
            uint64_t released = 0;
            uint64_t destroyed = 0;
            uint64_t descriptorRanges = 0;
            uint64_t descriptors = 0;
            // 아직 파괴하지 않은 항목 수와 그 바이트(GpuResource만)의 최대치.
            uint64_t peakPending = 0;
            uint64_t peakPendingBytes = 0;
            // Commit한 프레임 → 파괴한 프레임의 차이별 항목 수. 마지막 칸은 그 이상 전부.
            // Flush 경로(ReleaseAllAfterFlush)로 파괴한 것은 따로 센다.
            static constexpr uint32_t kLagBuckets = 5;
            uint64_t frameLag[kLagBuckets] = {};
            uint64_t destroyedByFlush = 0;
            // 파괴 시점에 실제 완료 값 < 항목의 펜스 값이었던 수. 0이어야 한다.
            uint64_t violations = 0;
            // Retire 호출 수와 그 시간 (QPC tick). 파괴 비용 포함.
            uint64_t retireCalls = 0;
            int64_t retireTicks = 0;
        };

        DeferredReleaseQueue() = default;
        ~DeferredReleaseQueue();

        DeferredReleaseQueue(const DeferredReleaseQueue&) = delete;
        DeferredReleaseQueue& operator=(const DeferredReleaseQueue&) = delete;

        // 부른 스레드가 소유자가 된다.
        void Initialize(CommandQueue& queue);
        // 지금 스레드를 소유자로 정한다 (렌더 스레드 시작, Renderer::BindOwnerThread).
        void BindOwnerThread() { m_owner.Bind(); }

        // 다음 Commit의 펜스 값에 묶는다. 빈 것은 무시한다.
        void Release(GpuResource&& resource);
        void Release(ComPtr<IUnknown> object);

        // 디스크립터 힙 하나의 해제 함수를 등록하고 그 번호를 돌려준다 (M2-3).
        uint32_t RegisterDescriptorHeap(DescriptorFreeFunction free);
        // 등록한 힙의 [first, first + count)를 다음 Commit의 펜스 값에 묶는다.
        void ReleaseDescriptors(uint32_t heap, uint32_t first, uint32_t count);

        // 마지막 Commit 뒤에 넣은 항목을 fenceValue에 묶는다. fenceValue는 그 항목을 쓸 수 있는 마지막 제출 뒤에
        // Signal한 값이다. frameIndex는 통계(파괴까지 걸린 프레임 수)에만 쓴다.
        void Commit(uint64_t fenceValue, uint64_t frameIndex);

        // completedFenceValue 이하의 펜스 값에 묶인 항목을 파괴한다. 파괴 직전에 실제 완료 값을 검사한다.
        void Retire(uint64_t completedFenceValue, uint64_t frameIndex);

        // 큐를 Flush한 뒤에 부른다. 아직 Commit하지 않은 항목을 마지막 Signal 값에 묶고 모두 파괴한다.
        // 크기 변경, fif 변경, 종료 때 쓴다.
        void ReleaseAllAfterFlush();

        size_t PendingCount() const { return m_entries.size() + m_uncommitted.size(); }
        // 아직 파괴하지 않은 GpuResource의 바이트 합 (씬 재로드 확인, M2-5).
        uint64_t PendingBytes() const { return m_pendingBytes; }
        const Stats& GetStats() const { return m_stats; }
        void ResetStats();

    private:
        struct Entry
        {
            ComPtr<IUnknown> object;
            uint64_t bytes = 0;
            // 디스크립터 범위 (object가 없을 때). heap은 RegisterDescriptorHeap의 번호.
            uint32_t descriptorHeap = 0;
            uint32_t descriptorFirst = 0;
            uint32_t descriptorCount = 0;
            uint64_t fenceValue = 0;
            uint64_t commitFrame = 0;
        };

        void Push(Entry&& entry);
        // 앞에서부터 completedFenceValue 이하인 항목을 파괴한다. frameIndex가 UINT64_MAX면 Flush 경로다.
        void DestroyUpTo(uint64_t completedFenceValue, uint64_t frameIndex);
        void Destroy(Entry& entry, uint64_t& actualCompleted, uint64_t frameIndex);

        CommandQueue* m_queue = nullptr;
        // Commit한 항목. 펜스 값 순서다 (Commit은 펜스 값이 늘어나는 순서로 부른다).
        std::deque<Entry> m_entries;
        // 아직 Commit하지 않은 항목.
        std::vector<Entry> m_uncommitted;
        std::vector<DescriptorFreeFunction> m_descriptorHeaps;
        uint64_t m_lastCommitFence = 0;
        uint64_t m_pendingBytes = 0;
        Stats m_stats;
        ThreadCheck::Owner m_owner;
    };
}
