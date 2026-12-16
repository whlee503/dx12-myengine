#pragma once

// transient 리소스의 메모리와 뷰 (UE 대응: FRDGTransientResourceAllocator, IRHITransientResourceAllocator).
// 설계: docs/decisions/0028-transient-aliasing.md (메모리, 배치, 캐시, aliasing 배리어, 첫 사용 초기화)
//       docs/decisions/0029-transient-views.md (RTV/DSV, bindless 인덱스, 실행 람다의 뷰 API)
//
// 나눔
// - 이 파일(그래프 라이브러리)은 CPU 일만 한다: 수명 구간으로 오프셋 배치, (desc, 오프셋) 캐시, 힙 키우기 결정, 통계.
//   D3D12 호출은 TransientBackend가 한다 (렌더러: D3D12MA 메모리 + placed resource + 디스크립터, 테스트: 가짜). 그래서 배치와
//   캐시를 GPU 없이 단위 테스트한다.
// - 그래프(RenderGraph::Compile)는 남은 패스의 수명으로 요청을 만들어 Allocate를 부르고, 돌려받은 배치로 aliasing 배리어,
//   첫 사용 초기화(DiscardResource), 비활성 리소스의 상태 복귀를 넣는다.
//
// 전제 (0028)
// - 힙은 하나다. 크기가 모자라면 새 힙으로 바꾸고 옛 힙과 그 위의 리소스는 모두 지연 삭제한다. 줄이는 것은 Trim(크기 변경, 종료)뿐이다.
// - 프레임 사이에 같은 메모리를 다른 리소스가 써도 된다: 큐가 direct 하나이고, 같은 큐의 ExecuteCommandLists는 앞 실행이 끝난 뒤
//   시작한다(버퍼 decay가 성립하는 것과 같은 경계). CPU는 힙 메모리를 직접 쓰지 않는다.
// - 캐시한 리소스는 그래프 경계에서 늘 처음 상태(TransientRequest::initialState)에 있다. 그래프가 끝에서, 또는 같은 메모리를 다음
//   리소스가 쓰기 시작할 때 처음 상태로 돌려놓는다.
// - 렌더 쪽 소유 스레드 하나에서만 쓴다 (D3D12MA SINGLETHREADED, 지연 삭제 큐, 디스크립터 힙과 같다).

