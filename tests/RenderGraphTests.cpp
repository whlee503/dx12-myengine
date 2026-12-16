// render graph 코어 (src/RenderGraph, 결정 0026)와 상태 추적·배리어 (결정 0027). GPU 없이 돈다: 실행 람다는 nullptr 리스트로 불러 순서만 본다.
// 의존 간선(RAW, WAW, WAR), 선언 순서 실행, culling, 수명, 서브리소스(밉) 단위 사용, 잘못된 선언, dot 출력.
#include "RenderGraph/BarrierBaseline.h"
#include "RenderGraph/RenderGraph.h"
#include "RenderGraph/RenderGraphDot.h"

#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <process.h>
#include <random>
#include <sstream>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using RG::Access;
    using RG::EdgeKind;
    using RG::ErrorCode;
    using RG::PassFlags;
    using RG::PassHandle;
    using RG::PassType;
    using RG::ResourceHandle;
    using RG::SubresourceRange;

    RG::TextureDesc Texture(uint32_t width = 64, uint32_t height = 64, uint16_t mips = 1, DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM)
    {
        RG::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.mipLevels = mips;
        desc.format = format;
        return desc;
    }

    // 실행 람다가 불린 순서를 남긴다.
    struct Recorder
    {
        std::vector<std::string> calls;

        auto Make(std::string name)
        {
            return [this, name = std::move(name)](ID3D12GraphicsCommandList*) { calls.push_back(name); };
        }
    };

    // 두 패스 사이의 간선 (없으면 nullptr).
    const RG::Edge* FindEdge(const RG::RenderGraph& graph, PassHandle from, PassHandle to)
    {
        for (const RG::Edge& edge : graph.IncomingEdges(to))
        {
            if (edge.from == from)
            {
                return &edge;
            }
        }
        return nullptr;
    }

    std::vector<uint32_t> OrderIndices(const RG::RenderGraph& graph)
    {
        std::vector<uint32_t> order;
        for (const PassHandle pass : graph.ExecutionOrder())
        {
            order.push_back(pass.index);
        }
        return order;
    }

    // 소멸자가 불린 횟수를 센다 (클로저 소멸 확인).
    struct DestroyCounter
    {
        int* count = nullptr;
        explicit DestroyCounter(int* c) : count(c) {}
        DestroyCounter(const DestroyCounter& other) : count(other.count) {}
        DestroyCounter(DestroyCounter&& other) noexcept : count(other.count) { other.count = nullptr; }
        ~DestroyCounter()
        {
            if (count != nullptr)
            {
                ++*count;
            }
        }
    };

    bool Contains(const std::string& text, std::string_view needle)
    {
        return text.find(needle) != std::string::npos;
    }
}

// --- 의존 간선과 순서 ------------------------------------------------------------------

TEST_CASE("read after write creates a RAW edge from the writer")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    const PassHandle writer = graph.AddPass("Writer", PassType::Raster).Write(t, Access::RenderTarget);
    const PassHandle reader = graph.AddPass("Reader", PassType::Raster).Read(t, Access::SrvPixel).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());

    const RG::Edge* edge = FindEdge(graph, writer, reader);
    REQUIRE(edge != nullptr);
    CHECK(edge->kind == EdgeKind::ReadAfterWrite);
    CHECK(edge->resource == t);
    CHECK(graph.IncomingEdges(writer).empty());
    CHECK(OrderIndices(graph) == std::vector<uint32_t>{ 0, 1 });
}

TEST_CASE("write after write and write after read edges")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    const PassHandle first = graph.AddPass("First", PassType::Raster).Write(t, Access::RenderTarget);
    const PassHandle reader = graph.AddPass("Reader", PassType::Raster).Read(t, Access::SrvPixel).Write(out, Access::RenderTarget);
    const PassHandle second = graph.AddPass("Second", PassType::Compute).Write(t, Access::Uav);
    const PassHandle finalRead = graph.AddPass("FinalRead", PassType::Raster).Read(t, Access::SrvPixel).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());

    // Second는 First가 쓴 것에 덧쓴다 (WAW) + Reader가 읽은 뒤에 쓴다 (WAR).
    const RG::Edge* waw = FindEdge(graph, first, second);
    REQUIRE(waw != nullptr);
    CHECK(waw->kind == EdgeKind::WriteAfterWrite);
    const RG::Edge* war = FindEdge(graph, reader, second);
    REQUIRE(war != nullptr);
    CHECK(war->kind == EdgeKind::WriteAfterRead);
    // FinalRead는 Second(마지막 쓰기)에만 의존한다. First와는 직접 간선이 없다.
    CHECK(FindEdge(graph, second, finalRead) != nullptr);
    CHECK(FindEdge(graph, first, finalRead) == nullptr);
    // Out에 대한 WAW: Reader → FinalRead.
    const RG::Edge* outEdge = FindEdge(graph, reader, finalRead);
    REQUIRE(outEdge != nullptr);
    CHECK(outEdge->kind == EdgeKind::WriteAfterWrite);
}

TEST_CASE("edges between the same two passes are merged and keep the strongest kind")
{
    RG::RenderGraph graph;
    const ResourceHandle a = graph.CreateTexture("A", Texture());
    const ResourceHandle b = graph.CreateTexture("B", Texture());
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    const PassHandle p0 = graph.AddPass("P0", PassType::Raster).Write(a, Access::RenderTarget).Write(b, Access::RenderTarget);
    const PassHandle p1 = graph.AddPass("P1", PassType::Raster)
                              .Write(a, Access::RenderTarget) // WAW
                              .Read(b, Access::SrvPixel)      // RAW
                              .Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.IncomingEdges(p1).size() == 1);
    const RG::Edge* edge = FindEdge(graph, p0, p1);
    REQUIRE(edge != nullptr);
    CHECK(edge->kind == EdgeKind::ReadAfterWrite);
    CHECK(edge->resource == b);
}

TEST_CASE("passes execute in declaration order and every edge points forward")
{
    RG::RenderGraph graph;
    Recorder recorder;
    std::vector<ResourceHandle> textures;
    for (int i = 0; i < 6; ++i)
    {
        textures.push_back(graph.CreateTexture("T", Texture()));
    }
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    // 뒤 패스가 앞의 여러 패스를 섞어 읽는다.
    graph.AddPass("P0", PassType::Raster).Write(textures[0], Access::RenderTarget).Execute(recorder.Make("P0"));
    graph.AddPass("P1", PassType::Raster).Write(textures[1], Access::RenderTarget).Execute(recorder.Make("P1"));
    graph.AddPass("P2", PassType::Compute).Read(textures[1], Access::SrvNonPixel).Write(textures[2], Access::Uav).Execute(recorder.Make("P2"));
    graph.AddPass("P3", PassType::Compute).Read(textures[0], Access::SrvNonPixel).Read(textures[2], Access::SrvNonPixel)
        .Write(textures[3], Access::Uav).Execute(recorder.Make("P3"));
    graph.AddPass("P4", PassType::Raster).Read(textures[3], Access::SrvPixel).Write(textures[0], Access::RenderTarget).Execute(recorder.Make("P4"));
    graph.AddPass("P5", PassType::Raster).Read(textures[0], Access::SrvPixel).Read(textures[2], Access::SrvPixel)
        .Write(out, Access::RenderTarget).Execute(recorder.Make("P5"));
    REQUIRE(graph.Compile());

    for (const RG::Edge& edge : graph.Edges())
    {
        CHECK(edge.from.index < edge.to.index);
    }
    // P4는 P3가 읽은 textures[0]에 쓴다 (WAR P3 → P4), P0가 쓴 것에 덧쓴다 (WAW P0 → P4).
    CHECK(FindEdge(graph, { 3 }, { 4 })->kind == EdgeKind::ReadAfterWrite); // textures[3] RAW가 더 세다
    CHECK(FindEdge(graph, { 0 }, { 4 })->kind == EdgeKind::WriteAfterWrite);

    graph.Execute(nullptr);
    CHECK(recorder.calls == std::vector<std::string>{ "P0", "P1", "P2", "P3", "P4", "P5" });
}

