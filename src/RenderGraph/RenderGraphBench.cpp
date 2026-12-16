// render graph 컴파일 CPU 시간 벤치 (M4-1에서 만들고 M4-4에서 경우를 더해 정식 측정에 썼다, 결정 0026).
//
// 합성 그래프: 10패스짜리 묶음을 이어 붙이고 마지막에 back buffer(import)에 쓰는 패스 하나.
//   0 GBuffer   : G(RT), Depth(DepthWrite), 앞 묶음 출력(SrvPixel) 읽기
//   1 Lighting  : G, Depth(DepthRead|SrvPixel) 읽기 → L(RT)
//   2 Downsample: L 읽기 → Chain 밉 0 (UAV)
//   3~6 Mip     : Chain 밉 k-1 읽기 → 밉 k (UAV)   (서브리소스 단위)
//   7 Composite : L, Chain 전체 읽기 → O(RT)
//   8 Debug     : G 읽기 → Dbg(UAV). 아무도 읽지 않아 culling된다
//   9 Copy      : O(CopySrc) → Out(CopyDst). 다음 묶음의 입력
// 패스 수 10/100/1000(+1). 반복마다 Reset → 선언 → Compile → Execute(빈 클로저)를 잰다.
// 비교용으로 컴파일 결과의 간선에서 위상 정렬(Kahn, FIFO)을 따로 돌려 재정렬에 드는 비용을 잰다 (결정 0026).
//
// M4-4에 더한 경우 (case 열)
// - plain:     위 합성 그래프, allocator 없이 Compile (M4-1과 같은 정의. M4-2부터 배리어 계산이 들어 있다)
// - transient: 같은 그래프를 Compile(allocator)로. GPU 없는 가짜 백엔드(크기 계산만)라 배치·캐시·aliasing 배리어 계산의 CPU 몫이다.
//              첫 반복이 힙과 리소스를 만들고, 그 뒤는 캐시 적중이다 (실제 프레임과 같은 경로)
// - imports:   지금 프레임 모양(Clear, Mesh, UI, back buffer + transient 깊이)에 읽기 전용 import 텍스처 N개를 Mesh가 읽게 더한다.
//              씬 텍스처를 그래프에 넣으면 드는 비용 (결정 0027의 "읽기 전용 리소스를 import하는 비용", N = 0, 100)
//
// 사용: myengine_rendergraph_bench [--csv 경로] [--dot 경로(10패스 그래프)]

