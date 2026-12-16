#include "RenderGraph/RenderGraph.h"

#include <algorithm>
#include <format>

namespace RG
{
    namespace
    {
        struct AccessName
        {
            Access bit;
            const char* name;
        };

        constexpr AccessName kAccessNames[] = {
            { Access::SrvPixel, "SrvPixel" },
            { Access::SrvNonPixel, "SrvNonPixel" },
            { Access::DepthRead, "DepthRead" },
            { Access::CopySrc, "CopySrc" },
            { Access::IndirectArgs, "IndirectArgs" },
            { Access::VertexOrConstant, "VertexOrConstant" },
            { Access::IndexBuffer, "IndexBuffer" },
            { Access::AccelerationStructureRead, "AccelerationStructureRead" },
            { Access::Uav, "Uav" },
            { Access::RenderTarget, "RenderTarget" },
            { Access::DepthWrite, "DepthWrite" },
            { Access::CopyDst, "CopyDst" },
            { Access::AccelerationStructureBuild, "AccelerationStructureBuild" },
        };

        // ComputeBarriers의 m_subUsed 값: 이 그래프 안에서 앞 패스가 그 서브리소스를 마지막으로 어떻게 썼나 (0이면 아직 안 씀).
        constexpr uint8_t kSubUsedRead = 1;
        constexpr uint8_t kSubUsedWrite = 2;

        // 간선 종류의 세기. 같은 두 패스 사이에 여러 간선이 생기면 센 것 하나만 남긴다.
        int EdgeStrength(EdgeKind kind)
        {
            switch (kind)
            {
            case EdgeKind::ReadAfterWrite: return 2;
            case EdgeKind::WriteAfterWrite: return 1;
            case EdgeKind::WriteAfterRead: return 0;
            }
            return 0;
        }
    }

    D3D12_RESOURCE_STATES ToResourceState(Access access)
    {
        struct Entry
        {
            Access bit;
            D3D12_RESOURCE_STATES state;
        };
        static constexpr Entry kStates[] = {
            { Access::SrvPixel, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE },
            { Access::SrvNonPixel, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE },
            { Access::DepthRead, D3D12_RESOURCE_STATE_DEPTH_READ },
            { Access::CopySrc, D3D12_RESOURCE_STATE_COPY_SOURCE },
            { Access::IndirectArgs, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT },
            { Access::VertexOrConstant, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER },
            { Access::IndexBuffer, D3D12_RESOURCE_STATE_INDEX_BUFFER },
            { Access::AccelerationStructureRead, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE },
            { Access::Uav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS },
            { Access::RenderTarget, D3D12_RESOURCE_STATE_RENDER_TARGET },
            { Access::DepthWrite, D3D12_RESOURCE_STATE_DEPTH_WRITE },
            { Access::CopyDst, D3D12_RESOURCE_STATE_COPY_DEST },
            { Access::AccelerationStructureBuild, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE },
        };
        uint32_t state = 0;
        for (const Entry& entry : kStates)
        {
            if (Any(access & entry.bit))
            {
                state |= static_cast<uint32_t>(entry.state);
            }
        }
        return static_cast<D3D12_RESOURCE_STATES>(state);
    }

    std::string ResourceStateToString(D3D12_RESOURCE_STATES state)
    {
        struct Entry
        {
            D3D12_RESOURCE_STATES bit;
            const char* name;
        };
        static constexpr Entry kNames[] = {
            { D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, "VERTEX_AND_CONSTANT_BUFFER" },
            { D3D12_RESOURCE_STATE_INDEX_BUFFER, "INDEX_BUFFER" },
            { D3D12_RESOURCE_STATE_RENDER_TARGET, "RENDER_TARGET" },
            { D3D12_RESOURCE_STATE_UNORDERED_ACCESS, "UNORDERED_ACCESS" },
            { D3D12_RESOURCE_STATE_DEPTH_WRITE, "DEPTH_WRITE" },
            { D3D12_RESOURCE_STATE_DEPTH_READ, "DEPTH_READ" },
            { D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, "NON_PIXEL_SHADER_RESOURCE" },
            { D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, "PIXEL_SHADER_RESOURCE" },
            { D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, "INDIRECT_ARGUMENT" },
            { D3D12_RESOURCE_STATE_COPY_DEST, "COPY_DEST" },
            { D3D12_RESOURCE_STATE_COPY_SOURCE, "COPY_SOURCE" },
            { D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, "RAYTRACING_ACCELERATION_STRUCTURE" },
        };
        const uint32_t bits = static_cast<uint32_t>(state);
        if (bits == 0)
        {
            return "COMMON";
        }
        std::string text;
        uint32_t named = 0;
        for (const Entry& entry : kNames)
        {
            const uint32_t bit = static_cast<uint32_t>(entry.bit);
            if ((bits & bit) == bit)
            {
                if (!text.empty())
                {
                    text += '|';
                }
                text += entry.name;
                named |= bit;
            }
        }
        if ((bits & ~named) != 0)
        {
            if (!text.empty())
            {
                text += '|';
            }
            text += std::format("0x{:X}", bits & ~named);
        }
        return text;
    }

    std::string AccessToString(Access access)
    {
        if (!Any(access))
        {
            return "None";
        }
        std::string text;
        for (const AccessName& entry : kAccessNames)
        {
            if (Any(access & entry.bit))
            {
                if (!text.empty())
                {
                    text += '|';
                }
                text += entry.name;
            }
        }
        return text;
    }

    const char* EdgeKindName(EdgeKind kind)
    {
        switch (kind)
        {
        case EdgeKind::ReadAfterWrite: return "RAW";
        case EdgeKind::WriteAfterWrite: return "WAW";
        case EdgeKind::WriteAfterRead: return "WAR";
        }
        return "?";
    }

    const char* ErrorCodeName(ErrorCode code)
    {
        switch (code)
        {
        case ErrorCode::InvalidHandle: return "InvalidHandle";
        case ErrorCode::InvalidSubresource: return "InvalidSubresource";
        case ErrorCode::InvalidAccess: return "InvalidAccess";
        case ErrorCode::DeclarationOutOfOrder: return "DeclarationOutOfOrder";
        case ErrorCode::GraphAlreadyCompiled: return "GraphAlreadyCompiled";
        case ErrorCode::DuplicateExecute: return "DuplicateExecute";
        case ErrorCode::ReadBeforeWrite: return "ReadBeforeWrite";
        case ErrorCode::ConflictingAccessInPass: return "ConflictingAccessInPass";
        case ErrorCode::ExportNotWritten: return "ExportNotWritten";
        case ErrorCode::TransientAllocationFailed: return "TransientAllocationFailed";
        case ErrorCode::InvalidAccelerationStructureUsage: return "InvalidAccelerationStructureUsage";
        }
        return "?";
    }

    // --- PassBuilder ---------------------------------------------------------------

    PassBuilder& PassBuilder::Read(ResourceHandle resource, Access access, SubresourceRange range)
    {
        m_graph->AddUsage(m_pass, resource, access, range, false);
        return *this;
    }

    PassBuilder& PassBuilder::Write(ResourceHandle resource, Access access, SubresourceRange range)
    {
        m_graph->AddUsage(m_pass, resource, access, range, true);
        return *this;
    }

    // --- 선언 ------------------------------------------------------------------------

    RenderGraph::~RenderGraph()
    {
        DestroyClosures();
    }

    ResourceHandle RenderGraph::CreateTexture(std::string_view name, const TextureDesc& desc)
    {
        ResourceDesc resourceDesc;
        resourceDesc.type = ResourceType::Texture;
        resourceDesc.texture = desc;
        return AddResource(name, resourceDesc, false, nullptr, {});
    }