// --- culling ---------------------------------------------------------------------------

TEST_CASE("a chain that does not reach an output is culled")
{
    RG::RenderGraph graph;
    Recorder recorder;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture());
    const ResourceHandle a = graph.CreateTexture("A", Texture());
    const ResourceHandle b = graph.CreateTexture("B", Texture());
    const ResourceHandle c = graph.CreateTexture("C", Texture());
    const PassHandle makeA = graph.AddPass("MakeA", PassType::Raster).Write(a, Access::RenderTarget).Execute(recorder.Make("MakeA"));
    const PassHandle deadB = graph.AddPass("DeadB", PassType::Compute).Read(a, Access::SrvNonPixel).Write(b, Access::Uav).Execute(recorder.Make("DeadB"));
    const PassHandle deadC = graph.AddPass("DeadC", PassType::Compute).Read(b, Access::SrvNonPixel).Write(c, Access::Uav).Execute(recorder.Make("DeadC"));
    const PassHandle present = graph.AddPass("Present", PassType::Raster).Read(a, Access::SrvPixel).Write(back, Access::RenderTarget)
                                   .Execute(recorder.Make("Present"));
    REQUIRE(graph.Compile());

    CHECK_FALSE(graph.IsCulled(makeA));
    CHECK(graph.IsCulled(deadB));
    CHECK(graph.IsCulled(deadC));
    CHECK_FALSE(graph.IsCulled(present));
    CHECK(graph.Stats().culledPasses == 2);
    CHECK(OrderIndices(graph) == std::vector<uint32_t>{ makeA.index, present.index });
    CHECK(graph.OrderPosition(deadB) == RG::kInvalidIndex);
    CHECK(graph.OrderPosition(present) == 1);

    graph.Execute(nullptr);
    CHECK(recorder.calls == std::vector<std::string>{ "MakeA", "Present" });
}

TEST_CASE("a NeverCull pass survives and keeps its producers")
{
    RG::RenderGraph graph;
    const ResourceHandle a = graph.CreateTexture("A", Texture());
    const ResourceHandle readback = graph.CreateBuffer("Readback", { 4096 });
    const PassHandle makeA = graph.AddPass("MakeA", PassType::Raster).Write(a, Access::RenderTarget);
    // 그래프 밖 부수 효과 (예: 통계 쿼리, readback). 출력 리소스가 없어도 남는다.
    const PassHandle sideEffect = graph.AddPass("Stats", PassType::Copy, PassFlags::NeverCull)
                                      .Read(a, Access::CopySrc)
                                      .Write(readback, Access::CopyDst);
    const PassHandle orphan = graph.AddPass("Orphan", PassType::Raster).Read(a, Access::SrvPixel);
    REQUIRE(graph.Compile());
    CHECK_FALSE(graph.IsCulled(makeA));
    CHECK_FALSE(graph.IsCulled(sideEffect));
    CHECK(graph.IsCulled(orphan));
}

TEST_CASE("writing an imported resource or an exported transient is an output")
{
    RG::RenderGraph graph;
    const ResourceHandle history = graph.CreateTexture("History", Texture());
    const ResourceHandle scratch = graph.CreateTexture("Scratch", Texture());
    const ResourceHandle external = graph.ImportBuffer("External", nullptr, { 256 });
    const PassHandle makeScratch = graph.AddPass("MakeScratch", PassType::Compute).Write(scratch, Access::Uav);
    const PassHandle makeHistory = graph.AddPass("MakeHistory", PassType::Compute).Read(scratch, Access::SrvNonPixel).Write(history, Access::Uav);
    const PassHandle writeExternal = graph.AddPass("WriteExternal", PassType::Copy).Write(external, Access::CopyDst);
    graph.Export(history);
    REQUIRE(graph.Compile());
    CHECK_FALSE(graph.IsCulled(makeScratch));
    CHECK_FALSE(graph.IsCulled(makeHistory));
    CHECK_FALSE(graph.IsCulled(writeExternal));
    CHECK(graph.Stats().culledPasses == 0);
}

TEST_CASE("without the export the same chain is culled")
{
    RG::RenderGraph graph;
    const ResourceHandle history = graph.CreateTexture("History", Texture());
    const ResourceHandle scratch = graph.CreateTexture("Scratch", Texture());
    graph.AddPass("MakeScratch", PassType::Compute).Write(scratch, Access::Uav);
    graph.AddPass("MakeHistory", PassType::Compute).Read(scratch, Access::SrvNonPixel).Write(history, Access::Uav);
    REQUIRE(graph.Compile());
    CHECK(graph.Stats().culledPasses == 2);
    CHECK(graph.ExecutionOrder().empty());
}

TEST_CASE("reading an imported resource alone is not an output")
{
    RG::RenderGraph graph;
    const ResourceHandle sceneTexture = graph.ImportTexture("SceneTexture", nullptr, Texture());
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    const PassHandle reader = graph.AddPass("Reader", PassType::Raster).Read(sceneTexture, Access::SrvPixel).Write(t, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.IsCulled(reader));
}

TEST_CASE("a write keeps the previous writer alive but not earlier readers")
{
    // 쓰기는 읽기-수정-쓰기로 본다: Clear 뒤의 Mesh가 살면 Clear도 산다.
    // WAR(앞 패스가 읽기만 함)은 순서 간선이라 앞 패스를 살리지 않는다.
    RG::RenderGraph graph;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture());
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    const ResourceHandle unused = graph.CreateTexture("Unused", Texture());
    const PassHandle clear = graph.AddPass("ClearT", PassType::Raster).Write(t, Access::RenderTarget);
    const PassHandle peek = graph.AddPass("Peek", PassType::Compute).Read(t, Access::SrvNonPixel).Write(unused, Access::Uav);
    const PassHandle draw = graph.AddPass("DrawT", PassType::Raster).Write(t, Access::RenderTarget);
    const PassHandle present = graph.AddPass("Present", PassType::Raster).Read(t, Access::SrvPixel).Write(back, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(FindEdge(graph, peek, draw)->kind == EdgeKind::WriteAfterRead);
    CHECK_FALSE(graph.IsCulled(clear));
    CHECK(graph.IsCulled(peek));
    CHECK_FALSE(graph.IsCulled(draw));
    CHECK_FALSE(graph.IsCulled(present));
}

// --- 수명 ------------------------------------------------------------------------------

TEST_CASE("lifetimes are the first and last surviving passes that use a resource")
{
    RG::RenderGraph graph;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture());
    const ResourceHandle depth = graph.CreateTexture("Depth", Texture(64, 64, 1, DXGI_FORMAT_D32_FLOAT));
    const ResourceHandle gbuffer = graph.CreateTexture("GBuffer", Texture());
    const ResourceHandle debug = graph.CreateTexture("Debug", Texture());
    const ResourceHandle never = graph.CreateTexture("Never", Texture());
    const PassHandle p0 = graph.AddPass("GBuffer", PassType::Raster).Write(gbuffer, Access::RenderTarget).Write(depth, Access::DepthWrite);
    const PassHandle p1 = graph.AddPass("Debug", PassType::Compute).Read(gbuffer, Access::SrvNonPixel).Write(debug, Access::Uav); // culled
    const PassHandle p2 = graph.AddPass("Lighting", PassType::Raster)
                              .Read(gbuffer, Access::SrvPixel)
                              .Read(depth, Access::DepthRead | Access::SrvPixel)
                              .Write(back, Access::RenderTarget);
    const PassHandle p3 = graph.AddPass("UI", PassType::Raster).Write(back, Access::RenderTarget);
    REQUIRE(graph.Compile());
    REQUIRE(graph.IsCulled(p1));

    CHECK(graph.Lifetime(gbuffer).firstPass == p0);
    CHECK(graph.Lifetime(gbuffer).lastPass == p2);
    CHECK(graph.Lifetime(depth).firstPass == p0);
    CHECK(graph.Lifetime(depth).lastPass == p2);
    CHECK(graph.Lifetime(back).firstPass == p2);
    CHECK(graph.Lifetime(back).lastPass == p3);
    // culling된 패스만 쓴 리소스와 아무도 쓰지 않은 리소스는 수명이 없다.
    CHECK_FALSE(graph.Lifetime(debug).firstPass.IsValid());
    CHECK_FALSE(graph.Lifetime(never).firstPass.IsValid());
    // 남은 패스들의 접근 합 (culling된 Debug의 SrvNonPixel은 빠진다).
    CHECK(graph.Lifetime(gbuffer).usedAccess == (Access::RenderTarget | Access::SrvPixel));
    CHECK(graph.Lifetime(depth).usedAccess == (Access::DepthWrite | Access::DepthRead | Access::SrvPixel));
}

