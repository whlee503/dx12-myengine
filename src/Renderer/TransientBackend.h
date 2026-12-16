#pragma once

#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"
#include "RenderGraph/TransientAllocator.h"

#include <cstdint>

namespace RHI
{
    class DeferredReleaseQueue;
    class DescriptorHeap;
}

// render graph transient의 D3D12 쪽 (결정 0028, 0029). RG::TransientAllocator가 배치와 캐시를 정하고 이것을 부른다.
//
// - 메모리: D3D12MA AllocateMemory로 힙 하나(리소스 없는 할당). D3D12MA 통계(블록, 할당, 예산)와 재로드 누수 확인에 그대로 잡힌다.
//   resource heap tier 2라 버퍼, 텍스처, 렌더 타깃·깊이를 한 힙에 둔다. tier 1이면 렌더 타깃·깊이 전용 힙이다 (그 밖은 실패).
// - 리소스: D3D12MA CreateAliasingResource (ID3D12Device::CreatePlacedResource) 로 힙의 오프셋에 만든다.
// - 뷰 (0029): 리소스를 만들 때 usedAccess에 맞춰 한 번 만들고 리소스와 함께 캐시된다.
//   RTV/DSV는 CPU 전용 RHI::DescriptorHeap (렌더러의 RTV 힙, DSV 힙)에 밉마다. SRV/UAV는 bindless 힙에 [전체 SRV][밉 SRV...][밉 UAV...]
//   연속 범위 하나 (0017의 블록 비트맵이라 64개 이하).
// - 놓기: 리소스, 힙, 디스크립터 모두 지연 삭제 큐로 (GPU가 이전 프레임에서 쓰고 있을 수 있다, 0015).
// 렌더 쪽 소유 스레드 하나에서만 쓴다.
class TransientBackend final : public RG::TransientBackend
{
public:
    struct Stats
    {
        uint64_t heapCreates = 0;
        uint64_t resourceCreates = 0;
        uint64_t resourceReleases = 0;
        int64_t heapCreateTicks = 0;
        int64_t resourceCreateTicks = 0; // placed resource + 뷰
        int64_t viewCreateTicks = 0;     // 그중 뷰 (RTV/DSV/SRV/UAV 쓰기와 디스크립터 할당, M4-4 측정)
    };

    void Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::DeferredReleaseQueue& releaseQueue,
        RHI::DescriptorHeap& bindlessHeap, RHI::DescriptorHeap& rtvHeap, RHI::DescriptorHeap& dsvHeap);

    D3D12_RESOURCE_ALLOCATION_INFO GetAllocationInfo(const D3D12_RESOURCE_DESC& desc) override;
    bool CreateHeap(uint64_t size) override;
    void ReleaseHeap() override;
    ID3D12Resource* CreateResource(uint64_t offset, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES initialState,
        const D3D12_CLEAR_VALUE* clearValue, RG::Access usedAccess, std::string_view name, RG::TransientViews& views) override;
    void ReleaseResource(ID3D12Resource* resource, const RG::TransientViews& views) override;

    const Stats& GetStats() const { return m_stats; }
    uint64_t LiveResources() const { return m_stats.resourceCreates - m_stats.resourceReleases; }
    bool HasHeap() const { return static_cast<bool>(m_heap); }

private:
    ID3D12Device* m_device = nullptr;
    RHI::GpuAllocator* m_allocator = nullptr;
    RHI::DeferredReleaseQueue* m_releaseQueue = nullptr;
    RHI::DescriptorHeap* m_bindlessHeap = nullptr;
    RHI::DescriptorHeap* m_rtvHeap = nullptr;
    RHI::DescriptorHeap* m_dsvHeap = nullptr;
    RHI::GpuResource m_heap;
    Stats m_stats;
};
