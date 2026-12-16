#pragma once

#include <cstdint>
#include <vector>

namespace RHI
{
    // 디스크립터 힙의 인덱스 할당기 (결정 0017). D3D12를 모르는 순수 CPU 자료 구조다.
    //
    // 구조: 2단계 비트맵.
    // - 64개 단위 블록마다 비트 마스크 하나 (1 = 사용 중).
    // - 그 위에 블록 64개마다 요약 비트 마스크 하나 (1 = 그 블록에 빈 자리가 있다). 65536개 힙이면 요약은 16워드다.
    // - 발급은 "가장 낮은 빈 자리"다. 요약에서 빈 블록을 countr_zero로 찾고, 그 블록의 가장 낮은 빈 비트를 준다.
    //   처음에는 시작점 하나(그 앞 블록은 모두 꽉 찼다)만 들었는데, 해제가 흩어지면 꽉 찬 블록을 하나씩 건너뛰느라
    //   churn에서 free list보다 8배 느렸다 (결정 0017의 근거). 요약 비트맵으로 바꿨다.
    // - 연속 범위(2~64개)는 한 블록 안에서만 잡는다. 블록 경계를 넘는 범위는 주지 않는다.
    //   bindless는 리소스 하나에 인덱스 하나라 단일 발급이 대부분이고, 범위는 밉 체인 UAV(최대 16개 정도) 같은 작은 묶음뿐이다.
    // - 해제는 비트를 지우는 것뿐이다 (O(1)). 사용 중이 아닌 비트를 지우려 하면(이중 해제, 범위 밖) Log::Fatal.
    //
    // 회수 시점은 이 클래스가 모른다. GPU가 쓰고 있을 수 있는 인덱스는 지연 삭제 큐를 거쳐 Free에 온다 (RHI::DescriptorHeap).
    // 스레드 안전하지 않다.
    class DescriptorIndexAllocator
    {
    public:
        static constexpr uint32_t kBlockSize = 64;
        static constexpr uint32_t kMaxRange = kBlockSize;
        static constexpr uint32_t kInvalid = UINT32_MAX;

        struct Stats
        {
            uint32_t capacity = 0;
            // 지금 발급 중인 인덱스 수와 그 최대치.
            uint32_t live = 0;
            uint32_t peakLive = 0;
            // 지금까지 발급한 가장 큰 인덱스 + 1. 힙을 실제로 어디까지 썼는지 (단편화의 지표).
            uint32_t highWater = 0;
            uint64_t allocations = 0;
            uint64_t frees = 0;
            // 자리를 찾지 못한 발급 요청 수.
            uint64_t failures = 0;
        };

        // capacity는 1 이상. 64의 배수가 아니면 마지막 블록의 남는 비트를 사용 중으로 막아 둔다.
        void Initialize(uint32_t capacity);

        // count개(1~kMaxRange) 연속 인덱스의 첫 번호. 자리가 없으면 kInvalid.
        uint32_t Allocate(uint32_t count = 1);
        void Free(uint32_t first, uint32_t count = 1);

        const Stats& GetStats() const { return m_stats; }
        // 연속으로 비어 있는 가장 긴 구간과 빈 구간 수 (측정용, 힙 전체를 훑는다).
        void FreeRunStats(uint32_t& largestRun, uint32_t& runCount) const;
        // 비트맵이 차지하는 바이트.
        uint64_t MemoryBytes() const { return (m_used.capacity() + m_hasFree.capacity()) * sizeof(uint64_t); }

    private:
        std::vector<uint64_t> m_used;
        std::vector<uint64_t> m_hasFree;
        Stats m_stats;
    };
}