// --- 서브리소스 ---------------------------------------------------------------------------

TEST_CASE("mip chain: each pass reads the previous mip and writes the next one")
{
    // MipGenPass와 같은 모양: 밉 0을 복사로 채우고, 밉 k는 밉 k-1을 읽어 UAV로 쓴다.
    RG::RenderGraph graph;
    const ResourceHandle texture = graph.ImportTexture("SceneTexture", nullptr, Texture(256, 256, 5));
    const ResourceHandle staging = graph.ImportBuffer("Staging", nullptr, { 65536 });
    const PassHandle upload = graph.AddPass("Upload", PassType::Copy)
                                  .Read(staging, Access::CopySrc)
                                  .Write(texture, Access::CopyDst, SubresourceRange::Mip(0));
    std::vector<PassHandle> mips;
    for (uint16_t mip = 1; mip < 5; ++mip)
    {
        mips.push_back(graph.AddPass("Mip", PassType::Compute)
                           .Read(texture, Access::SrvNonPixel, SubresourceRange::Mip(static_cast<uint16_t>(mip - 1)))
                           .Write(texture, Access::Uav, SubresourceRange::Mip(mip)));
    }
    REQUIRE(graph.Compile());
    CHECK(graph.Errors().empty());
    CHECK(FindEdge(graph, upload, mips[0])->kind == EdgeKind::ReadAfterWrite);
    for (size_t i = 1; i < mips.size(); ++i)
    {
        const RG::Edge* edge = FindEdge(graph, mips[i - 1], mips[i]);
        REQUIRE(edge != nullptr);
        CHECK(edge->kind == EdgeKind::ReadAfterWrite);
        // 밉 단위라 두 단계 앞 패스와는 간선이 없다 (밉 i-1은 바로 앞 패스만 썼다).
        if (i >= 2)
        {
            CHECK(FindEdge(graph, mips[i - 2], mips[i]) == nullptr);
        }
    }
    CHECK(graph.Stats().culledPasses == 0);
    const auto usages = graph.Usages(mips[1]);
    REQUIRE(usages.size() == 2);
    CHECK(usages[0].range == SubresourceRange{ 1, 1, 0, 1 });
    CHECK(usages[1].range == SubresourceRange{ 2, 1, 0, 1 });
}

TEST_CASE("reading a mip that no pass has written is an error even if other mips were written")
{
    RG::RenderGraph graph;
    const ResourceHandle chain = graph.CreateTexture("Chain", Texture(64, 64, 3));
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    graph.AddPass("Mip0", PassType::Compute).Write(chain, Access::Uav, SubresourceRange::Mip(0));
    graph.AddPass("ReadAll", PassType::Raster).Read(chain, Access::SrvPixel).Write(out, Access::RenderTarget);
    CHECK_FALSE(graph.Compile());
    REQUIRE(graph.Errors().size() == 1);
    CHECK(graph.Errors()[0].code == ErrorCode::ReadBeforeWrite);
    CHECK(graph.Errors()[0].pass == PassHandle{ 1 });
    CHECK(Contains(graph.Errors()[0].message, "mip 1"));
}

TEST_CASE("array slices are tracked separately")
{
    RG::RenderGraph graph;
    RG::TextureDesc desc = Texture(32, 32, 2);
    desc.arraySize = 2;
    const ResourceHandle cascades = graph.CreateTexture("Cascades", desc);
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    const PassHandle slice0 = graph.AddPass("Slice0", PassType::Raster).Write(cascades, Access::DepthWrite, { 0, SubresourceRange::kAll, 0, 1 });
    const PassHandle slice1 = graph.AddPass("Slice1", PassType::Raster).Write(cascades, Access::DepthWrite, { 0, SubresourceRange::kAll, 1, 1 });
    const PassHandle read = graph.AddPass("Read", PassType::Raster).Read(cascades, Access::SrvPixel).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.Stats().subresources == 4 + 1);
    // 서로 다른 슬라이스라 Slice0 → Slice1 간선이 없다. Read는 둘 다에 의존한다.
    CHECK(FindEdge(graph, slice0, slice1) == nullptr);
    CHECK(FindEdge(graph, slice0, read) != nullptr);
    CHECK(FindEdge(graph, slice1, read) != nullptr);
}

TEST_CASE("several read-only accesses on one subresource in a pass are allowed")
{
    RG::RenderGraph graph;
    const ResourceHandle depth = graph.CreateTexture("Depth", Texture(64, 64, 1, DXGI_FORMAT_D32_FLOAT));
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    graph.AddPass("Prepass", PassType::Raster).Write(depth, Access::DepthWrite);
    const PassHandle decal = graph.AddPass("Decal", PassType::Raster)
                                 .Read(depth, Access::DepthRead)
                                 .Read(depth, Access::SrvPixel)
                                 .Read(depth, Access::SrvPixel) // 같은 선언을 되풀이해도 된다
                                 .Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.IncomingEdges(decal).size() == 1);
}

// --- 잘못된 선언 ---------------------------------------------------------------------------

TEST_CASE("reading a transient before any pass writes it fails to compile")
{
    RG::RenderGraph graph;
    Recorder recorder;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    graph.AddPass("Reader", PassType::Raster).Read(t, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(recorder.Make("Reader"));
    graph.AddPass("LateWriter", PassType::Raster).Write(t, Access::RenderTarget).Execute(recorder.Make("LateWriter"));
    CHECK_FALSE(graph.Compile());
    CHECK(graph.HasError(ErrorCode::ReadBeforeWrite));
    CHECK(graph.Errors()[0].resource == t);
    // 실패한 그래프는 실행하지 않는다.
    graph.Execute(nullptr);
    CHECK(recorder.calls.empty());
}

TEST_CASE("a pass that writes a subresource and also reads it is a self cycle")
{
    // 패스 사이의 순환은 만들 수 없다 (간선이 늘 앞 → 뒤). 남는 순환은 패스가 자기 출력을 읽는 경우다.
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture(64, 64, 2));
    graph.AddPass("Init", PassType::Raster).Write(t, Access::RenderTarget);
    const PassHandle bad = graph.AddPass("Feedback", PassType::Raster).Read(t, Access::SrvPixel).Write(t, Access::RenderTarget);
    CHECK_FALSE(graph.Compile());
    REQUIRE(graph.HasError(ErrorCode::ConflictingAccessInPass));
    CHECK(graph.Errors()[0].pass == bad);
    // 밉 두 개 모두 충돌이지만 선언 하나에 한 번만 알린다.
    CHECK(graph.Errors().size() == 1);
}

TEST_CASE("two different writes to the same subresource in one pass conflict")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    graph.AddPass("Twice", PassType::Raster).Write(t, Access::RenderTarget).Write(t, Access::Uav);
    CHECK_FALSE(graph.Compile());
    CHECK(graph.HasError(ErrorCode::ConflictingAccessInPass));
}