    ResourceHandle RenderGraph::CreateBuffer(std::string_view name, const BufferDesc& desc)
    {
        ResourceDesc resourceDesc;
        resourceDesc.type = ResourceType::Buffer;
        resourceDesc.buffer = desc;
        return AddResource(name, resourceDesc, false, nullptr, {});
    }

    ResourceHandle RenderGraph::ImportTexture(std::string_view name, ID3D12Resource* resource, const TextureDesc& desc, ImportState state)
    {
        ResourceDesc resourceDesc;
        resourceDesc.type = ResourceType::Texture;
        resourceDesc.texture = desc;
        return AddResource(name, resourceDesc, true, resource, state);
    }

    ResourceHandle RenderGraph::ImportBuffer(std::string_view name, ID3D12Resource* resource, const BufferDesc& desc, ImportState state)
    {
        ResourceDesc resourceDesc;
        resourceDesc.type = ResourceType::Buffer;
        resourceDesc.buffer = desc;
        return AddResource(name, resourceDesc, true, resource, state);
    }

    ResourceHandle RenderGraph::AddResource(std::string_view name, const ResourceDesc& desc, bool imported, ID3D12Resource* external,
        ImportState state)
    {
        CheckOwner("RenderGraph resource declaration");
        if (m_compiled)
        {
            AddError(ErrorCode::GraphAlreadyCompiled, {}, {}, std::format("resource '{}' declared after Compile", name));
            return {};
        }
        ResourceInfo info;
        info.name = m_arena.CopyString(name);
        info.desc = desc;
        // 0은 1로 본다 (desc를 덜 채운 선언). 서브리소스가 하나도 없는 리소스는 만들지 않는다.
        if (info.desc.type == ResourceType::Texture)
        {
            info.desc.texture.mipLevels = info.desc.texture.mipLevels == 0 ? 1 : info.desc.texture.mipLevels;
            info.desc.texture.arraySize = info.desc.texture.arraySize == 0 ? 1 : info.desc.texture.arraySize;
        }
        info.imported = imported;
        info.external = external;
        info.importState = imported ? state : ImportState{};
        info.subresourceBase = m_subresourceCount;
        m_subresourceCount += info.desc.SubresourceCount();
        m_resources.push_back(info);
        return { static_cast<uint32_t>(m_resources.size() - 1) };
    }

    void RenderGraph::Export(ResourceHandle resource)
    {
        CheckOwner("RenderGraph::Export");
        if (m_compiled)
        {
            AddError(ErrorCode::GraphAlreadyCompiled, {}, resource, "Export after Compile");
            return;
        }
        if (resource.index >= m_resources.size())
        {
            AddError(ErrorCode::InvalidHandle, {}, resource, std::format("Export of invalid resource handle {}", resource.index));
            return;
        }
        m_resources[resource.index].exported = true;
    }

    PassBuilder RenderGraph::AddPass(std::string_view name, PassType type, PassFlags flags)
    {
        CheckOwner("RenderGraph::AddPass");
        if (m_compiled)
        {
            AddError(ErrorCode::GraphAlreadyCompiled, {}, {}, std::format("pass '{}' declared after Compile", name));
            return PassBuilder(*this, {});
        }
        PassInfo info;
        info.name = m_arena.CopyString(name);
        info.type = type;
        info.flags = flags;
        info.usageBegin = static_cast<uint32_t>(m_usages.size());
        m_passes.push_back(info);
        return PassBuilder(*this, { static_cast<uint32_t>(m_passes.size() - 1) });
    }

    bool RenderGraph::CheckDeclarable(PassHandle pass, const char* what)
    {
        CheckOwner("RenderGraph pass declaration");
        if (m_compiled)
        {
            AddError(ErrorCode::GraphAlreadyCompiled, pass, {}, std::format("{} after Compile", what));
            return false;
        }
        if (pass.index >= m_passes.size())
        {
            AddError(ErrorCode::InvalidHandle, pass, {}, std::format("{} on invalid pass handle {}", what, pass.index));
            return false;
        }
        // 패스마다 선언을 연속한 범위로 두므로 마지막 패스에만 덧붙일 수 있다.
        if (pass.index != m_passes.size() - 1)
        {
            AddError(ErrorCode::DeclarationOutOfOrder, pass, {},
                std::format("{} on pass '{}' after a later pass was added", what, m_passes[pass.index].name));
            return false;
        }
        return true;
    }

    void RenderGraph::AddUsage(PassHandle pass, ResourceHandle resource, Access access, SubresourceRange range, bool write)
    {
        const char* verb = write ? "Write" : "Read";
        if (!CheckDeclarable(pass, verb))
        {
            return;
        }
        const PassInfo& passInfo = m_passes[pass.index];
        if (resource.index >= m_resources.size())
        {
            AddError(ErrorCode::InvalidHandle, pass, resource,
                std::format("pass '{}': {} of invalid resource handle {}", passInfo.name, verb, resource.index));
            return;
        }
        const ResourceInfo& resourceInfo = m_resources[resource.index];
        if (write ? !IsSingleWriteAccess(access) : !IsReadOnlyAccess(access))
        {
            AddError(ErrorCode::InvalidAccess, pass, resource,
                std::format("pass '{}': {} of '{}' with access {} ({})", passInfo.name, verb, resourceInfo.name, AccessToString(access),
                    write ? "Write takes exactly one write access" : "Read takes read-only accesses"));
            return;
        }
        // 가속 구조 (결정 0044): 그 비트 하나만, 그리고 상태가 고정된 import 버퍼에만.
        if (IsAccelerationStructureAccess(access))
        {
            const char* problem = nullptr;
            if (Any(access & ~kAccelerationStructureAccessMask))
            {
                problem = "acceleration structure access cannot be combined with other accesses";
            }
            else if (resourceInfo.desc.type != ResourceType::Buffer)
            {
                problem = "acceleration structures are buffers";
            }
            else if (!resourceInfo.imported)
            {
                problem = "acceleration structures must be imported (no transient acceleration structures)";
            }
            else if (resourceInfo.importState.initial != D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE
                || resourceInfo.importState.final != D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE)
            {
                problem = "acceleration structures must be imported with Keep(RAYTRACING_ACCELERATION_STRUCTURE)";
            }
            if (problem != nullptr)
            {
                AddError(ErrorCode::InvalidAccelerationStructureUsage, pass, resource,
                    std::format("pass '{}': {} of '{}' with access {}: {}", passInfo.name, verb, resourceInfo.name, AccessToString(access),
                        problem));
                return;
            }
        }
        else if (resourceInfo.imported && (resourceInfo.importState.initial == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE
            || resourceInfo.importState.final == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE))
        {
            // 가속 구조 버퍼를 다른 상태로 옮기는 선언 (예: SRV로 읽기). D3D12에서 그 버퍼는 상태를 바꿀 수 없다.
            AddError(ErrorCode::InvalidAccelerationStructureUsage, pass, resource,
                std::format("pass '{}': {} of acceleration structure '{}' with access {}", passInfo.name, verb, resourceInfo.name,
                    AccessToString(access)));
            return;
        }

        // 범위를 리소스 크기로 푼다.
        const uint32_t mips = resourceInfo.desc.MipCount();
        const uint32_t slices = resourceInfo.desc.SliceCount();
        const uint32_t mipCount = range.mipCount == SubresourceRange::kAll ? (range.firstMip < mips ? mips - range.firstMip : 0) : range.mipCount;
        const uint32_t sliceCount = range.sliceCount == SubresourceRange::kAll ? (range.firstSlice < slices ? slices - range.firstSlice : 0) : range.sliceCount;
        if (mipCount == 0 || sliceCount == 0 || range.firstMip + mipCount > mips || range.firstSlice + sliceCount > slices)
        {
            AddError(ErrorCode::InvalidSubresource, pass, resource,
                std::format("pass '{}': {} of '{}' mips [{}, +{}) slices [{}, +{}) outside {} mips x {} slices", passInfo.name, verb,
                    resourceInfo.name, range.firstMip, mipCount, range.firstSlice, sliceCount, mips, slices));
            return;
        }

        PassUsage usage;
        usage.resource = resource;
        usage.access = access;
        usage.range = { range.firstMip, static_cast<uint16_t>(mipCount), range.firstSlice, static_cast<uint16_t>(sliceCount) };
        usage.write = write;
        m_usages.push_back(usage);
        ++m_passes[pass.index].usageCount;
    }

