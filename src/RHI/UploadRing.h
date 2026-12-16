#pragma once

#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"

#include <cstdint>
#include <deque>

namespace RHI
{
    class CommandQueue;

    // CPU가 쓰고 GPU가 읽는 일회성 데이터(프레임 상수, 오브젝트 데이터, 초기 업로드의 원본)를 담는 링 버퍼.
    // UPLOAD 힙 버퍼 하나를 계속 매핑해 두고 앞에서부터 잘라 준다.
    //
    // 회수는 펜스 값 단위다 (결정 0008).
    // - Allocate로 받은 영역은 다음 Commit(fenceValue)에 묶인다. 그 펜스 값이 완료되면 Retire가 돌려받는다.
    // - Renderer는 프레임마다 제출 직후 그 프레임의 펜스 값으로 Commit하고, BeginFrame에서 슬롯 펜스를 기다린 뒤
    //   큐의 완료 값으로 Retire한다. 프레임 밖의 업로드(초기 메시)도 같은 방식으로 자기 펜스 값에 묶는다.
    //
    // 넘칠 때
    // - 남은 자리가 모자라면 먼저 큐의 완료 값으로 Retire하고, 그래도 모자라면 가장 오래된 Commit의 펜스 값까지
    //   CPU가 기다린다 (stall). 기다린 횟수는 Stats::stalls로 남고, 처음 한 번 경고를 남긴다.
    // - 아직 Commit하지 않은 영역(지금 기록 중인 프레임)만으로 용량을 넘으면 기다려도 풀리지 않는다. 이때는 필요한 크기를
    //   남기고 Log::Fatal로 끝낸다. 용량을 늘려야 한다는 뜻이다.
    //
    // 스레드 안전하지 않다. 렌더 스레드 하나에서만 쓴다.
    class UploadRing
    {
    public:
        // 루트 CBV 주소는 256바이트 정렬이어야 한다 (D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT).
        static constexpr uint64_t kConstantBufferAlignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
        // 버퍼 크기는 이 값의 배수로 올린다. 정렬 요청은 이 값 이하만 받는다.
        static constexpr uint64_t kMaxAlignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;

        struct Allocation
        {
            uint8_t* cpu = nullptr;
            D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
            ID3D12Resource* resource = nullptr;
            // resource 안의 바이트 오프셋 (CopyBufferRegion의 원본 오프셋).
            uint64_t offset = 0;
        };

        // 바이트는 정렬 패딩과 끝에서 버린 영역을 포함한다.
        struct Stats
        {
            uint64_t commits = 0;
            uint64_t committedBytes = 0;
            uint64_t maxCommitBytes = 0;
            // 할당 직후 쓰고 있는 바이트(아직 회수하지 않은 것 전부)의 최대치.
            uint64_t peakInUseBytes = 0;
            // 끝에 자리가 모자라 처음으로 돌아간 횟수.
            uint64_t wraps = 0;
            // 자리가 없어 GPU 완료를 기다린 횟수와 그 시간 (QPC tick).
            uint64_t stalls = 0;
            int64_t stallTicks = 0;
        };

        UploadRing() = default;
        ~UploadRing();

        UploadRing(const UploadRing&) = delete;
        UploadRing& operator=(const UploadRing&) = delete;

        // capacity는 kMaxAlignment의 배수로 올린다. queue는 넘칠 때 기다리는 데 쓴다.
        // 버퍼는 프로그램 내내 살고 크기가 커서 committed로 만든다 (결정 0014).
        bool Initialize(GpuAllocator& allocator, CommandQueue& queue, uint64_t capacity, const wchar_t* name);

        // alignment는 2의 거듭제곱이고 kMaxAlignment 이하.
        Allocation Allocate(uint64_t size, uint64_t alignment);

        // 마지막 Commit 뒤에 할당한 영역을 fenceValue에 묶는다. 할당한 것이 없으면 아무것도 하지 않는다.
        // fenceValue는 그 영역을 읽는 마지막 GPU 작업 뒤에 Signal한 값이어야 한다.
        void Commit(uint64_t fenceValue);

        // completedFenceValue 이하의 펜스 값에 묶인 영역을 돌려받는다.
        void Retire(uint64_t completedFenceValue);

        // GPU 작업이 모두 끝난 뒤(Flush) 부른다. 모든 영역을 돌려받고 버퍼 처음부터 다시 쓴다.
        // Commit하지 않은 영역이 남아 있으면 경고한다 (그 영역은 쓰이지 않고 버려진다).
        void Reset();

        uint64_t Capacity() const { return m_capacity; }
        // 링 버퍼 리소스. bindless 힙의 고정 SRV(링 전체를 덮는 ByteAddressBuffer)를 만들 때 쓴다 (결정 0018).
        ID3D12Resource* Resource() const { return m_buffer.Get(); }
        uint64_t InUseBytes() const { return m_head - m_tail; }
        // 마지막 Commit 뒤에 할당한 바이트 (지금 기록 중인 프레임의 사용량).
        uint64_t PendingBytes() const { return m_head - m_committedHead; }
        const Stats& GetStats() const { return m_stats; }
        void ResetStats() { m_stats = {}; }

    private:
        struct RetirePoint
        {
            uint64_t fenceValue = 0;
            // 이 펜스 값이 완료되면 m_tail을 여기까지 옮긴다 (가상 위치).
            uint64_t end = 0;
        };

        // 가장 오래된 Commit의 펜스 값까지 기다린 뒤 회수한다. 기다릴 것이 없으면 false.
        bool WaitForOldest();

        CommandQueue* m_queue = nullptr;
        GpuResource m_buffer;
        uint8_t* m_cpuBase = nullptr;
        D3D12_GPU_VIRTUAL_ADDRESS m_gpuBase = 0;
        uint64_t m_capacity = 0;

        // 가상 위치. 계속 늘어나기만 하고, 실제 오프셋은 capacity로 나눈 나머지다.
        // [m_tail, m_head)가 쓰고 있는 영역, [m_committedHead, m_head)가 아직 Commit하지 않은 영역이다.
        uint64_t m_head = 0;
        uint64_t m_tail = 0;
        uint64_t m_committedHead = 0;
        std::deque<RetirePoint> m_retirePoints;
        Stats m_stats;
        bool m_stallWarned = false;
    };
}
