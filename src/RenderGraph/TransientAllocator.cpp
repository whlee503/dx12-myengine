#include "RenderGraph/TransientAllocator.h"

#include <algorithm>
#include <numeric>

namespace RG
{
    const char* PlacementPolicyName(PlacementPolicy policy)
    {
        switch (policy)
        {
        case PlacementPolicy::SizeDescending: return "size-descending";
        case PlacementPolicy::ExecutionOrder: return "execution-order";
        case PlacementPolicy::NoAliasing: return "no-aliasing";
        }
        return "?";
    }

    uint64_t PlaceTransients(std::span<const PlacementRequest> requests, PlacementPolicy policy, std::span<uint64_t> offsets)
    {
        const size_t count = requests.size();
        std::vector<uint32_t> order(count);
        std::iota(order.begin(), order.end(), 0u);
        if (policy == PlacementPolicy::SizeDescending)
        {
            std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b)
            {
                const PlacementRequest& ra = requests[a];
                const PlacementRequest& rb = requests[b];
                // 함께 사는 것(Export)을 먼저, 그다음 큰 것, 같으면 먼저 쓰는 것.
                if (ra.aliasable != rb.aliasable)
                {
                    return !ra.aliasable;
                }
                if (ra.size != rb.size)
                {
                    return ra.size > rb.size;
                }
                return ra.first < rb.first;
            });
        }
        else if (policy == PlacementPolicy::ExecutionOrder)
        {
            std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b)
            {
                return requests[a].first < requests[b].first;
            });
        }

        struct Interval
        {
            uint64_t begin;
            uint64_t end;
        };
        std::vector<Interval> busy;
        std::vector<uint32_t> placed;
        placed.reserve(count);
        uint64_t heapEnd = 0;
        for (const uint32_t i : order)
        {
            const PlacementRequest& request = requests[i];
            const uint64_t alignment = std::max<uint64_t>(request.alignment, 1);
            uint64_t offset = 0;
            if (policy == PlacementPolicy::NoAliasing)
            {
                offset = AlignUp(heapEnd, alignment);
            }
            else
            {
                // 수명이 겹치는 이미 놓인 것들의 메모리 구간을 시작 순서로 보고, 들어갈 수 있는 가장 낮은 틈을 찾는다.
                busy.clear();
                for (const uint32_t j : placed)
                {
                    if (LifetimesOverlap(request, requests[j]))
                    {
                        busy.push_back({ offsets[j], offsets[j] + requests[j].size });
                    }
                }
                std::sort(busy.begin(), busy.end(), [](const Interval& a, const Interval& b) { return a.begin < b.begin; });
                uint64_t candidate = 0;
                for (const Interval& interval : busy)
                {
                    if (AlignUp(candidate, alignment) + request.size <= interval.begin)
                    {
                        break;
                    }
                    candidate = std::max(candidate, interval.end);
                }
                offset = AlignUp(candidate, alignment);
            }
            offsets[i] = offset;
            heapEnd = std::max(heapEnd, offset + request.size);
            placed.push_back(i);
        }
        if (policy != PlacementPolicy::NoAliasing)
        {
            // 정렬이 섞이면 first-fit이 차례로 놓은 것보다 클 수 있다 (무작위 시험에서 드물게 나왔다). 그때는 차례 배치를 쓴다.
            uint64_t sequentialEnd = 0;
            for (const PlacementRequest& request : requests)
            {
                sequentialEnd = AlignUp(sequentialEnd, std::max<uint64_t>(request.alignment, 1)) + request.size;
            }
            if (sequentialEnd < heapEnd)
            {
                return PlaceTransients(requests, PlacementPolicy::NoAliasing, offsets);
            }
        }
        return heapEnd;
    }

    // --- desc ------------------------------------------------------------------------------

    D3D12_RESOURCE_DESC ToD3D12Desc(const ResourceDesc& desc, Access usedAccess)
    {
        D3D12_RESOURCE_DESC out{};
        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
        if (Any(usedAccess & Access::Uav))
        {
            flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        if (desc.type == ResourceType::Buffer)
        {
            out.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            out.Width = desc.buffer.size;
            out.Height = 1;
            out.DepthOrArraySize = 1;
            out.MipLevels = 1;
            out.Format = DXGI_FORMAT_UNKNOWN;
            out.SampleDesc = { 1, 0 };
            out.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            out.Flags = flags;
            return out;
        }
        if (Any(usedAccess & Access::RenderTarget))
        {
            flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        }
        if (Any(usedAccess & (Access::DepthWrite | Access::DepthRead)))
        {
            flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
            if (!Any(usedAccess & (Access::SrvPixel | Access::SrvNonPixel)))
            {
                flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
            }
        }
        const TextureDesc& texture = desc.texture;
        out.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        out.Width = texture.width;
        out.Height = texture.height;
        out.DepthOrArraySize = texture.arraySize;
        out.MipLevels = texture.mipLevels;
        out.Format = texture.format;
        out.SampleDesc = { std::max(texture.sampleCount, 1u), 0 };
        out.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        out.Flags = flags;
        return out;
    }

    DXGI_FORMAT ShaderResourceFormat(DXGI_FORMAT format)
    {
        switch (format)
        {
        case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        default: return format;
        }
    }

    bool SameDesc(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b)
    {
        // 구조체에 채움 바이트가 있어 memcmp를 쓰지 않는다.
        return a.Dimension == b.Dimension && a.Alignment == b.Alignment && a.Width == b.Width && a.Height == b.Height
            && a.DepthOrArraySize == b.DepthOrArraySize && a.MipLevels == b.MipLevels && a.Format == b.Format
            && a.SampleDesc.Count == b.SampleDesc.Count && a.SampleDesc.Quality == b.SampleDesc.Quality && a.Layout == b.Layout
            && a.Flags == b.Flags;
    }

    namespace
    {
        bool SameClearValue(bool hasA, const D3D12_CLEAR_VALUE& a, bool hasB, const D3D12_CLEAR_VALUE& b)
        {
            if (hasA != hasB)
            {
                return false;
            }
            if (!hasA)
            {
                return true;
            }
            return a.Format == b.Format && a.Color[0] == b.Color[0] && a.Color[1] == b.Color[1] && a.Color[2] == b.Color[2]
                && a.Color[3] == b.Color[3];
            // DepthStencil은 Color와 같은 자리를 쓴다 (union). Color 네 값을 비교하면 깊이와 스텐실도 비교된다.
        }

        bool SamePlacement(const PlacementRequest& a, const PlacementRequest& b)
        {
            return a.size == b.size && a.alignment == b.alignment && a.first == b.first && a.last == b.last && a.aliasable == b.aliasable;
        }
    }

    // --- 할당기 ------------------------------------------------------------------------------

    TransientAllocator::~TransientAllocator()
    {
        // 소멸 전에 Trim해야 한다 (백엔드가 먼저 사라질 수 있다). 남은 것이 있어도 백엔드를 부르지 않는다.
    }

    void TransientAllocator::Initialize(TransientBackend& backend, PlacementPolicy policy)
    {
        m_backend = &backend;
        m_policy = policy;
    }

    D3D12_RESOURCE_ALLOCATION_INFO TransientAllocator::AllocationInfo(const D3D12_RESOURCE_DESC& desc)
    {
        for (const InfoCacheEntry& entry : m_infoCache)
        {
            if (SameDesc(entry.desc, desc))
            {
                return entry.info;
            }
        }
        const D3D12_RESOURCE_ALLOCATION_INFO info = m_backend->GetAllocationInfo(desc);
        // desc 종류는 적다 (프레임 그래프 수십 개). 크기 변경마다 새 desc가 생기므로 오래된 것은 앞에서 버린다.
        constexpr size_t kMaxInfoCache = 256;
        if (m_infoCache.size() >= kMaxInfoCache)
        {
            m_infoCache.erase(m_infoCache.begin(), m_infoCache.begin() + kMaxInfoCache / 2);
        }
        m_infoCache.push_back({ desc, info });
        return info;
    }

    void TransientAllocator::ReleaseEntries()
    {
        for (const std::unique_ptr<Entry>& entry : m_entries)
        {
            m_backend->ReleaseResource(entry->resource, entry->views);
        }
        m_entries.clear();
    }

    void TransientAllocator::Trim()
    {
        if (m_backend == nullptr)
        {
            return;
        }
        ReleaseEntries();
        if (m_heapBytes != 0)
        {
            m_backend->ReleaseHeap();
            m_heapBytes = 0;
        }
        m_lastPlacement.clear();
        m_lastOffsets.clear();
        m_infoCache.clear();
        ++m_layoutGeneration;
    }

    bool TransientAllocator::Allocate(std::span<const TransientRequest> requests, std::span<TransientAllocation> out)
    {
        ++m_allocateIndex;
        m_stats = {};
        const size_t count = requests.size();
        m_stats.resources = static_cast<uint32_t>(count);

        // 1. 크기와 정렬, 배치 요청.
        m_placement.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            const TransientRequest& request = requests[i];
            const D3D12_RESOURCE_ALLOCATION_INFO info = AllocationInfo(request.desc);
            m_placement[i] = { info.SizeInBytes, info.Alignment, request.first, request.last, request.aliasable };
        }

        // 2. 배치. 요청이 앞 Allocate와 같으면 그 결과를 그대로 쓴다 (프레임 그래프는 보통 매 프레임 같다).
        bool same = m_lastPlacement.size() == count;
        for (size_t i = 0; same && i < count; ++i)
        {
            same = SamePlacement(m_lastPlacement[i], m_placement[i]);
        }
        if (!same)
        {
            m_lastOffsets.resize(count);
            m_lastRequiredBytes = PlaceTransients(m_placement, m_policy, m_lastOffsets);
            m_policyBytes[static_cast<size_t>(m_policy)] = m_lastRequiredBytes;
            // 다른 방식의 크기도 남긴다 (배치가 바뀔 때만 계산한다. 0028 근거).
            m_scratchOffsets.resize(count);
            for (const PlacementPolicy other : { PlacementPolicy::SizeDescending, PlacementPolicy::ExecutionOrder, PlacementPolicy::NoAliasing })
            {
                if (other != m_policy)
                {
                    m_policyBytes[static_cast<size_t>(other)] = PlaceTransients(m_placement, other, m_scratchOffsets);
                }
            }
            m_lastPlacement = m_placement;
            ++m_layoutGeneration;
            m_stats.placementComputed = true;
        }
        m_stats.requiredBytes = m_lastRequiredBytes;
        m_stats.unaliasedBytes = m_policyBytes[static_cast<size_t>(PlacementPolicy::NoAliasing)];

        // 3. 힙. 모자라면 바꾼다. 옛 힙 위의 리소스는 모두 놓는다 (지연 삭제).
        if (count > 0 && m_lastRequiredBytes > m_heapBytes)
        {
            ReleaseEntries();
            if (m_heapBytes != 0)
            {
                m_backend->ReleaseHeap();
                m_heapBytes = 0;
            }
            const uint64_t heapBytes = AlignUp(m_lastRequiredBytes, kHeapAlignment);
            if (!m_backend->CreateHeap(heapBytes))
            {
                return false;
            }
            m_heapBytes = heapBytes;
            ++m_stats.heapCreates;
            ++m_totalHeapCreates;
            ++m_layoutGeneration;
        }
        m_stats.heapBytes = m_heapBytes;

        // 4. 이 그래프 안에서 메모리를 나누는 것.
        m_aliased.assign(count, 0);
        for (size_t i = 0; i < count; ++i)
        {
            for (size_t j = i + 1; j < count; ++j)
            {
                if (MemoryOverlaps(m_lastOffsets[i], m_placement[i].size, m_lastOffsets[j], m_placement[j].size))
                {
                    m_aliased[i] = 1;
                    m_aliased[j] = 1;
                }
            }
        }

        // 5. 캐시. (desc, clear 값, 처음 상태, 접근, 오프셋)이 같고 이 Allocate에서 아직 내주지 않은 항목을 쓴다.
        for (size_t i = 0; i < count; ++i)
        {
            const TransientRequest& request = requests[i];
            const uint64_t offset = m_lastOffsets[i];
            Entry* found = nullptr;
            if (request.aliasable)
            {
                for (const std::unique_ptr<Entry>& entry : m_entries)
                {
                    if (entry->lastUse != m_allocateIndex && entry->aliasable && entry->offset == offset && entry->state == request.initialState
                        && entry->usedAccess == request.usedAccess && SameDesc(entry->desc, request.desc)
                        && SameClearValue(entry->hasClearValue, entry->clearValue, request.hasClearValue, request.clearValue))
                    {
                        found = entry.get();
                        break;
                    }
                }
            }
            TransientAllocation& allocation = out[i];
            allocation = {};
            if (found != nullptr)
            {
                ++m_stats.cacheHits;
                // 지난 사용 뒤 배치가 바뀌었으면 그 사이 다른 리소스가 이 메모리를 썼을 수 있다.
                allocation.activate = m_aliased[i] != 0 || found->layoutGeneration != m_layoutGeneration;
            }
            else
            {
                auto entry = std::make_unique<Entry>();
                entry->desc = request.desc;
                entry->hasClearValue = request.hasClearValue;
                entry->clearValue = request.clearValue;
                entry->state = request.initialState;
                entry->usedAccess = request.usedAccess;
                entry->offset = offset;
                entry->aliasable = request.aliasable;
                entry->resource = m_backend->CreateResource(offset, request.desc, request.initialState,
                    request.hasClearValue ? &request.clearValue : nullptr, request.usedAccess, request.name, entry->views);
                if (entry->resource == nullptr)
                {
                    return false;
                }
                found = entry.get();
                m_entries.push_back(std::move(entry));
                ++m_stats.cacheMisses;
                ++m_totalCreated;
                allocation.created = true;
                allocation.activate = true;
            }
            found->lastUse = m_allocateIndex;
            found->layoutGeneration = m_layoutGeneration;
            allocation.resource = found->resource;
            allocation.views = &found->views;
            allocation.offset = offset;
            allocation.size = m_placement[i].size;
            if (allocation.activate)
            {
                ++m_stats.activations;
            }
            if (m_aliased[i] != 0)
            {
                ++m_stats.aliasedResources;
            }
        }

        // 6. 오래 쓰이지 않은 항목과 지난 그래프의 Export 항목(캐시하지 않는다)을 놓는다.
        for (size_t e = 0; e < m_entries.size();)
        {
            Entry& entry = *m_entries[e];
            const bool stale = entry.lastUse + kEvictAfterAllocates < m_allocateIndex;
            const bool oldExport = !entry.aliasable && entry.lastUse != m_allocateIndex;
            if (stale || oldExport)
            {
                m_backend->ReleaseResource(entry.resource, entry.views);
                m_entries.erase(m_entries.begin() + static_cast<ptrdiff_t>(e));
                ++m_stats.evictions;
                continue;
            }
            ++e;
        }
        return true;
    }
}