    void RenderGraph::SetExecute(PassHandle pass, ExecuteThunk thunk)
    {
        PassInfo& info = m_passes[pass.index];
        if (info.execute)
        {
            AddError(ErrorCode::DuplicateExecute, pass, {}, std::format("pass '{}': Execute set twice", info.name));
            if (thunk.destroy != nullptr)
            {
                thunk.destroy(thunk.closure);
            }
            return;
        }
        info.execute = thunk;
    }

    void RenderGraph::AddError(ErrorCode code, PassHandle pass, ResourceHandle resource, std::string message)
    {
        GraphError error;
        error.code = code;
        error.pass = pass;
        error.resource = resource;
        error.message = std::move(message);
        m_errors.push_back(std::move(error));
    }

    bool RenderGraph::HasError(ErrorCode code) const
    {
        for (const GraphError& error : m_errors)
        {
            if (error.code == code)
            {
                return true;
            }
        }
        return false;
    }

    std::span<const PassUsage> RenderGraph::Usages(PassHandle pass) const
    {
        const PassInfo& info = m_passes[pass.index];
        return std::span<const PassUsage>(m_usages).subspan(info.usageBegin, info.usageCount);
    }

    std::span<const Edge> RenderGraph::IncomingEdges(PassHandle pass) const
    {
        if (!m_compiled)
        {
            return {};
        }
        const uint32_t begin = m_edgeBegin[pass.index];
        const uint32_t end = m_edgeBegin[pass.index + 1];
        return std::span<const Edge>(m_edges).subspan(begin, end - begin);
    }

    // --- 컴파일 ----------------------------------------------------------------------

    bool RenderGraph::Compile(TransientAllocator* allocator)
    {
        CheckOwner("RenderGraph::Compile");
        if (m_compiled)
        {
            AddError(ErrorCode::GraphAlreadyCompiled, {}, {}, "Compile called twice");
            return false;
        }
        m_compiled = true;

        const uint32_t passCount = static_cast<uint32_t>(m_passes.size());
        const uint32_t resourceCount = static_cast<uint32_t>(m_resources.size());
        m_edges.clear();
        m_edgeBegin.assign(passCount + 1, 0);
        m_culled.assign(passCount, 0);
        m_order.clear();
        m_orderPosition.assign(passCount, kInvalidIndex);
        m_lifetimes.assign(resourceCount, ResourceLifetime{});
        m_barriers.clear();
        m_passBarriers.assign(passCount, BarrierBatch{});
        m_finalBarriers = {};
        m_discards.clear();
        m_passDiscards.assign(passCount, BarrierBatch{});
        m_hasTransientMemory = false;
        m_stats = {};
        m_stats.passes = passCount;
        m_stats.resources = resourceCount;
        m_stats.usages = static_cast<uint32_t>(m_usages.size());
        m_stats.subresources = m_subresourceCount;

        // 선언 오류가 있으면 간선을 만들지 않는다 (빠진 선언 위에서 낸 결과는 믿을 수 없다).
        if (!m_errors.empty())
        {
            return false;
        }

        BuildEdges();
        if (!m_errors.empty())
        {
            return false;
        }
        CullPasses();
        ComputeLifetimes();
        CollectTouches();
        if (allocator != nullptr && !RealizeTransients(*allocator))
        {
            return false;
        }
        ComputeBarriers();
        m_stats.edges = static_cast<uint32_t>(m_edges.size());
        return true;
    }

    void RenderGraph::AddEdge(uint32_t from, uint32_t to, EdgeKind kind, uint32_t resource)
    {
        // 같은 두 패스 사이의 간선은 하나로 모은다. 지금 to 패스를 처리하는 중이라 from마다 도장 하나면 된다.
        if (m_edgeStampTo[from] == to)
        {
            Edge& existing = m_edges[m_edgeStampIndex[from]];
            if (EdgeStrength(kind) > EdgeStrength(existing.kind))
            {
                existing.kind = kind;
                existing.resource = { resource };
            }
            return;
        }
        m_edgeStampTo[from] = to;
        m_edgeStampIndex[from] = static_cast<uint32_t>(m_edges.size());
        m_edges.push_back({ { from }, { to }, kind, { resource } });
    }

    void RenderGraph::BuildEdges()
    {
        const uint32_t passCount = static_cast<uint32_t>(m_passes.size());
        m_lastWriter.assign(m_subresourceCount, kInvalidIndex);
        m_readerHead.assign(m_subresourceCount, kInvalidIndex);
        m_readerNodes.clear();
        m_touchPass.assign(m_subresourceCount, kInvalidIndex);
        m_touchAccess.assign(m_subresourceCount, Access::None);
        m_edgeStampTo.assign(passCount, kInvalidIndex);
        m_edgeStampIndex.assign(passCount, 0);

        for (uint32_t p = 0; p < passCount; ++p)
        {
            const PassInfo& pass = m_passes[p];
            m_edgeBegin[p] = static_cast<uint32_t>(m_edges.size());
            for (uint32_t u = pass.usageBegin; u < pass.usageBegin + pass.usageCount; ++u)
            {
                const PassUsage& usage = m_usages[u];
                const uint32_t r = usage.resource.index;
                const ResourceInfo& resource = m_resources[r];
                const uint32_t mipLevels = resource.desc.MipCount();
                bool reportedReadBeforeWrite = false;
                bool reportedConflict = false;
                const uint32_t sliceEnd = uint32_t{ usage.range.firstSlice } + usage.range.sliceCount;
                const uint32_t mipEnd = uint32_t{ usage.range.firstMip } + usage.range.mipCount;
                for (uint32_t slice = usage.range.firstSlice; slice < sliceEnd; ++slice)
                {
                    for (uint32_t mip = usage.range.firstMip; mip < mipEnd; ++mip)
                    {
                        // D3D12 서브리소스 번호와 같은 배치 (mip + slice * mipLevels).
                        const uint32_t s = resource.subresourceBase + mip + slice * mipLevels;

                        // 한 패스 안에서 같은 서브리소스를 다시 선언했다.
                        if (m_touchPass[s] == p)
                        {
                            const Access previous = m_touchAccess[s];
                            if (previous == usage.access)
                            {
                                continue; // 같은 선언을 되풀이함. 한 번만 센다.
                            }
                            if (HasWrite(previous) || usage.write)
                            {
                                // 쓰는 서브리소스를 같은 패스가 다른 접근으로 또 쓴다: 자기 자신에게 의존하는 순환이다.
                                if (!reportedConflict)
                                {
                                    AddError(ErrorCode::ConflictingAccessInPass, { p }, { r },
                                        std::format("pass '{}': '{}' mip {} slice {} used as {} and {} in the same pass", pass.name,
                                            resource.name, mip, slice, AccessToString(previous), AccessToString(usage.access)));
                                    reportedConflict = true;
                                }
                                continue;
                            }
                            m_touchAccess[s] = previous | usage.access; // 읽기끼리는 합친다 (DepthRead | SrvPixel 등)
                        }
                        else
                        {
                            m_touchPass[s] = p;
                            m_touchAccess[s] = usage.access;
                        }

                        const uint32_t writer = m_lastWriter[s];
                        if (!usage.write)
                        {
                            if (writer == kInvalidIndex)
                            {
                                // import한 리소스는 처음부터 내용이 있다. transient는 누군가 먼저 써야 한다.
                                if (!resource.imported && !reportedReadBeforeWrite)
                                {
                                    AddError(ErrorCode::ReadBeforeWrite, { p }, { r },
                                        std::format("pass '{}' reads '{}' mip {} slice {} before any pass writes it", pass.name,
                                            resource.name, mip, slice));
                                    reportedReadBeforeWrite = true;
                                }
                            }
                            else
                            {
                                AddEdge(writer, p, EdgeKind::ReadAfterWrite, r);
                            }
                            const uint32_t head = m_readerHead[s];
                            if (head == kInvalidIndex || m_readerNodes[head].pass != p)
                            {
                                m_readerNodes.push_back({ p, head });
                                m_readerHead[s] = static_cast<uint32_t>(m_readerNodes.size() - 1);
                            }
                        }
                        else
                        {
                            if (writer != kInvalidIndex)
                            {
                                AddEdge(writer, p, EdgeKind::WriteAfterWrite, r);
                            }
                            for (uint32_t node = m_readerHead[s]; node != kInvalidIndex; node = m_readerNodes[node].next)
                            {
                                AddEdge(m_readerNodes[node].pass, p, EdgeKind::WriteAfterRead, r);
                            }
                            m_readerHead[s] = kInvalidIndex;
                            m_lastWriter[s] = p;
                        }
                    }
                }
            }
        }
        m_edgeBegin[passCount] = static_cast<uint32_t>(m_edges.size());

        // 내보내는 transient는 누군가 써야 한다.
        for (uint32_t r = 0; r < m_resources.size(); ++r)
        {
            const ResourceInfo& resource = m_resources[r];
            if (!resource.exported || resource.imported)
            {
                continue;
            }
            bool written = false;
            for (uint32_t s = 0; s < resource.desc.SubresourceCount() && !written; ++s)
            {
                written = m_lastWriter[resource.subresourceBase + s] != kInvalidIndex;
            }
            if (!written)
            {
                AddError(ErrorCode::ExportNotWritten, {}, { r }, std::format("exported resource '{}' is never written", resource.name));
            }
        }
    }

