#pragma once

#include "RHI/RHICommon.h"

#include <D3D12MemAlloc.h>

#include <cstdint>
#include <string_view>

namespace RHI
{
    // GPU 메모리 할당 (결정 0014).
    // 힙 블록 관리와 placed/committed 선택은 D3D12MA에 맡긴다. 수명(언제 파괴해도 되는가)은 D3D12MA가 모른다.
    // 해제는 RHI::DeferredReleaseQueue를 거친다 (결정 0015).

    // 할당기 전체의 배치 방식. 실행 인자 --gpu-alloc으로 고르고, 비교 측정(결정 0014)에 쓴다.
    enum class AllocationMode : uint8_t
    {
        // D3D12MA 기본 규칙. 블록(64MiB)의 절반보다 큰 것은 committed, 나머지는 블록 안의 placed.
        // 32KiB 이하 버퍼는 tight alignment를 지원하지 않는 기기에서만 committed로 돌린다.
        Default,
        // 모든 리소스를 committed로 (M1과 같은 배치, 결정 0009). D3D12MA의 ALLOCATOR_FLAG_ALWAYS_COMMITTED.
        Committed,
        // 작은 버퍼도 placed로 (ALLOCATOR_FLAG_DONT_PREFER_SMALL_BUFFERS_COMMITTED). 블록 절반보다 큰 것은 여전히 committed.
        Placed,
    };

    const char* AllocationModeName(AllocationMode mode);
    // "default", "committed", "placed". 모르는 이름이면 false.
    bool ParseAllocationMode(std::wstring_view name, AllocationMode& out);

    // 리소스 하나를 만들 때의 배치 요청. 할당기 전체의 AllocationMode보다 우선한다.
    enum class Placement : uint8_t
    {
        Auto,
        // 이 리소스는 committed로 만든다 (프로그램 내내 사는 큰 버퍼 등).
        Committed,
    };

    // D3D12MA 할당 하나와 그 리소스. 이동만 된다. 비우면(소멸, Reset) 리소스와 메모리를 즉시 놓는다.
    // GPU가 아직 쓰고 있을 수 있으면 직접 비우지 말고 DeferredReleaseQueue::Release로 넘긴다.
    class GpuResource
    {
    public:
        GpuResource() = default;
        explicit GpuResource(ComPtr<D3D12MA::Allocation> allocation) : m_allocation(std::move(allocation)) {}

        GpuResource(GpuResource&&) noexcept = default;
        GpuResource& operator=(GpuResource&&) noexcept = default;
        GpuResource(const GpuResource&) = delete;
        GpuResource& operator=(const GpuResource&) = delete;

        ID3D12Resource* Get() const { return m_allocation ? m_allocation->GetResource() : nullptr; }
        D3D12_GPU_VIRTUAL_ADDRESS GpuAddress() const { return Get()->GetGPUVirtualAddress(); }
        // D3D12MA가 잡은 바이트 (정렬 포함). committed면 리소스 크기다.
        uint64_t AllocatedBytes() const { return m_allocation ? m_allocation->GetSize() : 0; }
        // 암묵적 힙 하나를 가진 committed resource인지 (아니면 D3D12MA 블록 안의 placed resource).
        bool IsCommitted() const { return m_allocation && m_allocation->GetHeap() == nullptr; }

        explicit operator bool() const { return m_allocation != nullptr; }
        void Reset() { m_allocation.Reset(); }

        D3D12MA::Allocation* Allocation() const { return m_allocation.Get(); }

        // 지연 삭제 큐로 넘길 때 쓴다. 할당 객체가 리소스 참조를 갖고 있으므로 이것 하나만 붙잡으면 된다.
        ComPtr<D3D12MA::Allocation> Detach() { return std::move(m_allocation); }

    private:
        ComPtr<D3D12MA::Allocation> m_allocation;
    };