#include "RenderGraph/RenderGraphTypes.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace RG
{
    // --- 배치 --------------------------------------------------------------------------

    enum class PlacementPolicy : uint8_t
    {
        // 큰 것부터 놓는다. 수명이 겹치는 이미 놓인 리소스들과 메모리가 겹치지 않는 가장 낮은 오프셋 (first-fit). 채택 (0028).
        SizeDescending,
        // 첫 사용 순서대로 같은 규칙. 실행하면서 획득·반납하는 방식(UE식 기억)과 같은 순서다. 비교용.
        ExecutionOrder,
        // 겹치지 않게 차례로 놓는다 (--graph-aliasing off). 힙 크기 = transient마다 따로 잡은 합.
        NoAliasing,
    };

    const char* PlacementPolicyName(PlacementPolicy policy);

    struct PlacementRequest
    {
        uint64_t size = 0;
        uint64_t alignment = 1; // 2의 거듭제곱
        uint32_t first = 0;     // 실행 순서 위치, 포함
        uint32_t last = 0;      // 포함
        // false면 수명과 상관없이 어느 것과도 메모리를 나누지 않는다 (Export한 transient).
        bool aliasable = true;
    };

    // 각 요청의 오프셋을 offsets에 쓰고 힙 크기(가장 큰 끝)를 돌려준다. 수명이 겹치는 두 요청은 메모리가 겹치지 않는다.
    // aliasing 방식의 결과가 NoAliasing보다 크면(정렬이 섞인 드문 경우) NoAliasing 배치를 돌려준다.
    uint64_t PlaceTransients(std::span<const PlacementRequest> requests, PlacementPolicy policy, std::span<uint64_t> offsets);

    constexpr bool MemoryOverlaps(uint64_t aOffset, uint64_t aSize, uint64_t bOffset, uint64_t bSize)
    {
        return aOffset < bOffset + bSize && bOffset < aOffset + aSize;
    }

    constexpr bool LifetimesOverlap(const PlacementRequest& a, const PlacementRequest& b)
    {
        return !a.aliasable || !b.aliasable || (a.first <= b.last && b.first <= a.last);
    }

    constexpr uint64_t AlignUp(uint64_t value, uint64_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    // --- 뷰와 백엔드 -------------------------------------------------------------------------

    // transient 하나의 뷰 (0029). 백엔드가 리소스를 만들 때 usedAccess에 맞춰 채우고, 리소스와 함께 캐시되고 함께 놓인다.
    struct TransientViews
    {
        // CPU 디스크립터 (non-shader-visible RTV/DSV 힙). 밉 m, 슬라이스 s는 ptr + (m + s × mipLevels) × stride
        // (D3D12 서브리소스 번호와 같은 순서, M5-3). ptr이 0이면 없다.
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
        // 읽기 전용 DSV (READ_ONLY_DEPTH, M9-1). DepthRead로 쓰는 패스가 있을 때만. dsv 범위 바로 뒤에 같은 순서로 있다.
        D3D12_CPU_DESCRIPTOR_HANDLE dsvReadOnly{};
        uint32_t rtvStride = 0;
        uint32_t dsvStride = 0;
        // bindless 인덱스 (shader-visible CBV/SRV/UAV 힙). srv는 전체 밉, srvMip + m은 밉 m 하나, uav + m은 밉 m.
        // 텍스처 배열(arraySize > 1)이면 SRV는 모든 슬라이스를 덮는 Texture2DArray다. 배열 UAV는 아직 없다.
        uint32_t srv = kInvalidIndex;
        uint32_t srvMip = kInvalidIndex;
        uint32_t uav = kInvalidIndex;
        uint32_t mipLevels = 1;
        uint32_t arraySize = 1;
        // 백엔드가 놓을 때 쓰는 값 (발급한 범위의 첫 번호와 개수).
        uint32_t rtvFirst = kInvalidIndex;
        uint32_t dsvFirst = kInvalidIndex;
        uint32_t dsvCount = 0; // 읽기 전용 DSV까지 (mipLevels × arraySize, 또는 그 두 배)
        uint32_t bindlessFirst = kInvalidIndex;
        uint32_t bindlessCount = 0;
    };

    // D3D12 쪽 일. 렌더러가 구현한다 (Renderer/TransientBackend). 테스트는 가짜를 쓴다.
    class TransientBackend
    {
    public:
        virtual D3D12_RESOURCE_ALLOCATION_INFO GetAllocationInfo(const D3D12_RESOURCE_DESC& desc) = 0;
        // 힙 하나를 만든다. 지금 힙이 있으면 TransientAllocator가 먼저 ReleaseHeap을 부른다.
        virtual bool CreateHeap(uint64_t size) = 0;
        // 지금 힙을 놓는다. GPU가 아직 쓰고 있을 수 있으므로 지연 삭제한다.
        virtual void ReleaseHeap() = 0;
        // 힙의 offset에 리소스를 만들고(placed) usedAccess에 맞는 뷰를 views에 쓴다. 실패하면 nullptr.
        // 돌려준 포인터의 참조 하나는 ReleaseResource까지 백엔드가 쥔다.
        virtual ID3D12Resource* CreateResource(uint64_t offset, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES initialState,
            const D3D12_CLEAR_VALUE* clearValue, Access usedAccess, std::string_view name, TransientViews& views) = 0;
        // 리소스와 그 뷰를 놓는다 (지연 삭제).
        virtual void ReleaseResource(ID3D12Resource* resource, const TransientViews& views) = 0;

    protected:
        ~TransientBackend() = default;
    };

    // --- 할당기 ---------------------------------------------------------------------------

    // 그래프가 남은 transient마다 만든다.
    struct TransientRequest
    {
        std::string_view name;
        D3D12_RESOURCE_DESC desc{};
        bool hasClearValue = false;
        D3D12_CLEAR_VALUE clearValue{};
        // 만들 때의 상태이자 그래프 경계에서의 상태 (첫 사용 상태. 버퍼는 COMMON).
        D3D12_RESOURCE_STATES initialState = D3D12_RESOURCE_STATE_COMMON;
        Access usedAccess = Access::None;
        uint32_t first = 0; // 실행 순서 위치
        uint32_t last = 0;
        // false면 다른 것과 메모리를 나누지 않고 캐시하지 않는다 (Export한 transient: 마지막 사용 상태로 그래프를 나간다).
        bool aliasable = true;
    };

    struct TransientAllocation
    {
        ID3D12Resource* resource = nullptr;
        const TransientViews* views = nullptr; // 다음 Allocate나 Trim까지 유효
        uint64_t offset = 0;
        uint64_t size = 0;
        bool created = false;  // 이 Allocate에서 새로 만들었다 (캐시 미스)
        // 메모리에 다른 리소스의 내용이 있을 수 있다. 그래프가 첫 사용 앞에 aliasing 배리어와 초기화를 넣는다.
        // 이 그래프 안에서 메모리를 나누는 것, 새로 만든 것, 지난 사용 뒤 배치가 바뀐 것.
        bool activate = false;
    };

    struct TransientStats
    {
        uint32_t resources = 0;
        uint64_t heapBytes = 0;      // 지금 힙 크기
        uint64_t requiredBytes = 0;  // 이 배치가 쓰는 크기 (가장 큰 끝)
        uint64_t unaliasedBytes = 0; // aliasing 없이 transient마다 따로 잡은 합 (NoAliasing 배치, 정렬 포함)
        uint32_t aliasedResources = 0; // 이 그래프 안에서 다른 transient와 메모리를 나누는 것
        uint32_t cacheHits = 0;
        uint32_t cacheMisses = 0;
        uint32_t activations = 0;
        uint32_t evictions = 0;
        uint32_t heapCreates = 0;
        bool placementComputed = false; // 요청이 앞 Allocate와 달라 배치를 다시 계산했다
    };

    class TransientAllocator
    {
    public:
        // 이만큼의 Allocate 동안 쓰이지 않은 캐시 항목은 놓는다.
        static constexpr uint64_t kEvictAfterAllocates = 60;
        static constexpr uint64_t kHeapAlignment = 64 * 1024;

        TransientAllocator() = default;
        ~TransientAllocator();

        TransientAllocator(const TransientAllocator&) = delete;
        TransientAllocator& operator=(const TransientAllocator&) = delete;

        void Initialize(TransientBackend& backend, PlacementPolicy policy);
        bool IsInitialized() const { return m_backend != nullptr; }
        PlacementPolicy Policy() const { return m_policy; }

        // 요청마다 리소스를 내준다. 실패(힙이나 리소스 생성 실패)하면 false.
        bool Allocate(std::span<const TransientRequest> requests, std::span<TransientAllocation> out);

        // 힙과 캐시를 모두 놓는다 (지연 삭제). 크기 변경과 종료에서 부른다. 다음 Allocate가 필요한 크기로 다시 만든다.
        void Trim();

        const TransientStats& LastStats() const { return m_stats; }
        // 마지막으로 배치를 계산했을 때 세 방식의 힙 크기 (0028 근거 로그).
        uint64_t PlacementBytes(PlacementPolicy policy) const { return m_policyBytes[static_cast<size_t>(policy)]; }
        size_t CachedResources() const { return m_entries.size(); }
        uint64_t HeapBytes() const { return m_heapBytes; }
        uint64_t TotalCreated() const { return m_totalCreated; }
        uint64_t TotalHeapCreates() const { return m_totalHeapCreates; }
        // 배치가 바뀐 횟수 (캐시 항목의 activate 판단에 쓴다).
        uint64_t LayoutGeneration() const { return m_layoutGeneration; }

    private:
        struct Entry
        {
            ID3D12Resource* resource = nullptr;
            TransientViews views;
            D3D12_RESOURCE_DESC desc{};
            bool hasClearValue = false;
            D3D12_CLEAR_VALUE clearValue{};
            D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
            Access usedAccess = Access::None;
            uint64_t offset = 0;
            uint64_t lastUse = 0;
            uint64_t layoutGeneration = 0;
            bool aliasable = true;
        };

        struct InfoCacheEntry
        {
            D3D12_RESOURCE_DESC desc{};
            D3D12_RESOURCE_ALLOCATION_INFO info{};
        };

        D3D12_RESOURCE_ALLOCATION_INFO AllocationInfo(const D3D12_RESOURCE_DESC& desc);
        void ReleaseEntries();

        TransientBackend* m_backend = nullptr;
        PlacementPolicy m_policy = PlacementPolicy::SizeDescending;
        uint64_t m_heapBytes = 0;
        uint64_t m_allocateIndex = 0;
        uint64_t m_layoutGeneration = 1;
        uint64_t m_totalCreated = 0;
        uint64_t m_totalHeapCreates = 0;
        std::vector<std::unique_ptr<Entry>> m_entries;
        std::vector<InfoCacheEntry> m_infoCache;
        // 앞 Allocate의 배치 (요청이 같으면 다시 계산하지 않는다)
        std::vector<PlacementRequest> m_lastPlacement;
        std::vector<uint64_t> m_lastOffsets;
        uint64_t m_lastRequiredBytes = 0;
        uint64_t m_policyBytes[3] = {};
        // 작업 배열
        std::vector<PlacementRequest> m_placement;
        std::vector<uint64_t> m_scratchOffsets;
        std::vector<uint8_t> m_aliased;
        TransientStats m_stats;
    };

    // --- 그래프 desc → D3D12 ----------------------------------------------------------------

    // usedAccess로 리소스 플래그를 정한다: RenderTarget → ALLOW_RENDER_TARGET, Depth* → ALLOW_DEPTH_STENCIL (SRV 읽기가 없으면
    // DENY_SHADER_RESOURCE도), Uav → ALLOW_UNORDERED_ACCESS.
    D3D12_RESOURCE_DESC ToD3D12Desc(const ResourceDesc& desc, Access usedAccess);
    // 깊이 포맷을 SRV 포맷으로 (D32_FLOAT → R32_FLOAT 등). 그 밖은 그대로.
    DXGI_FORMAT ShaderResourceFormat(DXGI_FORMAT format);
    bool SameDesc(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b);
}