    void RenderGraph::CullPasses()
    {
        const uint32_t passCount = static_cast<uint32_t>(m_passes.size());
        m_root.assign(passCount, 0);
        for (uint32_t p = 0; p < passCount; ++p)
        {
            const PassInfo& pass = m_passes[p];
            if (HasFlag(pass.flags, PassFlags::NeverCull))
            {
                m_root[p] = 1;
                continue;
            }
            for (uint32_t u = pass.usageBegin; u < pass.usageBegin + pass.usageCount; ++u)
            {
                const PassUsage& usage = m_usages[u];
                const ResourceInfo& resource = m_resources[usage.resource.index];
                // 그래프 밖에서 보이는 리소스에 쓰면 출력이다.
                if (usage.write && (resource.imported || resource.exported))
                {
                    m_root[p] = 1;
                    break;
                }
            }
        }

        // 간선은 늘 앞 → 뒤라서 뒤에서 앞으로 한 번 훑으면 된다. 살아 있는 패스가 데이터를 받는 앞 패스를 살린다.
        std::vector<uint8_t>& alive = m_root;
        for (uint32_t p = passCount; p-- > 0;)
        {
            if (!alive[p])
            {
                continue;
            }
            for (uint32_t e = m_edgeBegin[p]; e < m_edgeBegin[p + 1]; ++e)
            {
                if (IsDataEdge(m_edges[e].kind))
                {
                    alive[m_edges[e].from.index] = 1;
                }
            }
        }

        for (uint32_t p = 0; p < passCount; ++p)
        {
            if (alive[p])
            {
                m_orderPosition[p] = static_cast<uint32_t>(m_order.size());
                m_order.push_back({ p });
            }
            else
            {
                m_culled[p] = 1;
                ++m_stats.culledPasses;
            }
        }
    }

    void RenderGraph::ComputeLifetimes()
    {
        for (const PassHandle pass : m_order)
        {
            for (const PassUsage& usage : Usages(pass))
            {
                ResourceLifetime& lifetime = m_lifetimes[usage.resource.index];
                if (!lifetime.firstPass.IsValid())
                {
                    lifetime.firstPass = pass;
                }
                lifetime.lastPass = pass;
                lifetime.usedAccess |= usage.access;
            }
        }
    }

    void RenderGraph::CollectTouches()
    {
        const uint32_t resourceCount = static_cast<uint32_t>(m_resources.size());
        const uint32_t orderCount = static_cast<uint32_t>(m_order.size());
        m_touches.clear();
        m_touchBegin.assign(orderCount + 1, 0);
        m_touchPass.assign(m_subresourceCount, kInvalidIndex);
        m_subTouch.assign(m_subresourceCount, kInvalidIndex);
        m_runHead.assign(m_subresourceCount, kInvalidIndex);
        m_resourceStarted.assign(resourceCount, 0);

        // 1. 남은 패스마다 서브리소스 사용(Touch)을 모은다. 한 패스 안에서 같은 서브리소스의 선언은 접근을 합친다
        //    (컴파일이 쓰기와 다른 접근의 겹침은 이미 오류로 막았다). 그리고 쓰기 뒤 이어지는 읽기들을 run 하나로 묶는다.
        for (uint32_t position = 0; position < orderCount; ++position)
        {
            const uint32_t p = m_order[position].index;
            const uint32_t passBegin = static_cast<uint32_t>(m_touches.size());
            m_touchBegin[position] = passBegin;
            for (const PassUsage& usage : Usages({ p }))
            {
                const uint32_t r = usage.resource.index;
                const ResourceInfo& resource = m_resources[r];
                const uint32_t mipLevels = resource.desc.MipCount();
                const uint32_t sliceEnd = uint32_t{ usage.range.firstSlice } + usage.range.sliceCount;
                const uint32_t mipEnd = uint32_t{ usage.range.firstMip } + usage.range.mipCount;
                for (uint32_t slice = usage.range.firstSlice; slice < sliceEnd; ++slice)
                {
                    for (uint32_t mip = usage.range.firstMip; mip < mipEnd; ++mip)
                    {
                        const uint32_t s = resource.subresourceBase + mip + slice * mipLevels;
                        if (m_touchPass[s] == p)
                        {
                            m_touches[m_subTouch[s]].access |= usage.access;
                            continue;
                        }
                        m_touchPass[s] = p;
                        m_subTouch[s] = static_cast<uint32_t>(m_touches.size());
                        m_touches.push_back({ s, r, usage.access, Access::None, kInvalidIndex, D3D12_RESOURCE_STATE_COMMON });
                    }
                }
            }
            for (uint32_t t = passBegin; t < m_touches.size(); ++t)
            {
                Touch& touch = m_touches[t];
                if (HasWrite(touch.access))
                {
                    m_runHead[touch.subresource] = kInvalidIndex;
                    continue;
                }
                uint32_t head = m_runHead[touch.subresource];
                if (head == kInvalidIndex)
                {
                    head = t;
                    m_runHead[touch.subresource] = t;
                }
                touch.run = head;
                m_touches[head].runAccess |= touch.access;
            }
        }
        m_touchBegin[orderCount] = static_cast<uint32_t>(m_touches.size());

        // import한 리소스의 마지막 사용이 읽기이고 그 읽기 상태가 final(읽기 상태)에 들어 있으면, 그 run을 final 상태로 옮긴다.
        // 예: 밉 생성이 NON_PIXEL로 읽고 끝에 NON_PIXEL|PIXEL로 두는 텍스처는 읽기 전이 한 번으로 끝 상태에 닿는다.
        for (uint32_t r = 0; r < resourceCount; ++r)
        {
            const ResourceInfo& resource = m_resources[r];
            const D3D12_RESOURCE_STATES final = resource.importState.final;
            if (!resource.imported || !IsReadOnlyState(final))
            {
                continue;
            }
            const uint32_t count = resource.desc.SubresourceCount();
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t head = m_runHead[resource.subresourceBase + i];
                if (head != kInvalidIndex && StateContains(final, ToResourceState(m_touches[head].runAccess)))
                {
                    m_touches[head].runExtra = final;
                }
            }
        }