#include "RenderGraph/BarrierBaseline.h"
#include "RenderGraph/RenderGraph.h"
#include "RenderGraph/RenderGraphDot.h"
#include "RenderGraph/TransientAllocator.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    double MicrosecondsSince(Clock::time_point start)
    {
        return std::chrono::duration<double, std::micro>(Clock::now() - start).count();
    }

    struct Sink
    {
        uint64_t calls = 0;
    };

    void BuildSynthetic(RG::RenderGraph& graph, uint32_t blocks, Sink& sink)
    {
        RG::TextureDesc color;
        color.width = 1920;
        color.height = 1080;
        color.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        RG::TextureDesc depth = color;
        depth.format = DXGI_FORMAT_D32_FLOAT;
        RG::TextureDesc chain = color;
        chain.width = 960;
        chain.height = 540;
        chain.mipLevels = 5;
        RG::TextureDesc back = color;
        back.format = DXGI_FORMAT_R8G8B8A8_UNORM;

        const auto noop = [&sink](ID3D12GraphicsCommandList*) { ++sink.calls; };

        const RG::ResourceHandle backBuffer = graph.ImportTexture("BackBuffer", nullptr, back);
        RG::ResourceHandle previous;
        for (uint32_t b = 0; b < blocks; ++b)
        {
            const RG::ResourceHandle g = graph.CreateTexture("GBuffer", color);
            const RG::ResourceHandle d = graph.CreateTexture("Depth", depth);
            const RG::ResourceHandle l = graph.CreateTexture("Lit", color);
            const RG::ResourceHandle c = graph.CreateTexture("Chain", chain);
            const RG::ResourceHandle o = graph.CreateTexture("Composite", color);
            const RG::ResourceHandle dbg = graph.CreateTexture("Debug", color);
            const RG::ResourceHandle out = graph.CreateTexture("Out", color);

            {
                RG::PassBuilder pass = graph.AddPass("GBuffer", RG::PassType::Raster);
                pass.Write(g, RG::Access::RenderTarget).Write(d, RG::Access::DepthWrite);
                if (previous.IsValid())
                {
                    pass.Read(previous, RG::Access::SrvPixel);
                }
                pass.Execute(noop);
            }
            graph.AddPass("Lighting", RG::PassType::Raster)
                .Read(g, RG::Access::SrvPixel)
                .Read(d, RG::Access::DepthRead | RG::Access::SrvPixel)
                .Write(l, RG::Access::RenderTarget)
                .Execute(noop);
            graph.AddPass("Downsample", RG::PassType::Compute)
                .Read(l, RG::Access::SrvNonPixel)
                .Write(c, RG::Access::Uav, RG::SubresourceRange::Mip(0))
                .Execute(noop);
            for (uint16_t mip = 1; mip < 5; ++mip)
            {
                graph.AddPass("ChainMip", RG::PassType::Compute)
                    .Read(c, RG::Access::SrvNonPixel, RG::SubresourceRange::Mip(static_cast<uint16_t>(mip - 1)))
                    .Write(c, RG::Access::Uav, RG::SubresourceRange::Mip(mip))
                    .Execute(noop);
            }
            graph.AddPass("Composite", RG::PassType::Raster)
                .Read(l, RG::Access::SrvPixel)
                .Read(c, RG::Access::SrvPixel)
                .Write(o, RG::Access::RenderTarget)
                .Execute(noop);
            graph.AddPass("DebugView", RG::PassType::Compute)
                .Read(g, RG::Access::SrvNonPixel)
                .Write(dbg, RG::Access::Uav)
                .Execute(noop);
            graph.AddPass("CopyOut", RG::PassType::Copy)
                .Read(o, RG::Access::CopySrc)
                .Write(out, RG::Access::CopyDst)
                .Execute(noop);
            previous = out;
        }
        graph.AddPass("Present", RG::PassType::Raster)
            .Read(previous, RG::Access::SrvPixel)
            .Write(backBuffer, RG::Access::RenderTarget)
            .Execute(noop);
    }

    // 지금 프레임 모양 + 읽기 전용 import 텍스처 imports개 (Mesh가 SrvPixel로 읽는다. 상태가 고정이라 배리어는 0).
    void BuildFrameWithImports(RG::RenderGraph& graph, uint32_t imports, Sink& sink, std::vector<RG::ResourceHandle>& textures)
    {
        RG::TextureDesc back;
        back.width = 1920;
        back.height = 1080;
        back.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        RG::TextureDesc depth = back;
        depth.format = DXGI_FORMAT_D32_FLOAT;
        depth.clear = RG::ClearValue::Depth(1.0f);
        RG::TextureDesc texture;
        texture.width = 1024;
        texture.height = 1024;
        texture.mipLevels = 11;
        texture.format = DXGI_FORMAT_R8G8B8A8_UNORM;

        const auto noop = [&sink](ID3D12GraphicsCommandList*) { ++sink.calls; };
        const RG::ResourceHandle backBuffer = graph.ImportTexture("BackBuffer", nullptr, back,
            RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        const RG::ResourceHandle d = graph.CreateTexture("Depth", depth);
        graph.AddPass("Clear", RG::PassType::Raster)
            .Write(backBuffer, RG::Access::RenderTarget)
            .Write(d, RG::Access::DepthWrite)
            .Execute(noop);
        // 한 패스의 선언은 연속해야 하므로 import를 먼저 만들고 Mesh가 읽는다.
        textures.clear();
        for (uint32_t i = 0; i < imports; ++i)
        {
            textures.push_back(graph.ImportTexture("SceneTexture", nullptr, texture,
                RG::ImportState::Keep(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)));
        }
        RG::PassBuilder mesh = graph.AddPass("Mesh", RG::PassType::Raster);
        mesh.Write(backBuffer, RG::Access::RenderTarget).Write(d, RG::Access::DepthWrite);
        for (const RG::ResourceHandle t : textures)
        {
            mesh.Read(t, RG::Access::SrvPixel);
        }
        mesh.Execute(noop);
        graph.AddPass("UI", RG::PassType::Raster).Write(backBuffer, RG::Access::RenderTarget).Execute(noop);
    }

    // GPU 없는 transient 백엔드: 크기만 계산하고 리소스는 가짜 포인터 (Execute(nullptr)는 리소스를 건드리지 않는다).
    class FakeBackend final : public RG::TransientBackend
    {
    public:
        D3D12_RESOURCE_ALLOCATION_INFO GetAllocationInfo(const D3D12_RESOURCE_DESC& desc) override
        {
            constexpr uint64_t kPage = 64 * 1024;
            uint64_t bytes = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? desc.Width : desc.Width * desc.Height * 8;
            if (desc.MipLevels > 1)
            {
                bytes = bytes * 4 / 3;
            }
            return { (bytes + kPage - 1) / kPage * kPage, kPage };
        }
        bool CreateHeap(uint64_t) override { return true; }
        void ReleaseHeap() override {}
        ID3D12Resource* CreateResource(uint64_t, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, RG::Access,
            std::string_view, RG::TransientViews& views) override
        {
            views = {};
            views.mipLevels = desc.MipLevels;
            views.arraySize = desc.DepthOrArraySize;
            return reinterpret_cast<ID3D12Resource*>(++m_next);
        }
        void ReleaseResource(ID3D12Resource*, const RG::TransientViews&) override {}

    private:
        uintptr_t m_next = 0;
    };

    // 비교용 재정렬: 컴파일 결과의 간선으로 위상 정렬(Kahn, 준비된 패스를 FIFO로)을 한다.
    // 그래프는 간선을 들어오는 쪽으로만 모아 두므로 나가는 간선 목록(CSR)을 먼저 만든다.
    struct TopoScratch
    {
        std::vector<uint32_t> inDegree;
        std::vector<uint32_t> outBegin;
        std::vector<uint32_t> outTargets;
        std::vector<uint32_t> queue;
    };

    size_t TopologicalOrder(const RG::RenderGraph& graph, TopoScratch& s)
    {
        const uint32_t passCount = static_cast<uint32_t>(graph.Passes().size());
        const auto edges = graph.Edges();
        s.inDegree.assign(passCount, 0);
        s.outBegin.assign(passCount + 1, 0);
        s.outTargets.resize(edges.size());
        for (const RG::Edge& edge : edges)
        {
            ++s.outBegin[edge.from.index + 1];
        }
        for (uint32_t p = 0; p < passCount; ++p)
        {
            s.outBegin[p + 1] += s.outBegin[p];
        }
        std::vector<uint32_t>& cursor = s.queue; // 채우는 위치로 잠시 빌려 쓴다
        cursor.assign(s.outBegin.begin(), s.outBegin.end() - 1);
        for (const RG::Edge& edge : edges)
        {
            if (graph.IsCulled(edge.from) || graph.IsCulled(edge.to))
            {
                s.outTargets[cursor[edge.from.index]++] = RG::kInvalidIndex;
                continue;
            }
            s.outTargets[cursor[edge.from.index]++] = edge.to.index;
            ++s.inDegree[edge.to.index];
        }
        s.queue.clear();
        for (uint32_t p = 0; p < passCount; ++p)
        {
            if (!graph.IsCulled({ p }) && s.inDegree[p] == 0)
            {
                s.queue.push_back(p);
            }
        }
        for (size_t head = 0; head < s.queue.size(); ++head)
        {
            const uint32_t p = s.queue[head];
            for (uint32_t i = s.outBegin[p]; i < s.outBegin[p + 1]; ++i)
            {
                const uint32_t to = s.outTargets[i];
                if (to != RG::kInvalidIndex && --s.inDegree[to] == 0)
                {
                    s.queue.push_back(to);
                }
            }
        }
        return s.queue.size();
    }

    struct Summary
    {
        double median = 0;
        double p95 = 0;
    };

    Summary Summarize(std::vector<double> samples)
    {
        std::sort(samples.begin(), samples.end());
        Summary summary;
        summary.median = samples[samples.size() / 2];
        summary.p95 = samples[std::min(samples.size() - 1, static_cast<size_t>(static_cast<double>(samples.size()) * 0.95))];
        return summary;
    }
}