TEST_CASE("Read and Write reject accesses of the wrong kind")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    graph.AddPass("P", PassType::Raster)
        .Read(t, Access::Uav)                                  // 쓰기 접근을 Read로
        .Write(t, Access::SrvPixel)                            // 읽기 접근을 Write로
        .Write(t, Access::RenderTarget | Access::DepthWrite)   // 쓰기 비트 둘
        .Read(t, Access::None);                                // 접근 없음
    CHECK(graph.Errors().size() == 4);
    for (const RG::GraphError& error : graph.Errors())
    {
        CHECK(error.code == ErrorCode::InvalidAccess);
    }
    CHECK(graph.Passes()[0].usageCount == 0);
    CHECK_FALSE(graph.Compile());
}

TEST_CASE("subresource ranges outside the resource are rejected")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture(64, 64, 3));
    const ResourceHandle buffer = graph.CreateBuffer("B", { 64 });
    graph.AddPass("P", PassType::Compute)
        .Write(t, Access::Uav, SubresourceRange::Mip(3))
        .Write(t, Access::Uav, SubresourceRange::Mips(2, 2))
        .Write(buffer, Access::Uav, SubresourceRange::Mip(1))
        .Write(t, Access::Uav, SubresourceRange::Mips(1, 2)); // 이것은 맞다
    CHECK(graph.Errors().size() == 3);
    CHECK(graph.HasError(ErrorCode::InvalidSubresource));
    CHECK(graph.Passes()[0].usageCount == 1);
}

TEST_CASE("handles that do not belong to the graph are rejected")
{
    RG::RenderGraph graph;
    graph.CreateTexture("T", Texture());
    graph.AddPass("P", PassType::Raster).Write(ResourceHandle{ 7 }, Access::RenderTarget).Read(ResourceHandle{}, Access::SrvPixel);
    graph.Export(ResourceHandle{ 9 });
    CHECK(graph.Errors().size() == 3);
    for (const RG::GraphError& error : graph.Errors())
    {
        CHECK(error.code == ErrorCode::InvalidHandle);
    }
    CHECK_FALSE(graph.Compile());
}

TEST_CASE("declarations must go to the last added pass")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    RG::PassBuilder first = graph.AddPass("First", PassType::Raster);
    graph.AddPass("Second", PassType::Raster).Write(t, Access::RenderTarget);
    first.Write(t, Access::RenderTarget);
    first.Execute([](ID3D12GraphicsCommandList*) {});
    CHECK(graph.Errors().size() == 2);
    CHECK(graph.HasError(ErrorCode::DeclarationOutOfOrder));
    CHECK(graph.Passes()[0].usageCount == 0);
    CHECK_FALSE(graph.Passes()[0].execute);
}

TEST_CASE("declaring after Compile, compiling twice and a second Execute lambda are errors")
{
    RG::RenderGraph graph;
    int destroyed = 0;
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture());
    {
        DestroyCounter counter(&destroyed);
        graph.AddPass("P", PassType::Raster)
            .Write(out, Access::RenderTarget)
            .Execute([](ID3D12GraphicsCommandList*) {})
            .Execute([counter](ID3D12GraphicsCommandList*) {}); // 두 번째는 버리고 소멸시킨다
    }
    CHECK(graph.HasError(ErrorCode::DuplicateExecute));
    CHECK(destroyed == 2); // 지역 counter + 버린 클로저 (임시 람다는 이동 뒤 비어 있다)

    RG::RenderGraph second;
    const ResourceHandle back = second.ImportTexture("Out", nullptr, Texture());
    second.AddPass("P", PassType::Raster).Write(back, Access::RenderTarget);
    REQUIRE(second.Compile());
    second.AddPass("Late", PassType::Raster);
    second.CreateTexture("Late", Texture());
    CHECK_FALSE(second.Compile());
    CHECK(second.Errors().size() == 3);
    for (const RG::GraphError& error : second.Errors())
    {
        CHECK(error.code == ErrorCode::GraphAlreadyCompiled);
    }
}

TEST_CASE("exporting a transient that no pass writes is an error")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    graph.Export(t);
    CHECK_FALSE(graph.Compile());
    CHECK(graph.HasError(ErrorCode::ExportNotWritten));
}

// --- Reset과 클로저 수명 ------------------------------------------------------------------

TEST_CASE("Reset destroys closures and reuses the arena across frames")
{
    RG::RenderGraph graph;
    int destroyed = 0;
    int calls = 0;
    size_t reservedAfterFirstFrame = 0;
    for (int frame = 0; frame < 4; ++frame)
    {
        graph.Reset();
        const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture());
        const ResourceHandle depth = graph.CreateTexture("Depth", Texture(64, 64, 1, DXGI_FORMAT_D32_FLOAT));
        CHECK(back.index == 0); // Reset 뒤 핸들은 처음부터 다시 매긴다
        for (int i = 0; i < 50; ++i)
        {
            DestroyCounter counter(&destroyed);
            graph.AddPass("Pass with a fairly long name to use arena space", PassType::Raster)
                .Write(back, Access::RenderTarget)
                .Write(depth, Access::DepthWrite)
                .Execute([counter, &calls](ID3D12GraphicsCommandList*) { ++calls; });
        }
        REQUIRE(graph.Compile());
        graph.Execute(nullptr);
        if (frame == 0)
        {
            reservedAfterFirstFrame = graph.ArenaReservedBytes();
        }
        // 같은 모양의 프레임이면 아레나가 더 자라지 않는다.
        CHECK(graph.ArenaReservedBytes() == reservedAfterFirstFrame);
    }
    CHECK(calls == 200);
    // 프레임마다 지역 counter 50개 + 앞 프레임의 클로저 50개 (마지막 프레임 클로저는 아직 산다).
    CHECK(destroyed == 200 + 150);
    graph.Reset();
    CHECK(destroyed == 400);
    CHECK(graph.Passes().empty());
}

// --- 지금 프레임의 모양 (M4-2가 옮길 패스) --------------------------------------------------------

TEST_CASE("current frame shape: clear, mesh, ui and capture")
{
    RG::RenderGraph graph;
    Recorder recorder;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture(1920, 1080));
    const ResourceHandle depth = graph.CreateTexture("Depth", Texture(1920, 1080, 1, DXGI_FORMAT_D32_FLOAT));
    const ResourceHandle readback = graph.CreateBuffer("CaptureReadback", { 1920ull * 1080 * 4 });
    const PassHandle clear = graph.AddPass("Clear", PassType::Raster)
                                 .Write(back, Access::RenderTarget)
                                 .Write(depth, Access::DepthWrite)
                                 .Execute(recorder.Make("Clear"));
    const PassHandle mesh = graph.AddPass("Mesh", PassType::Raster)
                                .Write(back, Access::RenderTarget)
                                .Write(depth, Access::DepthWrite)
                                .Execute(recorder.Make("Mesh"));
    const PassHandle ui = graph.AddPass("UI", PassType::Raster).Write(back, Access::RenderTarget).Execute(recorder.Make("UI"));
    const PassHandle capture = graph.AddPass("Capture", PassType::Copy, PassFlags::NeverCull)
                                   .Read(back, Access::CopySrc)
                                   .Write(readback, Access::CopyDst)
                                   .Execute(recorder.Make("Capture"));
    REQUIRE(graph.Compile());
    CHECK(graph.Stats().culledPasses == 0);
    CHECK(FindEdge(graph, clear, mesh)->kind == EdgeKind::WriteAfterWrite);
    CHECK(FindEdge(graph, mesh, ui)->kind == EdgeKind::WriteAfterWrite);
    CHECK(FindEdge(graph, ui, capture)->kind == EdgeKind::ReadAfterWrite);
    // 깊이는 Clear와 Mesh에서만 산다 (M4-3에서 transient로 옮길 때 쓰는 수명).
    CHECK(graph.Lifetime(depth).firstPass == clear);
    CHECK(graph.Lifetime(depth).lastPass == mesh);
    CHECK(graph.Lifetime(back).lastPass == capture);
    graph.Execute(nullptr);
    CHECK(recorder.calls == std::vector<std::string>{ "Clear", "Mesh", "UI", "Capture" });
}

