#include "RenderGraph/BarrierBaseline.h"

#include "RenderGraph/RenderGraph.h"

namespace RG
{
    NaiveBarrierCount CountNaiveBarriers(const RenderGraph& graph)
    {
        NaiveBarrierCount count;
        if (!graph.IsCompiled() || !graph.Errors().empty())
        {
            return count;
        }
        for (const PassHandle pass : graph.ExecutionOrder())
        {
            uint32_t passBarriers = 0;
            for (const PassUsage& usage : graph.Usages(pass))
            {
                const ResourceInfo& resource = graph.Resource(usage.resource);
                if (resource.desc.type != ResourceType::Texture)
                {
                    continue;
                }
                const D3D12_RESOURCE_STATES rest = resource.imported ? resource.importState.initial : D3D12_RESOURCE_STATE_COMMON;
                // 쉬는 상태가 이미 그 접근을 덮는 읽기 상태면 (씬 텍스처의 NON_PIXEL|PIXEL과 SrvPixel 읽기) 단순 방식도 배리어가 없다.
                const D3D12_RESOURCE_STATES needed = ToResourceState(usage.access);
                if (needed == rest || (IsReadOnlyState(rest) && StateContains(rest, needed)))
                {
                    continue;
                }
                const bool whole = usage.range.firstMip == 0 && usage.range.mipCount == resource.desc.MipCount()
                    && usage.range.firstSlice == 0 && usage.range.sliceCount == resource.desc.SliceCount();
                passBarriers += whole ? 1u : static_cast<uint32_t>(usage.range.mipCount) * usage.range.sliceCount;
            }
            if (passBarriers != 0)
            {
                count.barriers += 2 * passBarriers;
                count.calls += 2;
            }
        }
        uint32_t finalBarriers = 0;
        for (const ResourceInfo& resource : graph.Resources())
        {
            if (resource.imported && resource.desc.type == ResourceType::Texture && resource.importState.final != resource.importState.initial)
            {
                ++finalBarriers;
            }
        }
        if (finalBarriers != 0)
        {
            count.barriers += finalBarriers;
            ++count.calls;
        }
        return count;
    }
}
