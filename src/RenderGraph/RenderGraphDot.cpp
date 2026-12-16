#include "RenderGraph/RenderGraphDot.h"

#include "RenderGraph/BarrierBaseline.h"
#include "RenderGraph/RenderGraph.h"

#include <format>
#include <fstream>
#include <vector>

namespace RG
{
    namespace
    {
        const char* FormatName(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_UNKNOWN: return "UNKNOWN";
            case DXGI_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "R8G8B8A8_UNORM_SRGB";
            case DXGI_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "B8G8R8A8_UNORM_SRGB";
            case DXGI_FORMAT_R10G10B10A2_UNORM: return "R10G10B10A2_UNORM";
            case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10_FLOAT";
            case DXGI_FORMAT_R16G16B16A16_FLOAT: return "R16G16B16A16_FLOAT";
            case DXGI_FORMAT_R16G16_FLOAT: return "R16G16_FLOAT";
            case DXGI_FORMAT_R16G16_UNORM: return "R16G16_UNORM";
            case DXGI_FORMAT_R32G32B32A32_FLOAT: return "R32G32B32A32_FLOAT";
            case DXGI_FORMAT_R32_FLOAT: return "R32_FLOAT";
            case DXGI_FORMAT_R32_UINT: return "R32_UINT";
            case DXGI_FORMAT_R32_TYPELESS: return "R32_TYPELESS";
            case DXGI_FORMAT_D32_FLOAT: return "D32_FLOAT";
            case DXGI_FORMAT_D16_UNORM: return "D16_UNORM";
            case DXGI_FORMAT_D24_UNORM_S8_UINT: return "D24_UNORM_S8_UINT";
            default: return nullptr;
            }
        }

        // dot 큰따옴표 문자열 안에 넣을 수 있게 한다.
        std::string Escape(std::string_view text)
        {
            std::string out;
            out.reserve(text.size());
            for (const char c : text)
            {
                if (c == '"' || c == '\\')
                {
                    out += '\\';
                    out += c;
                }
                else if (c == '\n' || c == '\r')
                {
                    out += ' ';
                }
                else
                {
                    out += c;
                }
            }
            return out;
        }

        // 주석 줄에 넣을 수 있게 줄바꿈만 없앤다.
        std::string OneLine(std::string_view text)
        {
            std::string out(text);
            for (char& c : out)
            {
                if (c == '\n' || c == '\r')
                {
                    c = ' ';
                }
            }
            return out;
        }

        std::string DescText(const ResourceDesc& desc)
        {
            if (desc.type == ResourceType::Buffer)
            {
                return std::format("buffer {} B", desc.buffer.size);
            }
            const TextureDesc& t = desc.texture;
            const char* format = FormatName(t.format);
            std::string text = format != nullptr ? std::format("{}x{} {}", t.width, t.height, format)
                                                 : std::format("{}x{} format {}", t.width, t.height, static_cast<int>(t.format));
            if (t.mipLevels > 1)
            {
                text += std::format(", {} mips", t.mipLevels);
            }
            if (t.arraySize > 1)
            {
                text += std::format(", {} slices", t.arraySize);
            }
            if (t.sampleCount > 1)
            {
                text += std::format(", {}x MSAA", t.sampleCount);
            }
            return text;
        }

        // 전체 범위면 빈 문자열.
        std::string RangeText(const SubresourceRange& range, const ResourceDesc& desc)
        {
            std::string text;
            if (range.firstMip != 0 || range.mipCount != desc.MipCount())
            {
                text += range.mipCount == 1 ? std::format("mip {}", range.firstMip)
                                            : std::format("mips {}-{}", range.firstMip, range.firstMip + range.mipCount - 1);
            }
            if (range.firstSlice != 0 || range.sliceCount != desc.SliceCount())
            {
                if (!text.empty())
                {
                    text += ", ";
                }
                text += range.sliceCount == 1 ? std::format("slice {}", range.firstSlice)
                                              : std::format("slices {}-{}", range.firstSlice, range.firstSlice + range.sliceCount - 1);
            }
            return text;
        }