// --- dot 출력 ------------------------------------------------------------------------------

TEST_CASE("dot output lists passes, resource versions, accesses and culled passes")
{
    RG::RenderGraph graph;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture(1920, 1080));
    const ResourceHandle chain = graph.CreateTexture("Chain", Texture(256, 256, 3, DXGI_FORMAT_R16G16B16A16_FLOAT));
    const ResourceHandle dead = graph.CreateTexture("Dead \"quoted\"", Texture());
    graph.AddPass("Mip0", PassType::Compute).Write(chain, Access::Uav, SubresourceRange::Mip(0));                      // p0
    graph.AddPass("Mip1", PassType::Compute).Read(chain, Access::SrvNonPixel, SubresourceRange::Mip(0))
        .Write(chain, Access::Uav, SubresourceRange::Mip(1));                                                             // p1
    graph.AddPass("Mip2", PassType::Compute).Read(chain, Access::SrvNonPixel, SubresourceRange::Mip(1))
        .Write(chain, Access::Uav, SubresourceRange::Mip(2));                                                             // p2
    graph.AddPass("Unused", PassType::Raster).Write(dead, Access::RenderTarget);                                         // p3, culled
    graph.AddPass("Present", PassType::Raster).Read(chain, Access::SrvPixel).Write(back, Access::RenderTarget);           // p4
    REQUIRE(graph.Compile());

    const std::string dot = RG::ToDot(graph);
    CHECK(dot.rfind("digraph RenderGraph {", 0) == 0);
    CHECK(Contains(dot, "// 5 passes (1 culled), 3 resources"));
    CHECK(Contains(dot, "label=\"#0 Mip0\\n(compute)\""));
    CHECK(Contains(dot, "label=\"#3 Present\\n(raster)\""));
    // culling된 패스는 실행 위치 없이 culled 표시.
    CHECK(Contains(dot, "label=\"Unused\\n(raster)\\nculled\""));
    // 쓰기마다 새 판: Chain(r1)은 v1, v2, v3. 읽기는 그 때의 판에서 나간다.
    CHECK(Contains(dot, "p0 -> r1_1 [label=\"Uav\\nmip 0\"]"));
    CHECK(Contains(dot, "r1_1 -> p1 [label=\"SrvNonPixel\\nmip 0\"]"));
    CHECK(Contains(dot, "p1 -> r1_2 [label=\"Uav\\nmip 1\"]"));
    CHECK(Contains(dot, "r1_3 -> p4 [label=\"SrvPixel\"]"));
    CHECK(Contains(dot, "p4 -> r0_1 [label=\"RenderTarget\"]"));
    // import한 리소스 모양과 desc, 수명.
    CHECK(Contains(dot, "r0_1 [shape=doubleoctagon"));
    CHECK(Contains(dot, "1920x1080 R8G8B8A8_UNORM"));
    CHECK(Contains(dot, "256x256 R16G16B16A16_FLOAT, 3 mips"));
    CHECK(Contains(dot, "lifetime #0..#3"));
    // 이름의 따옴표는 이스케이프한다. culling된 패스가 만든 판은 점선 회색.
    CHECK(Contains(dot, "Dead \\\"quoted\\\" v1"));
    CHECK(Contains(dot, "unused after culling"));
    CHECK(Contains(dot, "p3 -> r2_1 [label=\"RenderTarget\", style=dashed"));
    CHECK(dot.back() == '\n');
    CHECK(Contains(dot, "}\n"));
}

TEST_CASE("dot output before Compile and with errors")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    graph.AddPass("Reader", PassType::Raster).Read(t, Access::SrvPixel);
    const std::string before = RG::ToDot(graph);
    CHECK(Contains(before, "not compiled"));
    CHECK(Contains(before, "label=\"Reader\\n(raster)\""));
    // 쓰지 않은 transient를 읽으면 v0 노드를 빨갛게 그린다.
    CHECK(Contains(before, "T v0\\n(never written)"));
    CHECK(Contains(before, "color=red"));

    CHECK_FALSE(graph.Compile());
    const std::string after = RG::ToDot(graph);
    CHECK(Contains(after, "// error ReadBeforeWrite: pass 'Reader' reads 'T' mip 0 slice 0 before any pass writes it"));
}

namespace
{
    // 실행마다 다른 임시 폴더 (두 빌드의 ctest를 동시에 돌려도 부딪치지 않게, M5-3).
    std::filesystem::path UniqueTempDirectory(std::string_view prefix)
    {
        const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        return std::filesystem::temp_directory_path() / std::format("{}_{}_{}_{}", prefix, _getpid(), std::random_device{}(), ticks);
    }
}

TEST_CASE("WriteDot writes the same text to a file")
{
    RG::RenderGraph graph;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture());
    graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget);
    REQUIRE(graph.Compile());

    const std::filesystem::path path = UniqueTempDirectory("myengine_rendergraph_test") / "graph.dot";
    std::filesystem::remove(path);
    REQUIRE(RG::WriteDot(graph, path));
    std::ifstream file(path, std::ios::binary);
    std::stringstream contents;
    contents << file.rdbuf();
    CHECK(contents.str() == RG::ToDot(graph));
    file.close();
    std::filesystem::remove_all(path.parent_path());
}

// --- 상태 추적과 배리어 (M4-2, 결정 0027) ---------------------------------------------------

namespace
{
    constexpr D3D12_RESOURCE_STATES kPsrNpsr =
        static_cast<D3D12_RESOURCE_STATES>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // 배리어를 "BackBuffer all: COMMON -> RENDER_TARGET", "Buffer UAV" 형태의 문자열로 바꾼다.
    std::vector<std::string> Describe(const RG::RenderGraph& graph, std::span<const RG::BarrierRecord> barriers)
    {
        std::vector<std::string> lines;
        for (const RG::BarrierRecord& barrier : barriers)
        {
            const std::string name(graph.Resource(barrier.resource).name);
            if (barrier.type == RG::BarrierType::Uav)
            {
                lines.push_back(name + " UAV");
                continue;
            }
            const std::string sub = barrier.subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES
                ? std::string("all") : "sub " + std::to_string(barrier.subresource);
            lines.push_back(name + " " + sub + ": " + RG::ResourceStateToString(barrier.before) + " -> "
                + RG::ResourceStateToString(barrier.after));
        }
        return lines;
    }

    using Lines = std::vector<std::string>;
}