    // D3D12MA::Allocator 하나. 렌더 스레드 하나에서만 쓴다 (ALLOCATOR_FLAG_SINGLETHREADED).
    // 이 할당기로 만든 GpuResource를 모두 놓은 뒤에 소멸해야 한다.
    class GpuAllocator
    {
    public:
        // D3D12MA 블록 통계와 DXGI가 보고하는 이 프로세스의 메모리 사용량.
        struct MemoryStats
        {
            // D3D12MA가 잡은 메모리 (블록 = ID3D12Heap 또는 committed resource 하나).
            uint32_t blockCount = 0;
            uint32_t allocationCount = 0;
            uint64_t blockBytes = 0;
            uint64_t allocationBytes = 0;
            // 지금까지 만든 리소스 수 (해제와 상관없이 늘기만 한다). 어느 쪽으로 배치되었는지 보려고 남긴다.
            uint64_t createdCommitted = 0;
            uint64_t createdPlaced = 0;
            // DXGI QueryVideoMemoryInfo의 CurrentUsage. D3D12MA 밖의 것(swapchain, 디스크립터 힙, PSO 등)도 들어간다.
            uint64_t localUsageBytes = 0;
            uint64_t localBudgetBytes = 0;
            uint64_t nonLocalUsageBytes = 0;
        };

        GpuAllocator() = default;
        ~GpuAllocator();

        GpuAllocator(const GpuAllocator&) = delete;
        GpuAllocator& operator=(const GpuAllocator&) = delete;

        bool Initialize(ID3D12Device* device, IDXGIAdapter* adapter, AllocationMode mode);

        // 버퍼. DEFAULT는 COMMON, UPLOAD는 GENERIC_READ, READBACK은 COPY_DEST 상태로 만든다.
        // name이 nullptr이면 이름을 붙이지 않는다 (할당 비용 측정). 실패하면 로그를 남기고 빈 GpuResource.
        GpuResource CreateBuffer(uint64_t size, D3D12_HEAP_TYPE heapType, const wchar_t* name,
            Placement placement = Placement::Auto, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE);

        // 가속 구조 버퍼 (M6-1, 결정 0042). DEFAULT 힙, UAV 허용, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE로 만든다.
        // 다른 버퍼와 달리 이 초기 상태는 무시되지 않고, 버퍼는 평생 이 상태다. size는 256바이트 배수로 넘긴다.
        GpuResource CreateAccelerationStructureBuffer(uint64_t size, const wchar_t* name, Placement placement = Placement::Auto);

        // 텍스처 (깊이 버퍼, 렌더 타깃, M2-4의 텍스처). DEFAULT 힙에 만든다.
        // 실패하면 로그를 남기고 빈 GpuResource.
        GpuResource CreateTexture(const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES initialState,
            const D3D12_CLEAR_VALUE* clearValue, const wchar_t* name, Placement placement = Placement::Auto);

        // 리소스 없는 메모리 (render graph transient 힙, 결정 0028). DEFAULT 힙이고 resource heap tier 2면 버퍼, 텍스처,
        // 렌더 타깃·깊이를 함께 둘 수 있다. GpuResource::Get()은 nullptr다. 실패하면 로그를 남기고 빈 GpuResource.
        GpuResource AllocateMemory(uint64_t size, uint64_t alignment, const wchar_t* name);
        // memory(AllocateMemory로 받은 것) 안의 offset에 placed resource를 만든다. 같은 메모리에 여러 리소스를 겹쳐 만들 수 있다.
        // 리소스 참조는 호출하는 쪽이 갖는다 (memory보다 먼저 놓는다). 실패하면 로그를 남기고 nullptr.
        ComPtr<ID3D12Resource> CreateAliasingResource(const GpuResource& memory, uint64_t offset, const D3D12_RESOURCE_DESC& desc,
            D3D12_RESOURCE_STATES initialState, const D3D12_CLEAR_VALUE* clearValue, const wchar_t* name);
        D3D12_RESOURCE_HEAP_TIER ResourceHeapTier() const;

        // D3D12MA 버전과 배치에 영향을 주는 기능(tight alignment 등)을 로그로 남긴다.
        void LogCapabilities() const;

        MemoryStats GetMemoryStats() const;
        // "GPU memory (<label>): ..." 한 줄.
        void LogMemoryStats(const char* label) const;

        AllocationMode Mode() const { return m_mode; }
        D3D12MA::Allocator* Native() const { return m_allocator.Get(); }

    private:
        GpuResource Create(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE heapType, D3D12_RESOURCE_STATES initialState,
            const D3D12_CLEAR_VALUE* clearValue, const wchar_t* name, Placement placement);

        ComPtr<D3D12MA::Allocator> m_allocator;
        AllocationMode m_mode = AllocationMode::Default;
        uint64_t m_createdCommitted = 0;
        uint64_t m_createdPlaced = 0;
    };
}