        // 2. 시작 상태. import는 initial. transient 텍스처는 첫 사용 상태(그 상태로 만든다), transient 버퍼는 COMMON
        //    (버퍼는 COMMON으로 만들어지고 첫 사용에서 암묵 승격한다).
        for (const Touch& touch : m_touches)
        {
            const ResourceInfo& resource = m_resources[touch.resource];
            if (!resource.imported && !m_resourceStarted[touch.resource])
            {
                m_resourceStarted[touch.resource] = 1;
                m_lifetimes[touch.resource].initialState =
                    resource.desc.type == ResourceType::Buffer ? D3D12_RESOURCE_STATE_COMMON : TouchState(touch);
            }
        }
        for (uint32_t r = 0; r < resourceCount; ++r)
        {
            if (m_resources[r].imported)
            {
                m_lifetimes[r].initialState = m_resources[r].importState.initial;
            }
        }
    }

    D3D12_RESOURCE_STATES RenderGraph::TouchState(const Touch& touch) const
    {
        // 읽기는 run 전체의 접근을 합친 상태다 (이어지는 읽기 패스가 다시 전이하지 않게).
        if (touch.run == kInvalidIndex)
        {
            return ToResourceState(touch.access);
        }
        const Touch& head = m_touches[touch.run];
        return ToResourceState(head.runAccess) | head.runExtra;
    }

    bool RenderGraph::RealizeTransients(TransientAllocator& allocator)
    {
        const uint32_t resourceCount = static_cast<uint32_t>(m_resources.size());
        const uint32_t orderCount = static_cast<uint32_t>(m_order.size());
        m_transientRequests.clear();
        m_transientResources.clear();
        for (uint32_t r = 0; r < resourceCount; ++r)
        {
            ResourceInfo& resource = m_resources[r];
            const ResourceLifetime& lifetime = m_lifetimes[r];
            if (resource.imported || !lifetime.firstPass.IsValid())
            {
                continue; // import한 것, 남은 패스가 쓰지 않는 transient (메모리를 받지 않는다)
            }
            TransientRequest request;
            request.name = resource.name;
            request.desc = ToD3D12Desc(resource.desc, lifetime.usedAccess);
            const ClearValue& clear = resource.desc.texture.clear;
            const bool clearable = (request.desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0;
            if (resource.desc.type == ResourceType::Texture && clear.valid && clearable)
            {
                request.hasClearValue = true;
                request.clearValue.Format = resource.desc.texture.format;
                if ((request.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0)
                {
                    request.clearValue.DepthStencil.Depth = clear.depth;
                    request.clearValue.DepthStencil.Stencil = clear.stencil;
                }
                else
                {
                    for (int i = 0; i < 4; ++i)
                    {
                        request.clearValue.Color[i] = clear.color[i];
                    }
                }
            }
            request.initialState = lifetime.initialState;
            request.usedAccess = lifetime.usedAccess;
            request.first = m_orderPosition[lifetime.firstPass.index];
            // Export한 것은 그래프 끝까지 산다.
            request.last = resource.exported ? (orderCount > 0 ? orderCount - 1 : 0) : m_orderPosition[lifetime.lastPass.index];
            request.aliasable = !resource.exported;
            m_transientRequests.push_back(request);
            m_transientResources.push_back(r);
        }

        m_transientAllocations.resize(m_transientRequests.size());
        if (!allocator.Allocate(m_transientRequests, m_transientAllocations))
        {
            AddError(ErrorCode::TransientAllocationFailed, {}, {}, std::format("transient allocation failed for {} resources",
                m_transientRequests.size()));
            return false;
        }
        m_hasTransientMemory = true;
        m_stats.transients = allocator.LastStats();

        // 위치마다 활성화할 리소스를 모은다.
        m_activationBegin.assign(orderCount + 1, 0);
        for (size_t i = 0; i < m_transientRequests.size(); ++i)
        {
            const uint32_t r = m_transientResources[i];
            const TransientAllocation& allocation = m_transientAllocations[i];
            ResourceInfo& resource = m_resources[r];
            resource.external = allocation.resource;
            resource.views = allocation.views;
            resource.memoryOffset = allocation.offset;
            resource.memorySize = allocation.size;
            resource.realized = true;
            resource.activated = allocation.activate;
            if (allocation.activate)
            {
                ++m_activationBegin[m_transientRequests[i].first + 1];
            }
        }
        for (uint32_t position = 0; position < orderCount; ++position)
        {
            m_activationBegin[position + 1] += m_activationBegin[position];
        }
        m_activations.assign(m_activationBegin[orderCount], 0);
        std::vector<uint32_t>& cursor = m_edgeStampIndex; // 컴파일 간선 단계가 끝났으므로 작업 배열로 다시 쓴다
        cursor.assign(m_activationBegin.begin(), m_activationBegin.end());
        for (size_t i = 0; i < m_transientRequests.size(); ++i)
        {
            if (m_transientAllocations[i].activate)
            {
                m_activations[cursor[m_transientRequests[i].first]++] = m_transientResources[i];
            }
        }
        return true;
    }

    // --- 배리어 (결정 0027, transient는 0028) --------------------------------------------------

    void RenderGraph::ComputeBarriers()
    {
        const uint32_t resourceCount = static_cast<uint32_t>(m_resources.size());
        const uint32_t orderCount = static_cast<uint32_t>(m_order.size());
        m_subState.assign(m_subresourceCount, D3D12_RESOURCE_STATE_COMMON);
        m_subUsed.assign(m_subresourceCount, 0);
        m_uavStamp.assign(resourceCount, kInvalidIndex);
        m_deactivated.assign(resourceCount, 0);
        m_lastTouchPosition.assign(m_subresourceCount, kInvalidIndex);
        m_splitBegins.clear();

        for (uint32_t r = 0; r < resourceCount; ++r)
        {
            const ResourceInfo& resource = m_resources[r];
            const uint32_t count = resource.desc.SubresourceCount();
            for (uint32_t i = 0; i < count; ++i)
            {
                m_subState[resource.subresourceBase + i] = m_lifetimes[r].initialState;
            }
        }

        // 서브리소스들을 처음 상태로 돌려놓는 전이를 m_pending에 넣는다 (비활성화, 그래프 끝). endPosition은 그 전이가 들어갈 배치의
        // 실행 순서 위치다 (그래프 끝은 orderCount).
        const auto restoreInitial = [this](uint32_t r, uint32_t endPosition)
        {
            const ResourceInfo& resource = m_resources[r];
            const D3D12_RESOURCE_STATES initial = m_lifetimes[r].initialState;
            const uint32_t count = resource.desc.SubresourceCount();
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t s = resource.subresourceBase + i;
                const D3D12_RESOURCE_STATES current = m_subState[s];
                if (current == initial)
                {
                    continue;
                }
                if (resource.desc.type == ResourceType::Buffer && initial == D3D12_RESOURCE_STATE_COMMON)
                {
                    m_subState[s] = initial; // 리스트 끝에서 decay한다 (비활성화는 버퍼 상태와 상관없다)
                    ++m_stats.implicitDecays;
                    continue;
                }
                m_pending.push_back({ r, i, current, initial, SplitBeginPosition(s, endPosition) });
                m_subState[s] = initial;
            }
        };

        // 3. 패스마다 배리어를 만든다. 한 배치 안의 순서: 비활성화 전이, aliasing 배리어, 이 패스의 전이와 UAV 배리어.
        for (uint32_t position = 0; position < orderCount; ++position)
        {
            const uint32_t p = m_order[position].index;
            BarrierBatch& batch = m_passBarriers[p];
            batch.begin = static_cast<uint32_t>(m_barriers.size());
            BarrierBatch& discards = m_passDiscards[p];
            discards.begin = static_cast<uint32_t>(m_discards.size());
            m_pending.clear();

            if (m_hasTransientMemory)
            {
                const uint32_t activationEnd = m_activationBegin[position + 1];
                // 3a. 이 위치에서 메모리를 넘겨받는 리소스와 메모리가 겹치고 이미 수명이 끝난 transient를 처음 상태로 돌려놓는다.
                //     메모리를 넘기기 전(그 리소스가 아직 활성일 때)에 해야 다음 그래프에서 전이 없이 다시 활성화할 수 있다.
                for (uint32_t a = m_activationBegin[position]; a < activationEnd; ++a)
                {
                    const ResourceInfo& incoming = m_resources[m_activations[a]];
                    for (const uint32_t r : m_transientResources)
                    {
                        const ResourceInfo& previous = m_resources[r];
                        if (r == m_activations[a] || m_deactivated[r] || !previous.realized
                            || m_orderPosition[m_lifetimes[r].lastPass.index] >= position
                            || !MemoryOverlaps(previous.memoryOffset, previous.memorySize, incoming.memoryOffset, incoming.memorySize))
                        {
                            continue;
                        }
                        m_deactivated[r] = 1;
                        ++m_stats.deactivations;
                        restoreInitial(r, position);
                    }
                }
                AppendPendingTransitions();

                // 3b. aliasing 배리어. 이 그래프에서 같은 메모리를 바로 앞에 쓴 것이 하나면 그것을 before로, 아니면 NULL(어느 것이든).
                //     렌더 타깃과 깊이는 그 뒤 DiscardResource로 초기화한다 (처음 상태가 RENDER_TARGET, DEPTH_WRITE일 때).
                for (uint32_t a = m_activationBegin[position]; a < activationEnd; ++a)
                {
                    const uint32_t r = m_activations[a];
                    const ResourceInfo& incoming = m_resources[r];
                    uint32_t before = kInvalidIndex;
                    uint32_t beforeLast = 0;
                    uint32_t overlapping = 0;
                    for (const uint32_t other : m_transientResources)
                    {
                        const ResourceInfo& previous = m_resources[other];
                        if (other == r || !previous.realized
                            || m_orderPosition[m_lifetimes[other].lastPass.index] >= position
                            || !MemoryOverlaps(previous.memoryOffset, previous.memorySize, incoming.memoryOffset, incoming.memorySize))
                        {
                            continue;
                        }
                        ++overlapping;
                        const uint32_t last = m_orderPosition[m_lifetimes[other].lastPass.index];
                        if (before == kInvalidIndex || last > beforeLast)
                        {
                            before = other;
                            beforeLast = last;
                        }
                    }
                    BarrierRecord record;
                    record.type = BarrierType::Aliasing;
                    record.resource = { r };
                    record.aliasBefore = overlapping == 1 ? ResourceHandle{ before } : ResourceHandle{};
                    m_barriers.push_back(record);
                    ++m_stats.aliasingBarriers;

                    const D3D12_RESOURCE_STATES initial = m_lifetimes[r].initialState;
                    if (incoming.desc.type == ResourceType::Texture
                        && (initial == D3D12_RESOURCE_STATE_RENDER_TARGET || initial == D3D12_RESOURCE_STATE_DEPTH_WRITE))
                    {
                        m_discards.push_back({ r });
                        ++m_stats.discards;
                    }
                }
            }

            // 3c. 이 패스가 쓰는 서브리소스의 전이와 UAV 배리어.
            for (uint32_t t = m_touchBegin[position]; t < m_touchBegin[position + 1]; ++t)
            {
                const Touch& touch = m_touches[t];
                const uint32_t s = touch.subresource;
                const uint32_t r = touch.resource;
                const ResourceInfo& resource = m_resources[r];
                const D3D12_RESOURCE_STATES target = TouchState(touch);
                const D3D12_RESOURCE_STATES current = m_subState[s];
                if (current == target)
                {
                    // 같은 상태. UAV 쓰기가 이어지면 앞 쓰기가 끝나야 하므로 UAV 배리어 (리소스 전체, 패스마다 한 번).
                    // 그래프 안에서 처음 쓰는 서브리소스는 앞 ExecuteCommandLists와의 사이라 넣지 않는다.
                    if (target == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && m_subUsed[s] && m_uavStamp[r] != p)
                    {
                        m_uavStamp[r] = p;
                        BarrierRecord record;
                        record.type = BarrierType::Uav;
                        record.resource = { r };
                        m_barriers.push_back(record);
                        ++m_stats.uavBarriers;
                    }
                    // 가속 구조 (결정 0044): 상태는 늘 같다. 빌드 뒤의 사용(RAW), 빌드 뒤의 빌드(WAW), 사용 뒤의 빌드(WAR) 사이에
                    // UAV 배리어를 넣는다. 읽기끼리는 넣지 않는다. 그래프 안의 첫 사용은 앞 ExecuteCommandLists와의 사이라 넣지 않는다.
                    else if (target == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE && m_subUsed[s] != 0
                        && (HasWrite(touch.access) || m_subUsed[s] == kSubUsedWrite) && m_uavStamp[r] != p)
                    {
                        m_uavStamp[r] = p;
                        BarrierRecord record;
                        record.type = BarrierType::Uav;
                        record.resource = { r };
                        m_barriers.push_back(record);
                        ++m_stats.uavBarriers;
                        ++m_stats.accelerationStructureBarriers;
                    }
                }
                else if (IsReadOnlyState(current) && IsReadOnlyState(target) && StateContains(current, target))
                {
                    // 이미 필요한 읽기 비트를 모두 가진 읽기 상태다. 좁히지 않는다.
                }
                else if (resource.desc.type == ResourceType::Buffer && current == D3D12_RESOURCE_STATE_COMMON)
                {
                    // 버퍼는 COMMON에서 어떤 상태로든 암묵 승격한다.
                    m_subState[s] = target;
                    ++m_stats.implicitPromotions;
                }
                else
                {
                    m_pending.push_back({ r, s - resource.subresourceBase, current, target, SplitBeginPosition(s, position) });
                    m_subState[s] = target;
                }
                m_subUsed[s] = HasWrite(touch.access) ? kSubUsedWrite : kSubUsedRead;
                m_lastTouchPosition[s] = position;
            }
            AppendPendingTransitions();
            FinishBatch(batch);
            discards.count = static_cast<uint32_t>(m_discards.size()) - discards.begin;
        }

        // 4. 그래프 끝: import한 리소스를 final로 돌려놓는다. final이 COMMON인 버퍼는 리스트 끝에서 decay하므로 넣지 않는다.
        //    메모리를 받은 transient(Export 제외) 중 아직 활성인 것은 처음 상태로 돌려놓는다 (다음 그래프에서 캐시한 리소스를 다시 쓴다).
        m_finalBarriers.begin = static_cast<uint32_t>(m_barriers.size());
        m_pending.clear();
        for (uint32_t r = 0; r < resourceCount; ++r)
        {
            const ResourceInfo& resource = m_resources[r];
            const uint32_t count = resource.desc.SubresourceCount();
            if (resource.imported)
            {
                const D3D12_RESOURCE_STATES final = resource.importState.final;
                for (uint32_t i = 0; i < count; ++i)
                {
                    const uint32_t s = resource.subresourceBase + i;
                    const D3D12_RESOURCE_STATES current = m_subState[s];
                    if (current == final)
                    {
                        continue;
                    }
                    if (resource.desc.type == ResourceType::Buffer && final == D3D12_RESOURCE_STATE_COMMON)
                    {
                        m_subState[s] = D3D12_RESOURCE_STATE_COMMON;
                        ++m_stats.implicitDecays;
                        continue;
                    }
                    m_pending.push_back({ r, i, current, final, SplitBeginPosition(s, orderCount) });
                    m_subState[s] = final;
                }
            }
            else if (resource.realized && !resource.exported && !m_deactivated[r])
            {
                restoreInitial(r, orderCount);
            }
            m_lifetimes[r].finalState = count > 0 ? m_subState[resource.subresourceBase] : D3D12_RESOURCE_STATE_COMMON;
        }
        FlushPendingTransitions(m_finalBarriers);
        if (!m_splitBegins.empty())
        {
            PlaceSplitBegins();
        }
        m_stats.barriers = static_cast<uint32_t>(m_barriers.size());
    }

    uint32_t RenderGraph::SplitBeginPosition(uint32_t s, uint32_t endPosition) const
    {
        if (!m_splitBarriers)
        {
            return kInvalidIndex;
        }
        // 앞 사용 바로 다음 위치. 앞 사용이 없으면(그래프 시작 상태에서의 전이) 첫 배치.
        const uint32_t last = m_lastTouchPosition[s];
        const uint32_t begin = last == kInvalidIndex ? 0 : last + 1;
        return begin < endPosition ? begin : kInvalidIndex;
    }

    void RenderGraph::PlaceSplitBegins()
    {
        // BEGIN_ONLY는 그 위치 패스의 배치 끝에 붙인다: 그 패스가 필요한 전이 뒤, 그 패스의 기록 앞(= 앞 사용 패스 직후).
        // 그 위치에 배리어가 없던 패스는 ResourceBarrier 호출이 하나 는다.
        std::stable_sort(m_splitBegins.begin(), m_splitBegins.end(), [](const SplitBegin& a, const SplitBegin& b)
        {
            return a.position < b.position;
        });
        m_barrierRebuild.clear();
        m_barrierRebuild.reserve(m_barriers.size() + m_splitBegins.size());
        m_stats.barrierBatches = 0;
        size_t next = 0;
        const uint32_t orderCount = static_cast<uint32_t>(m_order.size());
        for (uint32_t position = 0; position < orderCount; ++position)
        {
            BarrierBatch& batch = m_passBarriers[m_order[position].index];
            const uint32_t begin = static_cast<uint32_t>(m_barrierRebuild.size());
            m_barrierRebuild.insert(m_barrierRebuild.end(), m_barriers.begin() + batch.begin, m_barriers.begin() + batch.begin + batch.count);
            while (next < m_splitBegins.size() && m_splitBegins[next].position == position)
            {
                m_barrierRebuild.push_back(m_splitBegins[next].record);
                ++next;
            }
            batch.begin = begin;
            batch.count = static_cast<uint32_t>(m_barrierRebuild.size()) - begin;
            m_stats.barrierBatches += batch.count != 0 ? 1u : 0u;
        }
        const uint32_t finalBegin = static_cast<uint32_t>(m_barrierRebuild.size());
        m_barrierRebuild.insert(m_barrierRebuild.end(), m_barriers.begin() + m_finalBarriers.begin,
            m_barriers.begin() + m_finalBarriers.begin + m_finalBarriers.count);
        m_finalBarriers.begin = finalBegin;
        m_stats.barrierBatches += m_finalBarriers.count != 0 ? 1u : 0u;
        m_barriers.swap(m_barrierRebuild);
    }

    void RenderGraph::AppendPendingTransitions()
    {
        // 리소스별로 모아, 모든 서브리소스가 같은 전이면 ALL_SUBRESOURCES 하나로 묶는다.
        std::sort(m_pending.begin(), m_pending.end(), [](const PendingTransition& a, const PendingTransition& b)
        {
            return a.resource != b.resource ? a.resource < b.resource : a.subresource < b.subresource;
        });
        // split barrier를 켜면 시작 위치도 같아야 묶는다 (BEGIN_ONLY와 END_ONLY가 같은 범위여야 한다). 끄면 시작 위치는 늘 무효라 M4와 같다.
        size_t i = 0;
        while (i < m_pending.size())
        {
            size_t end = i + 1;
            bool uniform = true;
            while (end < m_pending.size() && m_pending[end].resource == m_pending[i].resource)
            {
                uniform = uniform && m_pending[end].before == m_pending[i].before && m_pending[end].after == m_pending[i].after
                    && m_pending[end].beginPosition == m_pending[i].beginPosition;
                ++end;
            }
            const ResourceInfo& resource = m_resources[m_pending[i].resource];
            const bool whole = uniform && end - i == resource.desc.SubresourceCount();
            for (size_t k = i; k < (whole ? i + 1 : end); ++k)
            {
                BarrierRecord record;
                record.type = BarrierType::Transition;
                record.resource = { m_pending[k].resource };
                record.subresource = whole ? D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES : m_pending[k].subresource;
                record.before = m_pending[k].before;
                record.after = m_pending[k].after;
                if (m_pending[k].beginPosition != kInvalidIndex)
                {
                    record.split = BarrierSplit::Begin;
                    m_splitBegins.push_back({ m_pending[k].beginPosition, record });
                    record.split = BarrierSplit::End;
                    ++m_stats.splitBarriers;
                }
                m_barriers.push_back(record);
            }
            i = end;
        }
        m_pending.clear();
    }

    void RenderGraph::FinishBatch(BarrierBatch& batch)
    {
        batch.count = static_cast<uint32_t>(m_barriers.size()) - batch.begin;
        if (batch.count != 0)
        {
            ++m_stats.barrierBatches;
        }
    }

    void RenderGraph::FlushPendingTransitions(BarrierBatch& batch)
    {
        AppendPendingTransitions();
        FinishBatch(batch);
    }

    std::span<const BarrierRecord> RenderGraph::PassBarriers(PassHandle pass) const
    {
        if (!m_compiled || pass.index >= m_passBarriers.size())
        {
            return {};
        }
        const BarrierBatch& batch = m_passBarriers[pass.index];
        return std::span<const BarrierRecord>(m_barriers).subspan(batch.begin, batch.count);
    }

    std::span<const BarrierRecord> RenderGraph::FinalBarriers() const
    {
        if (!m_compiled)
        {
            return {};
        }
        return std::span<const BarrierRecord>(m_barriers).subspan(m_finalBarriers.begin, m_finalBarriers.count);
    }

    std::span<const ResourceHandle> RenderGraph::PassDiscards(PassHandle pass) const
    {
        if (!m_compiled || pass.index >= m_passDiscards.size())
        {
            return {};
        }
        const BarrierBatch& batch = m_passDiscards[pass.index];
        return std::span<const ResourceHandle>(m_discards).subspan(batch.begin, batch.count);
    }

    // --- 리소스와 뷰 (결정 0029) ---------------------------------------------------------

    ID3D12Resource* RenderGraph::GetResource(ResourceHandle resource) const
    {
        return resource.index < m_resources.size() ? m_resources[resource.index].external : nullptr;
    }

    namespace
    {
        // RTV/DSV 범위 안의 (밉, 슬라이스) 자리. 서브리소스 번호와 같은 순서다 (TransientViews 주석).
        D3D12_CPU_DESCRIPTOR_HANDLE TargetView(const TransientViews* views, D3D12_CPU_DESCRIPTOR_HANDLE first, uint32_t stride,
            uint32_t mip, uint32_t slice)
        {
            if (views == nullptr || first.ptr == 0 || mip >= views->mipLevels || slice >= views->arraySize)
            {
                return {};
            }
            return { first.ptr + static_cast<SIZE_T>(mip + slice * views->mipLevels) * stride };
        }
    }

    D3D12_CPU_DESCRIPTOR_HANDLE RenderGraph::Rtv(ResourceHandle resource, uint32_t mip, uint32_t slice) const
    {
        const TransientViews* views = resource.index < m_resources.size() ? m_resources[resource.index].views : nullptr;
        return views != nullptr ? TargetView(views, views->rtv, views->rtvStride, mip, slice) : D3D12_CPU_DESCRIPTOR_HANDLE{};
    }

    D3D12_CPU_DESCRIPTOR_HANDLE RenderGraph::Dsv(ResourceHandle resource, uint32_t mip, uint32_t slice) const
    {
        const TransientViews* views = resource.index < m_resources.size() ? m_resources[resource.index].views : nullptr;
        return views != nullptr ? TargetView(views, views->dsv, views->dsvStride, mip, slice) : D3D12_CPU_DESCRIPTOR_HANDLE{};
    }

    D3D12_CPU_DESCRIPTOR_HANDLE RenderGraph::DsvReadOnly(ResourceHandle resource, uint32_t mip, uint32_t slice) const
    {
        const TransientViews* views = resource.index < m_resources.size() ? m_resources[resource.index].views : nullptr;
        return views != nullptr ? TargetView(views, views->dsvReadOnly, views->dsvStride, mip, slice) : D3D12_CPU_DESCRIPTOR_HANDLE{};
    }

    uint32_t RenderGraph::Srv(ResourceHandle resource) const
    {
        const TransientViews* views = resource.index < m_resources.size() ? m_resources[resource.index].views : nullptr;
        return views != nullptr ? views->srv : kInvalidIndex;
    }

    uint32_t RenderGraph::SrvMip(ResourceHandle resource, uint32_t mip) const
    {
        const TransientViews* views = resource.index < m_resources.size() ? m_resources[resource.index].views : nullptr;
        if (views == nullptr || views->srvMip == kInvalidIndex || mip >= views->mipLevels)
        {
            return kInvalidIndex;
        }
        return views->srvMip + mip;
    }

    uint32_t RenderGraph::Uav(ResourceHandle resource, uint32_t mip) const
    {
        const TransientViews* views = resource.index < m_resources.size() ? m_resources[resource.index].views : nullptr;
        if (views == nullptr || views->uav == kInvalidIndex || mip >= views->mipLevels)
        {
            return kInvalidIndex;
        }
        return views->uav + mip;
    }

    // --- 실행 ------------------------------------------------------------------------

    void RenderGraph::SubmitBarriers(ID3D12GraphicsCommandList* list, const BarrierBatch& batch)
    {
        if (list == nullptr || batch.count == 0)
        {
            return;
        }
        m_barrierScratch.resize(batch.count);
        for (uint32_t i = 0; i < batch.count; ++i)
        {
            const BarrierRecord& record = m_barriers[batch.begin + i];
            D3D12_RESOURCE_BARRIER& barrier = m_barrierScratch[i];
            barrier = {};
            barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            if (record.type == BarrierType::Uav)
            {
                barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                barrier.UAV.pResource = m_resources[record.resource.index].external;
            }
            else if (record.type == BarrierType::Aliasing)
            {
                barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
                barrier.Aliasing.pResourceBefore = record.aliasBefore.IsValid() ? m_resources[record.aliasBefore.index].external : nullptr;
                barrier.Aliasing.pResourceAfter = m_resources[record.resource.index].external;
            }
            else
            {
                barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                barrier.Flags = record.split == BarrierSplit::Begin ? D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY
                              : record.split == BarrierSplit::End   ? D3D12_RESOURCE_BARRIER_FLAG_END_ONLY
                                                                    : D3D12_RESOURCE_BARRIER_FLAG_NONE;
                barrier.Transition.pResource = m_resources[record.resource.index].external;
                barrier.Transition.Subresource = record.subresource;
                barrier.Transition.StateBefore = record.before;
                barrier.Transition.StateAfter = record.after;
            }
        }
        list->ResourceBarrier(batch.count, m_barrierScratch.data());
    }

    void RenderGraph::Execute(ID3D12GraphicsCommandList* list, PassObserver* observer)
    {
        CheckOwner("RenderGraph::Execute");
        if (!m_compiled || !m_errors.empty())
        {
            return;
        }
        for (const PassHandle pass : m_order)
        {
            SubmitBarriers(list, m_passBarriers[pass.index]);
            // 첫 사용 초기화: aliasing 배리어로 넘겨받은 렌더 타깃과 깊이 (결정 0028).
            if (list != nullptr)
            {
                const BarrierBatch& discards = m_passDiscards[pass.index];
                for (uint32_t d = discards.begin; d < discards.begin + discards.count; ++d)
                {
                    list->DiscardResource(m_resources[m_discards[d].index].external, nullptr);
                }
            }
            const PassInfo& info = m_passes[pass.index];
            if (observer != nullptr)
            {
                observer->ExecutePass(info, list, info.execute);
            }
            else
            {
                info.execute.Invoke(list);
            }
        }
        SubmitBarriers(list, m_finalBarriers);
    }

    void RenderGraph::BindOwnerThread(OwnerViolationHandler handler)
    {
        m_ownerViolation = handler;
        m_ownerThread.store(static_cast<uint32_t>(::GetCurrentThreadId()), std::memory_order_relaxed);
    }

    void RenderGraph::UnbindOwnerThread()
    {
        m_ownerThread.store(0, std::memory_order_relaxed);
    }

    void RenderGraph::CheckOwner([[maybe_unused]] const char* what) const
    {
        if constexpr (kOwnerChecksEnabled)
        {
            const uint32_t owner = m_ownerThread.load(std::memory_order_relaxed);
            if (owner == 0 || m_ownerViolation == nullptr)
            {
                return;
            }
            const uint32_t caller = static_cast<uint32_t>(::GetCurrentThreadId());
            if (caller != owner)
            {
                m_ownerViolation(what, owner, caller);
            }
        }
    }

    void RenderGraph::DestroyClosures()
    {
        for (PassInfo& pass : m_passes)
        {
            if (pass.execute.destroy != nullptr)
            {
                pass.execute.destroy(pass.execute.closure);
            }
            pass.execute = {};
        }
    }

    void RenderGraph::Reset()
    {
        CheckOwner("RenderGraph::Reset");
        DestroyClosures();
        m_passes.clear();
        m_resources.clear();
        m_usages.clear();
        m_errors.clear();
        m_subresourceCount = 0;
        m_compiled = false;
        m_edges.clear();
        m_order.clear();
        m_barriers.clear();
        m_passBarriers.clear();
        m_finalBarriers = {};
        m_discards.clear();
        m_passDiscards.clear();
        m_hasTransientMemory = false;
        m_arena.Reset();
    }
}