int main(int argc, char** argv)
{
    std::string csvPath;
    std::string dotPath;
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        if (arg == "--csv" && i + 1 < argc)
        {
            csvPath = argv[++i];
        }
        else if (arg == "--dot" && i + 1 < argc)
        {
            dotPath = argv[++i];
        }
    }

    enum class Kind
    {
        Plain,
        Transient,
        Imports,
    };
    struct Case
    {
        Kind kind;
        uint32_t size; // Plain/Transient: 10패스 묶음 수, Imports: import 텍스처 수
        uint32_t iterations;
    };
    const Case cases[] = {
        { Kind::Plain, 1, 5000 }, { Kind::Plain, 10, 2000 }, { Kind::Plain, 100, 300 },
        { Kind::Transient, 1, 5000 }, { Kind::Transient, 10, 2000 }, { Kind::Transient, 100, 300 },
        { Kind::Imports, 0, 5000 }, { Kind::Imports, 100, 5000 },
    };
    const auto kindName = [](Kind kind)
    {
        return kind == Kind::Plain ? "plain" : kind == Kind::Transient ? "transient" : "imports";
    };

    std::string csv = "build_config,case,passes,culled,resources,usages,edges,iterations,"
                      "build_median_us,build_p95_us,compile_median_us,compile_p95_us,execute_median_us,"
                      "topo_median_us,topo_p95_us,cold_build_us,cold_compile_us,arena_kib,"
                      "barriers,barrier_calls,aliasing_barriers,naive_barriers,naive_calls,transients,heap_kib,unaliased_kib\n";
    std::printf("%-9s %-6s %-6s %-6s %-12s %-12s %-12s %-12s %-12s %-12s %-12s %-9s %-9s\n", "case", "passes", "culled", "edges", "build_med",
        "build_p95", "compile_med", "compile_p95", "execute_med", "cold_build", "cold_comp", "barriers", "naive");

    std::vector<RG::ResourceHandle> textures;
    for (const Case& c : cases)
    {
        RG::RenderGraph graph;
        FakeBackend backend;
        RG::TransientAllocator allocator;
        allocator.Initialize(backend, RG::PlacementPolicy::SizeDescending);
        Sink sink;
        TopoScratch topo;
        std::vector<double> build;
        std::vector<double> compile;
        std::vector<double> execute;
        std::vector<double> topoTimes;
        double coldBuild = 0;
        double coldCompile = 0;
        const uint32_t warmup = std::max(10u, c.iterations / 10);
        for (uint32_t it = 0; it < warmup + c.iterations; ++it)
        {
            const Clock::time_point t0 = Clock::now();
            graph.Reset();
            if (c.kind == Kind::Imports)
            {
                BuildFrameWithImports(graph, c.size, sink, textures);
            }
            else
            {
                BuildSynthetic(graph, c.size, sink);
            }
            const double buildUs = MicrosecondsSince(t0);
            const Clock::time_point t1 = Clock::now();
            const bool compiled = c.kind == Kind::Plain ? graph.Compile() : graph.Compile(&allocator);
            if (!compiled)
            {
                std::fprintf(stderr, "compile failed: %s\n", graph.Errors()[0].message.c_str());
                return 1;
            }
            const double compileUs = MicrosecondsSince(t1);
            const Clock::time_point t2 = Clock::now();
            graph.Execute(nullptr);
            const double executeUs = MicrosecondsSince(t2);
            const Clock::time_point t3 = Clock::now();
            const size_t sorted = TopologicalOrder(graph, topo);
            const double topoUs = MicrosecondsSince(t3);
            if (sorted != graph.ExecutionOrder().size())
            {
                std::fprintf(stderr, "topological order covered %zu of %zu passes\n", sorted, graph.ExecutionOrder().size());
                return 1;
            }
            if (it == 0)
            {
                coldBuild = buildUs;
                coldCompile = compileUs;
            }
            if (it >= warmup)
            {
                build.push_back(buildUs);
                compile.push_back(compileUs);
                execute.push_back(executeUs);
                topoTimes.push_back(topoUs);
            }
        }

        const RG::CompileStats& stats = graph.Stats();
        const RG::NaiveBarrierCount naive = RG::CountNaiveBarriers(graph);
        const Summary b = Summarize(build);
        const Summary cs = Summarize(compile);
        const Summary e = Summarize(execute);
        const Summary t = Summarize(topoTimes);
        std::printf("%-9s %-6u %-6u %-6u %-12.2f %-12.2f %-12.2f %-12.2f %-12.2f %-12.2f %-12.2f %-9u %-9u\n", kindName(c.kind), stats.passes,
            stats.culledPasses, stats.edges, b.median, b.p95, cs.median, cs.p95, e.median, coldBuild, coldCompile, stats.barriers, naive.barriers);
        char line[640];
        std::snprintf(line, sizeof(line), "%s,%s,%u,%u,%u,%u,%u,%u,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%zu,%u,%u,%u,%u,%u,%u,%llu,%llu\n",
            MYENGINE_BUILD_CONFIG, kindName(c.kind), stats.passes, stats.culledPasses, stats.resources, stats.usages, stats.edges, c.iterations,
            b.median, b.p95, cs.median, cs.p95, e.median, t.median, t.p95, coldBuild, coldCompile, graph.ArenaReservedBytes() / 1024,
            stats.barriers, stats.barrierBatches, stats.aliasingBarriers, naive.barriers, naive.calls, stats.transients.resources,
            static_cast<unsigned long long>(stats.transients.heapBytes / 1024),
            static_cast<unsigned long long>(stats.transients.unaliasedBytes / 1024));
        csv += line;

        if (c.kind == Kind::Plain && c.size == 1 && !dotPath.empty())
        {
            if (!RG::WriteDot(graph, dotPath))
            {
                std::fprintf(stderr, "failed to write %s\n", dotPath.c_str());
                return 1;
            }
        }
        if (sink.calls == 0)
        {
            return 1; // 클로저 호출이 최적화로 사라지지 않게 결과를 쓴다
        }
        graph.Reset();
        allocator.Trim();
    }

    if (!csvPath.empty())
    {
        std::ofstream file(csvPath, std::ios::binary | std::ios::trunc);
        file << csv;
        if (!file)
        {
            std::fprintf(stderr, "failed to write %s\n", csvPath.c_str());
            return 1;
        }
    }
    return 0;
}