TEST_CASE("access maps to legacy resource states")
{
    CHECK(RG::ToResourceState(Access::None) == D3D12_RESOURCE_STATE_COMMON);
    CHECK(RG::ToResourceState(Access::SrvPixel) == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    CHECK(RG::ToResourceState(Access::SrvNonPixel) == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    CHECK(RG::ToResourceState(Access::DepthRead) == D3D12_RESOURCE_STATE_DEPTH_READ);
    CHECK(RG::ToResourceState(Access::CopySrc) == D3D12_RESOURCE_STATE_COPY_SOURCE);
    CHECK(RG::ToResourceState(Access::IndirectArgs) == D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    CHECK(RG::ToResourceState(Access::VertexOrConstant) == D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    CHECK(RG::ToResourceState(Access::IndexBuffer) == D3D12_RESOURCE_STATE_INDEX_BUFFER);
    CHECK(RG::ToResourceState(Access::Uav) == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    CHECK(RG::ToResourceState(Access::RenderTarget) == D3D12_RESOURCE_STATE_RENDER_TARGET);
    CHECK(RG::ToResourceState(Access::DepthWrite) == D3D12_RESOURCE_STATE_DEPTH_WRITE);
    CHECK(RG::ToResourceState(Access::CopyDst) == D3D12_RESOURCE_STATE_COPY_DEST);
    // 읽기끼리는 상태 비트의 OR.
    CHECK(RG::ToResourceState(Access::SrvPixel | Access::SrvNonPixel) == kPsrNpsr);
    CHECK(RG::ToResourceState(Access::DepthRead | Access::SrvPixel)
        == (D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));

    CHECK(RG::IsReadOnlyState(kPsrNpsr));
    CHECK(RG::IsReadOnlyState(D3D12_RESOURCE_STATE_GENERIC_READ));
    CHECK_FALSE(RG::IsReadOnlyState(D3D12_RESOURCE_STATE_COMMON));
    CHECK_FALSE(RG::IsReadOnlyState(D3D12_RESOURCE_STATE_RENDER_TARGET));
    CHECK_FALSE(RG::IsReadOnlyState(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_DEPTH_WRITE));
    CHECK(RG::ResourceStateToString(D3D12_RESOURCE_STATE_PRESENT) == "COMMON");
    CHECK(RG::ResourceStateToString(kPsrNpsr) == "NON_PIXEL_SHADER_RESOURCE|PIXEL_SHADER_RESOURCE");
}

TEST_CASE("current frame barriers: back buffer PRESENT round trip, imported depth and readback need none")
{
    for (const bool capture : { false, true })
    {
        CAPTURE(capture);
        RG::RenderGraph graph;
        const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture(1920, 1080),
            RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        const ResourceHandle depth = graph.ImportTexture("Depth", nullptr, Texture(1920, 1080, 1, DXGI_FORMAT_D32_FLOAT),
            RG::ImportState::Keep(D3D12_RESOURCE_STATE_DEPTH_WRITE));
        const PassHandle clear = graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite);
        const PassHandle mesh = graph.AddPass("Mesh", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite);
        const PassHandle ui = graph.AddPass("UI", PassType::Raster).Write(back, Access::RenderTarget);
        PassHandle copy;
        if (capture)
        {
            const ResourceHandle readback = graph.ImportBuffer("CaptureReadback", nullptr, { 1920ull * 1080 * 4 },
                RG::ImportState::Keep(D3D12_RESOURCE_STATE_COPY_DEST));
            copy = graph.AddPass("Capture", PassType::Copy, PassFlags::NeverCull).Read(back, Access::CopySrc).Write(readback, Access::CopyDst);
        }
        REQUIRE(graph.Compile());

        CHECK(Describe(graph, graph.PassBarriers(clear)) == Lines{ "BackBuffer all: COMMON -> RENDER_TARGET" });
        CHECK(graph.PassBarriers(mesh).empty());
        CHECK(graph.PassBarriers(ui).empty());
        if (capture)
        {
            CHECK(Describe(graph, graph.PassBarriers(copy)) == Lines{ "BackBuffer all: RENDER_TARGET -> COPY_SOURCE" });
            CHECK(Describe(graph, graph.FinalBarriers()) == Lines{ "BackBuffer all: COPY_SOURCE -> COMMON" });
        }
        else
        {
            CHECK(Describe(graph, graph.FinalBarriers()) == Lines{ "BackBuffer all: RENDER_TARGET -> COMMON" });
        }
        // 수동 기록과 같은 수: 평소 2개(호출 2번), 캡처 3개(호출 3번).
        CHECK(graph.Stats().barriers == (capture ? 3u : 2u));
        CHECK(graph.Stats().barrierBatches == (capture ? 3u : 2u));
        CHECK(graph.Lifetime(back).initialState == D3D12_RESOURCE_STATE_PRESENT);
        CHECK(graph.Lifetime(back).finalState == D3D12_RESOURCE_STATE_PRESENT);
        CHECK(graph.Lifetime(depth).finalState == D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
}

TEST_CASE("same state needs no barrier and transitions follow the declared accesses")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.ImportTexture("T", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
    const PassHandle a = graph.AddPass("A", PassType::Raster).Write(t, Access::RenderTarget);
    const PassHandle b = graph.AddPass("B", PassType::Raster).Write(t, Access::RenderTarget);
    const PassHandle c = graph.AddPass("C", PassType::Copy).Write(t, Access::CopyDst);
    const PassHandle d = graph.AddPass("D", PassType::Raster).Write(t, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.PassBarriers(a).empty());
    CHECK(graph.PassBarriers(b).empty());
    CHECK(Describe(graph, graph.PassBarriers(c)) == Lines{ "T all: RENDER_TARGET -> COPY_DEST" });
    CHECK(Describe(graph, graph.PassBarriers(d)) == Lines{ "T all: COPY_DEST -> RENDER_TARGET" });
    CHECK(graph.FinalBarriers().empty());
    CHECK(graph.Stats().barriers == 2);
    CHECK(graph.Stats().barrierBatches == 2);
}

TEST_CASE("consecutive reads merge into one read state")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
    const PassHandle writer = graph.AddPass("Writer", PassType::Raster).Write(t, Access::RenderTarget);
    const PassHandle pixel = graph.AddPass("PixelRead", PassType::Raster).Read(t, Access::SrvPixel).Write(out, Access::RenderTarget);
    const PassHandle compute = graph.AddPass("ComputeRead", PassType::Compute).Read(t, Access::SrvNonPixel).Write(out, Access::Uav);
    const PassHandle again = graph.AddPass("PixelAgain", PassType::Raster).Read(t, Access::SrvPixel).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    // transient는 첫 사용 상태로 만든다고 본다 (M4-3). 첫 사용에 배리어가 없다.
    CHECK(graph.Lifetime(t).initialState == D3D12_RESOURCE_STATE_RENDER_TARGET);
    CHECK(graph.PassBarriers(writer).empty());
    // 쓰기 뒤 이어지는 읽기 셋(PixelRead, ComputeRead, PixelAgain)을 합친 상태로 한 번에 옮긴다.
    CHECK(Describe(graph, graph.PassBarriers(pixel)) == Lines{ "T all: RENDER_TARGET -> NON_PIXEL_SHADER_RESOURCE|PIXEL_SHADER_RESOURCE" });
    CHECK(Describe(graph, graph.PassBarriers(compute)) == Lines{ "Out all: RENDER_TARGET -> UNORDERED_ACCESS" });
    CHECK(Describe(graph, graph.PassBarriers(again)) == Lines{ "Out all: UNORDERED_ACCESS -> RENDER_TARGET" });
    CHECK(graph.Lifetime(t).finalState == kPsrNpsr);
}

TEST_CASE("an imported read state that already covers the read needs no barrier")
{
    RG::RenderGraph graph;
    const ResourceHandle texture = graph.ImportTexture("SceneTexture", nullptr, Texture(), RG::ImportState::Keep(kPsrNpsr));
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
    const PassHandle draw = graph.AddPass("Draw", PassType::Raster).Read(texture, Access::SrvPixel).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.PassBarriers(draw).empty());
    CHECK(graph.FinalBarriers().empty());
    CHECK(graph.Stats().barriers == 0);
}

TEST_CASE("states are tracked per subresource (mip chain)")
{
    RG::RenderGraph graph;
    const ResourceHandle chain = graph.CreateTexture("Chain", Texture(256, 256, 3));
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
    const PassHandle mip0 = graph.AddPass("Mip0", PassType::Compute).Write(chain, Access::Uav, SubresourceRange::Mip(0));
    const PassHandle mip1 = graph.AddPass("Mip1", PassType::Compute)
                                .Read(chain, Access::SrvNonPixel, SubresourceRange::Mip(0))
                                .Write(chain, Access::Uav, SubresourceRange::Mip(1));
    const PassHandle mip2 = graph.AddPass("Mip2", PassType::Compute)
                                .Read(chain, Access::SrvNonPixel, SubresourceRange::Mip(1))
                                .Write(chain, Access::Uav, SubresourceRange::Mip(2));
    const PassHandle use = graph.AddPass("Use", PassType::Raster).Read(chain, Access::SrvPixel).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.Lifetime(chain).initialState == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    CHECK(graph.PassBarriers(mip0).empty());
    // 밉 0은 Mip1과 Use가 이어 읽으므로 두 읽기를 합친 상태로 한 번 옮긴다.
    CHECK(Describe(graph, graph.PassBarriers(mip1)) == Lines{ "Chain sub 0: UNORDERED_ACCESS -> NON_PIXEL_SHADER_RESOURCE|PIXEL_SHADER_RESOURCE" });
    CHECK(Describe(graph, graph.PassBarriers(mip2)) == Lines{ "Chain sub 1: UNORDERED_ACCESS -> NON_PIXEL_SHADER_RESOURCE|PIXEL_SHADER_RESOURCE" });
    // 다른 밉은 첫 사용(UAV, Mip1/Mip2의 쓰기)에 전이가 없다: 리소스 전체가 UAV로 시작한다.
    CHECK(Describe(graph, graph.PassBarriers(use)) == Lines{ "Chain sub 2: UNORDERED_ACCESS -> PIXEL_SHADER_RESOURCE" });
}

TEST_CASE("transitions of every subresource collapse into one ALL_SUBRESOURCES barrier")
{
    RG::RenderGraph graph;
    const ResourceHandle texture = graph.ImportTexture("Tex", nullptr, Texture(64, 64, 4),
        RG::ImportState::Keep(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
    const PassHandle one = graph.AddPass("OneMip", PassType::Copy).Write(texture, Access::CopyDst, SubresourceRange::Mip(1));
    const PassHandle all = graph.AddPass("AllMips", PassType::Copy).Write(texture, Access::CopyDst);
    REQUIRE(graph.Compile());
    CHECK(Describe(graph, graph.PassBarriers(one)) == Lines{ "Tex sub 1: PIXEL_SHADER_RESOURCE -> COPY_DEST" });
    // 밉 1은 이미 COPY_DEST다. 나머지 셋만 서브리소스마다 옮긴다.
    CHECK(Describe(graph, graph.PassBarriers(all)) == Lines{
        "Tex sub 0: PIXEL_SHADER_RESOURCE -> COPY_DEST",
        "Tex sub 2: PIXEL_SHADER_RESOURCE -> COPY_DEST",
        "Tex sub 3: PIXEL_SHADER_RESOURCE -> COPY_DEST" });
    // 끝에서는 네 밉이 모두 같은 전이라 하나로 묶는다.
    CHECK(Describe(graph, graph.FinalBarriers()) == Lines{ "Tex all: COPY_DEST -> PIXEL_SHADER_RESOURCE" });
    CHECK(graph.Stats().barriers == 5);
    CHECK(graph.Stats().barrierBatches == 3);
}

TEST_CASE("UAV after UAV on the same subresource gets a UAV barrier")
{
    RG::RenderGraph graph;
    const ResourceHandle buffer = graph.CreateBuffer("Buffer", { 1024 });
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
    const PassHandle first = graph.AddPass("First", PassType::Compute).Write(buffer, Access::Uav);
    const PassHandle second = graph.AddPass("Second", PassType::Compute).Write(buffer, Access::Uav);
    const PassHandle third = graph.AddPass("Third", PassType::Compute).Write(buffer, Access::Uav);
    const PassHandle read = graph.AddPass("Read", PassType::Raster).Read(buffer, Access::SrvPixel).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    // transient 버퍼는 COMMON으로 만들어지고 첫 UAV 사용에서 암묵 승격한다. 첫 쓰기 앞에는 UAV 배리어도 없다.
    CHECK(graph.Lifetime(buffer).initialState == D3D12_RESOURCE_STATE_COMMON);
    CHECK(graph.PassBarriers(first).empty());
    CHECK(Describe(graph, graph.PassBarriers(second)) == Lines{ "Buffer UAV" });
    CHECK(Describe(graph, graph.PassBarriers(third)) == Lines{ "Buffer UAV" });
    CHECK(Describe(graph, graph.PassBarriers(read)) == Lines{ "Buffer all: UNORDERED_ACCESS -> PIXEL_SHADER_RESOURCE" });
    CHECK(graph.Stats().uavBarriers == 2);
    CHECK(graph.Stats().implicitPromotions == 1);
}

TEST_CASE("imported COMMON buffer is promoted and decays without barriers")
{
    // --release-test의 시험 복사: COMMON 버퍼에 복사하고 그대로 둔다.
    RG::RenderGraph graph;
    const ResourceHandle buffer = graph.ImportBuffer("ReleaseTestBuffer", nullptr, { 4096 });
    const PassHandle copy = graph.AddPass("ReleaseTest", PassType::Copy, PassFlags::NeverCull).Write(buffer, Access::CopyDst);
    REQUIRE(graph.Compile());
    CHECK(graph.PassBarriers(copy).empty());
    CHECK(graph.FinalBarriers().empty());
    CHECK(graph.Stats().barriers == 0);
    CHECK(graph.Stats().implicitPromotions == 1);
    CHECK(graph.Stats().implicitDecays == 1);
    CHECK(graph.Lifetime(buffer).finalState == D3D12_RESOURCE_STATE_COMMON);

    // 텍스처는 승격을 모델링하지 않는다: COMMON 텍스처는 명시적으로 옮기고 되돌린다.
    RG::RenderGraph textureGraph;
    const ResourceHandle texture = textureGraph.ImportTexture("Tex", nullptr, Texture());
    const PassHandle write = textureGraph.AddPass("Write", PassType::Copy).Write(texture, Access::CopyDst);
    REQUIRE(textureGraph.Compile());
    CHECK(Describe(textureGraph, textureGraph.PassBarriers(write)) == Lines{ "Tex all: COMMON -> COPY_DEST" });
    CHECK(Describe(textureGraph, textureGraph.FinalBarriers()) == Lines{ "Tex all: COPY_DEST -> COMMON" });
}

TEST_CASE("imported resource ends in its final state even if no pass touches it")
{
    RG::RenderGraph graph;
    const ResourceHandle texture = graph.ImportTexture("Tex", nullptr, Texture(),
        { D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE });
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
    graph.AddPass("Draw", PassType::Raster).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(Describe(graph, graph.FinalBarriers()) == Lines{ "Tex all: COPY_DEST -> PIXEL_SHADER_RESOURCE" });
    CHECK(graph.Lifetime(texture).initialState == D3D12_RESOURCE_STATE_COPY_DEST);
    CHECK(graph.Lifetime(texture).finalState == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

TEST_CASE("culled passes add no barriers and do not change tracked state")
{
    RG::RenderGraph graph;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
    const ResourceHandle unused = graph.CreateTexture("Unused", Texture());
    const PassHandle dead = graph.AddPass("Dead", PassType::Raster).Write(unused, Access::RenderTarget);
    const PassHandle draw = graph.AddPass("Draw", PassType::Raster).Write(back, Access::RenderTarget);
    REQUIRE(graph.Compile());
    REQUIRE(graph.IsCulled(dead));
    CHECK(graph.PassBarriers(dead).empty());
    CHECK(Describe(graph, graph.PassBarriers(draw)) == Lines{ "BackBuffer all: COMMON -> RENDER_TARGET" });
    CHECK(Describe(graph, graph.FinalBarriers()) == Lines{ "BackBuffer all: RENDER_TARGET -> COMMON" });
}

TEST_CASE("exported transient keeps its last state and gets no final barrier")
{
    RG::RenderGraph graph;
    const ResourceHandle history = graph.CreateTexture("History", Texture());
    const PassHandle write = graph.AddPass("Write", PassType::Raster).Write(history, Access::RenderTarget);
    const PassHandle read = graph.AddPass("Copy", PassType::Copy).Read(history, Access::CopySrc);
    graph.Export(history);
    REQUIRE(graph.Compile());
    // Export가 쓰는 패스를 살린다. 읽기만 하는 Copy는 출력이 없어 빠진다.
    CHECK_FALSE(graph.IsCulled(write));
    CHECK(graph.IsCulled(read));
    CHECK(graph.FinalBarriers().empty());
    CHECK(graph.Lifetime(history).initialState == D3D12_RESOURCE_STATE_RENDER_TARGET);
    CHECK(graph.Lifetime(history).finalState == D3D12_RESOURCE_STATE_RENDER_TARGET);
}

TEST_CASE("Reset clears the barrier plan and the next frame recomputes it")
{
    RG::RenderGraph graph;
    for (int frame = 0; frame < 3; ++frame)
    {
        graph.Reset();
        const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget);
        if (frame == 1)
        {
            const ResourceHandle readback = graph.ImportBuffer("Readback", nullptr, { 256 }, RG::ImportState::Keep(D3D12_RESOURCE_STATE_COPY_DEST));
            graph.AddPass("Capture", PassType::Copy, PassFlags::NeverCull).Read(back, Access::CopySrc).Write(readback, Access::CopyDst);
        }
        REQUIRE(graph.Compile());
        CHECK(graph.Stats().barriers == (frame == 1 ? 3u : 2u));
        CHECK(graph.Barriers().size() == graph.Stats().barriers);
    }
}

TEST_CASE("Execute calls the observer once per surviving pass in order")
{
    struct Observer final : RG::PassObserver
    {
        std::vector<std::string> names;
        void ExecutePass(const RG::PassInfo& pass, ID3D12GraphicsCommandList* list, const RG::ExecuteThunk& execute) override
        {
            names.push_back("begin " + std::string(pass.name));
            execute.Invoke(list);
            names.push_back("end " + std::string(pass.name));
        }
    };
    RG::RenderGraph graph;
    Recorder recorder;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture());
    const ResourceHandle unused = graph.CreateTexture("Unused", Texture());
    graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget).Execute(recorder.Make("Clear"));
    graph.AddPass("Dead", PassType::Raster).Write(unused, Access::RenderTarget).Execute(recorder.Make("Dead"));
    graph.AddPass("Mesh", PassType::Raster).Write(back, Access::RenderTarget).Execute(recorder.Make("Mesh"));
    REQUIRE(graph.Compile());
    Observer observer;
    graph.Execute(nullptr, &observer);
    CHECK(observer.names == std::vector<std::string>{ "begin Clear", "end Clear", "begin Mesh", "end Mesh" });
    CHECK(recorder.calls == std::vector<std::string>{ "Clear", "Mesh" });
}

namespace
{
    std::atomic<int> g_ownerViolations{ 0 };
    void CountViolation(const char*, uint32_t, uint32_t)
    {
        ++g_ownerViolations;
    }
}

TEST_CASE("owner thread check reports calls from another thread")
{
    g_ownerViolations = 0;
    RG::RenderGraph graph;
    graph.BindOwnerThread(&CountViolation);
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture());
    graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget);
    CHECK(g_ownerViolations == 0);
    std::thread other([&] { graph.AddPass("FromOtherThread", PassType::Raster); });
    other.join();
    CHECK(g_ownerViolations == (RG::kOwnerChecksEnabled ? 1 : 0));

    // 소유자를 넘기면 그 스레드에서 쓸 수 있다 (렌더 스레드가 시작할 때).
    g_ownerViolations = 0;
    std::thread render([&]
    {
        graph.BindOwnerThread(&CountViolation);
        graph.Reset();
        graph.AddPass("OnRenderThread", PassType::Raster);
    });
    render.join();
    CHECK(g_ownerViolations == 0);
    graph.UnbindOwnerThread();
    graph.Reset();
    CHECK(g_ownerViolations == 0);
}

// --- 배리어 비교 기준 (M4-4, BarrierBaseline.h) ------------------------------------------------

TEST_CASE("naive per-pass baseline: current frame shape needs 10 barriers in 6 calls where the graph needs 2")
{
    RG::RenderGraph graph;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture(1920, 1080),
        RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
    const ResourceHandle depth = graph.CreateTexture("Depth", Texture(1920, 1080, 1, DXGI_FORMAT_D32_FLOAT));
    graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite);
    graph.AddPass("Mesh", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite);
    graph.AddPass("UI", PassType::Raster).Write(back, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.Stats().barriers == 2);
    CHECK(graph.Stats().barrierBatches == 2);
    // 패스마다 back buffer PRESENT ↔ RT 둘, 깊이 COMMON ↔ DEPTH_WRITE 둘 (Clear, Mesh). 호출은 패스마다 앞뒤 둘.
    const RG::NaiveBarrierCount naive = RG::CountNaiveBarriers(graph);
    CHECK(naive.barriers == 10);
    CHECK(naive.calls == 6);
}

TEST_CASE("naive per-pass baseline counts partial ranges per subresource, skips buffers and adds import final transitions")
{
    RG::RenderGraph graph;
    // 밉 3개 체인: 밉 k-1 읽기 → 밉 k 쓰기. 끝은 import final(PSR)로.
    const ResourceHandle chain = graph.ImportTexture("Chain", nullptr, Texture(256, 256, 3),
        { D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE });
    const ResourceHandle buffer = graph.ImportBuffer("Sink", nullptr, { 256 });
    graph.AddPass("Mip1", PassType::Compute)
        .Read(chain, Access::SrvNonPixel, SubresourceRange::Mip(0))
        .Write(chain, Access::Uav, SubresourceRange::Mip(1));
    graph.AddPass("Mip2", PassType::Compute)
        .Read(chain, Access::SrvNonPixel, SubresourceRange::Mip(1))
        .Write(chain, Access::Uav, SubresourceRange::Mip(2));
    graph.AddPass("Copy", PassType::Copy, PassFlags::NeverCull).Write(buffer, Access::CopyDst);
    graph.AddPass("CopyDstOnly", PassType::Copy, PassFlags::NeverCull).Write(chain, Access::CopyDst, SubresourceRange::Mip(0));
    REQUIRE(graph.Compile());
    // Mip1, Mip2: 서브리소스 둘씩 앞뒤 → 4 + 4. Copy: 버퍼라 0. CopyDstOnly: 쉬는 상태(COPY_DEST)와 같아 0.
    // 끝: Chain final != initial → 1 (호출 1).
    const RG::NaiveBarrierCount naive = RG::CountNaiveBarriers(graph);
    CHECK(naive.barriers == 9);
    CHECK(naive.calls == 5);
}

TEST_CASE("naive per-pass baseline is zero for a graph that did not compile")
{
    RG::RenderGraph graph;
    const ResourceHandle t = graph.CreateTexture("T", Texture());
    graph.AddPass("ReadOnly", PassType::Raster, PassFlags::NeverCull).Read(t, Access::SrvPixel);
    CHECK_FALSE(graph.Compile());
    const RG::NaiveBarrierCount naive = RG::CountNaiveBarriers(graph);
    CHECK(naive.barriers == 0);
    CHECK(naive.calls == 0);
    CHECK(RG::ToDot(graph).find("naive per-pass baseline") == std::string::npos);
}

TEST_CASE("dot header carries graph barriers and the naive baseline")
{
    RG::RenderGraph graph;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
    graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(Contains(RG::ToDot(graph), "// barriers 2 in 2 calls (UAV 0, aliasing 0), discards 0; naive per-pass baseline 2 in 2 calls"));
}

TEST_CASE("naive per-pass baseline adds nothing for reads already covered by the resting read state")
{
    RG::RenderGraph graph;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
    const ResourceHandle scene = graph.ImportTexture("SceneTexture", nullptr, Texture(256, 256, 9),
        RG::ImportState::Keep(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
    graph.AddPass("Mesh", PassType::Raster).Read(scene, Access::SrvPixel).Write(back, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.Stats().barriers == 2);
    const RG::NaiveBarrierCount naive = RG::CountNaiveBarriers(graph); // back buffer 둘만
    CHECK(naive.barriers == 2);
    CHECK(naive.calls == 2);
}