        const char* PassTypeName(PassType type)
        {
            switch (type)
            {
            case PassType::Raster: return "raster";
            case PassType::Compute: return "compute";
            case PassType::Copy: return "copy";
            }
            return "?";
        }

        const char* PassFillColor(PassType type)
        {
            switch (type)
            {
            case PassType::Raster: return "#cfe2ff";
            case PassType::Compute: return "#d1f2d6";
            case PassType::Copy: return "#ffe8c2";
            }
            return "white";
        }
    }

    std::string ToDot(const RenderGraph& graph)
    {
        const bool compiled = graph.IsCompiled();
        const auto passes = graph.Passes();
        const auto resources = graph.Resources();

        std::string out;
        out.reserve(256 + passes.size() * 160 + resources.size() * 128);
        out += "digraph RenderGraph {\n";
        if (compiled)
        {
            out += std::format("  // {} passes ({} culled), {} resources, {} dependency edges\n", passes.size(),
                graph.Errors().empty() ? graph.Stats().culledPasses : 0u, resources.size(), graph.Edges().size());
            if (graph.Errors().empty())
            {
                // 배리어 수와 비교 기준 (M4-4 측정, BarrierBaseline.h).
                const CompileStats& stats = graph.Stats();
                const NaiveBarrierCount naive = CountNaiveBarriers(graph);
                out += std::format("  // barriers {} in {} calls (UAV {}, aliasing {}), discards {}; naive per-pass baseline {} in {} calls\n",
                    stats.barriers, stats.barrierBatches, stats.uavBarriers, stats.aliasingBarriers, stats.discards, naive.barriers,
                    naive.calls);
                if (stats.splitBarriers != 0)
                {
                    // split barrier (결정 0036). 아래 점선 간선이 BEGIN_ONLY 패스에서 END_ONLY 패스(또는 그래프 끝)로 간다.
                    out += std::format("  // split barriers {} (BEGIN_ONLY after the previous use, END_ONLY before the next use)\n", stats.splitBarriers);
                }
                if (stats.transients.resources != 0)
                {
                    out += std::format("  // transient heap {:.2f} MiB (used {:.2f}, without aliasing {:.2f}), {} transients\n",
                        static_cast<double>(stats.transients.heapBytes) / (1024.0 * 1024.0),
                        static_cast<double>(stats.transients.requiredBytes) / (1024.0 * 1024.0),
                        static_cast<double>(stats.transients.unaliasedBytes) / (1024.0 * 1024.0), stats.transients.resources);
                }
            }
        }
        else
        {
            out += std::format("  // {} passes, {} resources (not compiled: no culling information)\n", passes.size(), resources.size());
        }
        for (const GraphError& error : graph.Errors())
        {
            out += std::format("  // error {}: {}\n", ErrorCodeName(error.code), OneLine(error.message));
        }
        out += "  rankdir=LR;\n";
        out += "  node [fontname=\"Consolas\", fontsize=10];\n";
        out += "  edge [fontname=\"Consolas\", fontsize=9];\n";

        const bool showCulling = compiled && graph.Errors().empty();
        std::vector<uint32_t> version(resources.size(), 0);
        std::vector<uint8_t> versionZeroEmitted(resources.size(), 0);
        std::vector<uint8_t> referenced(resources.size(), 0);
        std::vector<uint8_t> descShown(resources.size(), 0);

        const auto resourceShape = [&](const ResourceInfo& info)
        {
            if (info.imported)
            {
                return "shape=doubleoctagon";
            }
            return info.exported ? "shape=ellipse, penwidth=2" : "shape=ellipse";
        };
        const auto resourceKind = [](const ResourceInfo& info)
        {
            return info.imported ? "imported" : info.exported ? "transient, exported" : "transient";
        };
        const auto emitVersion = [&](uint32_t r, uint32_t v, bool culledProducer)
        {
            const ResourceInfo& info = resources[r];
            std::string label = std::format("{} v{}", Escape(info.name), v);
            if (v == 0)
            {
                label += info.imported ? "\\n(external contents)" : "\\n(never written)";
            }
            // 리소스의 첫 노드에 desc와 수명을 붙인다.
            if (!descShown[r])
            {
                descShown[r] = 1;
                label += std::format("\\n{}\\n{}", DescText(info.desc), resourceKind(info));
                if (showCulling)
                {
                    const ResourceLifetime& lifetime = graph.Lifetime({ r });
                    if (lifetime.firstPass.IsValid())
                    {
                        label += std::format("\\nlifetime #{}..#{}", graph.OrderPosition(lifetime.firstPass), graph.OrderPosition(lifetime.lastPass));
                    }
                    else
                    {
                        label += "\\nunused after culling";
                    }
                }
                // transient 메모리 (Compile(allocator) 뒤, 결정 0028): 힙 안 오프셋과 크기.
                if (info.realized)
                {
                    label += std::format("\\nheap @{:.2f} MiB +{:.2f} MiB{}", static_cast<double>(info.memoryOffset) / (1024.0 * 1024.0),
                        static_cast<double>(info.memorySize) / (1024.0 * 1024.0), info.activated ? " (activated)" : "");
                }
            }
            std::string style = culledProducer ? ", style=dashed, color=gray50, fontcolor=gray50"
                                : (v == 0 && !info.imported) ? ", color=red, fontcolor=red"
                                                              : "";
            out += std::format("  r{}_{} [{}, label=\"{}\"{}];\n", r, v, resourceShape(info), label, style);
        };

        for (uint32_t p = 0; p < passes.size(); ++p)
        {
            const PassInfo& pass = passes[p];
            const PassHandle handle{ p };
            const bool culled = showCulling && graph.IsCulled(handle);
            std::string label;
            if (showCulling && !culled)
            {
                label = std::format("#{} {}", graph.OrderPosition(handle), Escape(pass.name));
            }
            else
            {
                label = Escape(pass.name);
            }
            label += std::format("\\n({}{})", PassTypeName(pass.type), HasFlag(pass.flags, PassFlags::NeverCull) ? ", never cull" : "");
            if (culled)
            {
                label += "\\nculled";
                out += std::format("  p{} [shape=box, style=\"dashed,filled\", fillcolor=\"#eeeeee\", color=gray50, fontcolor=gray40, label=\"{}\"];\n",
                    p, label);
            }
            else
            {
                out += std::format("  p{} [shape=box, style=filled, fillcolor=\"{}\", label=\"{}\"];\n", p, PassFillColor(pass.type), label);
            }
            const char* edgeStyle = culled ? ", style=dashed, color=gray60, fontcolor=gray50" : "";

            const auto usages = graph.Usages(handle);
            // 읽기를 먼저 잇는다: 이 패스가 쓰기 전의 판을 읽는다.
            for (const PassUsage& usage : usages)
            {
                if (usage.write)
                {
                    continue;
                }
                const uint32_t r = usage.resource.index;
                referenced[r] = 1;
                const uint32_t v = version[r];
                if (v == 0 && !versionZeroEmitted[r])
                {
                    emitVersion(r, 0, false);
                    versionZeroEmitted[r] = 1;
                }
                const std::string range = RangeText(usage.range, resources[r].desc);
                out += std::format("  r{}_{} -> p{} [label=\"{}{}{}\"{}];\n", r, v, p, AccessToString(usage.access), range.empty() ? "" : "\\n",
                    range, edgeStyle);
            }
            // 쓰기: 쓰기마다 새 판을 만든다. 한 패스가 같은 리소스의 여러 서브리소스를 따로 써도 판 하나다.
            for (size_t i = 0; i < usages.size(); ++i)
            {
                const PassUsage& usage = usages[i];
                if (!usage.write)
                {
                    continue;
                }
                const uint32_t r = usage.resource.index;
                referenced[r] = 1;
                bool firstWriteOfResource = true;
                for (size_t j = 0; j < i; ++j)
                {
                    if (usages[j].write && usages[j].resource == usage.resource)
                    {
                        firstWriteOfResource = false;
                        break;
                    }
                }
                if (firstWriteOfResource)
                {
                    ++version[r];
                    emitVersion(r, version[r], culled);
                }
                const std::string range = RangeText(usage.range, resources[r].desc);
                out += std::format("  p{} -> r{}_{} [label=\"{}{}{}\"{}];\n", p, r, version[r], AccessToString(usage.access),
                    range.empty() ? "" : "\\n", range, edgeStyle);
            }
        }

        // split barrier (결정 0036): BEGIN_ONLY가 들어간 패스 → END_ONLY가 들어간 패스(그래프 끝이면 "end of graph" 노드)의 점선.
        // 속성을 label보다 앞에 둔다 (tools/graph-dot-figures.py의 사용 간선 형식 '[label=...'과 겹치지 않게).
        if (showCulling && graph.Stats().splitBarriers != 0)
        {
            const auto order = graph.ExecutionOrder();
            const auto splitLabel = [&](const BarrierRecord& record)
            {
                std::string label = Escape(resources[record.resource.index].name);
                if (record.subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
                {
                    label += std::format(" sub {}", record.subresource);
                }
                return label + std::format("\\n{} -> {}", ResourceStateToString(record.before), ResourceStateToString(record.after));
            };
            const auto findBegin = [&](const BarrierRecord& end) -> int
            {
                for (size_t position = 0; position < order.size(); ++position)
                {
                    for (const BarrierRecord& record : graph.PassBarriers(order[position]))
                    {
                        if (record.split == BarrierSplit::Begin && record.resource == end.resource && record.subresource == end.subresource
                            && record.before == end.before && record.after == end.after)
                        {
                            return static_cast<int>(order[position].index);
                        }
                    }
                }
                return -1;
            };
            bool endNode = false;
            for (const PassHandle pass : order)
            {
                for (const BarrierRecord& record : graph.PassBarriers(pass))
                {
                    if (record.split == BarrierSplit::End)
                    {
                        if (const int from = findBegin(record); from >= 0)
                        {
                            out += std::format("  p{} -> p{} [style=dotted, color=\"#c05000\", fontcolor=\"#c05000\", constraint=false, label=\"split {}\"];\n",
                                from, pass.index, splitLabel(record));
                        }
                    }
                }
            }
            for (const BarrierRecord& record : graph.FinalBarriers())
            {
                if (record.split != BarrierSplit::End)
                {
                    continue;
                }
                if (!endNode)
                {
                    out += "  graph_end [shape=box, style=dotted, label=\"end of graph\"];\n";
                    endNode = true;
                }
                if (const int from = findBegin(record); from >= 0)
                {
                    out += std::format("  p{} -> graph_end [style=dotted, color=\"#c05000\", fontcolor=\"#c05000\", constraint=false, label=\"split {}\"];\n",
                        from, splitLabel(record));
                }
            }
        }

        // 어느 패스도 쓰지 않은 리소스도 보이게 둔다.
        for (uint32_t r = 0; r < resources.size(); ++r)
        {
            if (!referenced[r])
            {
                emitVersion(r, 0, false);
            }
        }

        out += "}\n";
        return out;
    }

    bool WriteDot(const RenderGraph& graph, const std::filesystem::path& path)
    {
        const std::string text = ToDot(graph);
        std::error_code error;
        if (path.has_parent_path())
        {
            std::filesystem::create_directories(path.parent_path(), error);
        }
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file)
        {
            return false;
        }
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        return static_cast<bool>(file);
    }
}
