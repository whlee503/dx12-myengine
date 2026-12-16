// render graph split barrier 옵션 (src/RenderGraph, 결정 0036). GPU 없이 돈다: 배리어 기록(BarrierRecord)의 위치와 split 표시를 본다.
// 틈이 있는 그래프(BEGIN_ONLY는 앞 사용 바로 다음 패스의 배치, END_ONLY는 원래 자리), 틈이 없는 그래프(켬 = 끔), 서브리소스, 읽기 run,
// import 시작·끝 전이, UAV 배리어, dot 출력. aliasing(비활성화 전이)과 합성 그래프 모양은 RenderGraphTransientTests.cpp에 있다.
#include "RenderGraph/RenderGraph.h"
#include "RenderGraph/RenderGraphDot.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace
{
    using RG::Access;
    using RG::BarrierRecord;
    using RG::BarrierSplit;
    using RG::BarrierType;
    using RG::PassHandle;
    using RG::PassType;
    using RG::ResourceHandle;
    using RG::SubresourceRange;

    constexpr D3D12_RESOURCE_STATES kRt = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr D3D12_RESOURCE_STATES kPsr = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr D3D12_RESOURCE_STATES kNpsr = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr D3D12_RESOURCE_STATES kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr uint32_t kAll = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

    RG::TextureDesc Texture(uint32_t size = 64, uint16_t mips = 1)
    {
        RG::TextureDesc desc;
        desc.width = size;
        desc.height = size;
        desc.mipLevels = mips;
        desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        return desc;
    }

    void Noop(ID3D12GraphicsCommandList*) {}

    ID3D12Resource* Fake(uintptr_t value)
    {
        return reinterpret_cast<ID3D12Resource*>(value);
    }

    bool SameRecord(const BarrierRecord& a, const BarrierRecord& b)
    {
        return a.type == b.type && a.split == b.split && a.resource == b.resource && a.subresource == b.subresource && a.before == b.before
            && a.after == b.after && a.aliasBefore == b.aliasBefore;
    }

    // 실행 순서의 배치마다(패스들, 그리고 그래프 끝) 배리어 목록. stripSplit이면 BEGIN_ONLY를 빼고 END_ONLY를 보통 전이로 되돌린다.
    std::vector<std::vector<BarrierRecord>> Batches(const RG::RenderGraph& graph, bool stripSplit = false)
    {
        std::vector<std::vector<BarrierRecord>> batches;
        const auto add = [&](std::span<const BarrierRecord> records)
        {
            std::vector<BarrierRecord>& batch = batches.emplace_back();
            for (BarrierRecord record : records)
            {
                if (stripSplit && record.split == BarrierSplit::Begin)
                {
                    continue;
                }
                if (stripSplit)
                {
                    record.split = BarrierSplit::None;
                }
                batch.push_back(record);
            }
        };
        for (const PassHandle pass : graph.ExecutionOrder())
        {
            add(graph.PassBarriers(pass));
        }
        add(graph.FinalBarriers());
        return batches;
    }

    void CheckSameBatches(const std::vector<std::vector<BarrierRecord>>& a, const std::vector<std::vector<BarrierRecord>>& b)
    {
        REQUIRE(a.size() == b.size());
        for (size_t i = 0; i < a.size(); ++i)
        {
            CAPTURE(i);
            REQUIRE(a[i].size() == b[i].size());
            for (size_t k = 0; k < a[i].size(); ++k)
            {
                CAPTURE(k);
                CHECK(SameRecord(a[i][k], b[i][k]));
            }
        }
    }

    const BarrierRecord* FindSplit(std::span<const BarrierRecord> records, BarrierSplit split, ResourceHandle resource, uint32_t subresource = kAll)
    {
        for (const BarrierRecord& record : records)
        {
            if (record.split == split && record.resource == resource && record.subresource == subresource)
            {
                return &record;
            }
        }
        return nullptr;
    }

    // 쓰기 → 다른 패스 → 읽기: G-buffer → (섀도우 등) → 라이팅 모양.
    struct GapShape
    {
        ResourceHandle back, gbuffer, other;
        PassHandle write, gap, read;

        void Declare(RG::RenderGraph& graph)
        {
            back = graph.ImportTexture("BackBuffer", Fake(0x100), Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
            gbuffer = graph.CreateTexture("GBuffer", Texture());
            other = graph.CreateTexture("Shadow", Texture());
            write = graph.AddPass("GBuffer", PassType::Raster).Write(gbuffer, Access::RenderTarget).Execute(Noop);
            gap = graph.AddPass("Shadow", PassType::Raster).Write(other, Access::RenderTarget).Execute(Noop);
            read = graph.AddPass("Lighting", PassType::Raster)
                       .Read(gbuffer, Access::SrvPixel)
                       .Read(other, Access::SrvPixel)
                       .Write(back, Access::RenderTarget)
                       .Execute(Noop);
        }
    };
}

TEST_CASE("split barriers are off by default and survive Reset once enabled")
{
    RG::RenderGraph graph;
    CHECK_FALSE(graph.SplitBarriersEnabled());
    GapShape shape;
    shape.Declare(graph);
    REQUIRE(graph.Compile());
    CHECK(graph.Stats().splitBarriers == 0);
    for (const BarrierRecord& record : graph.Barriers())
    {
        CHECK(record.split == BarrierSplit::None);
    }

    graph.SetSplitBarriers(true);
    graph.Reset();
    CHECK(graph.SplitBarriersEnabled());
}

TEST_CASE("split: a transition with a pass between the write and the read begins right after the write and ends before the read")
{
    RG::RenderGraph off;
    GapShape offShape;
    offShape.Declare(off);
    REQUIRE(off.Compile());

    RG::RenderGraph on;
    on.SetSplitBarriers(true);
    GapShape shape;
    shape.Declare(on);
    REQUIRE(on.Compile());

    // GBuffer RT → PSR: 앞 사용(GBuffer, 위치 0) 바로 다음 패스(Shadow)의 배치에 BEGIN, Lighting 배치에 END.
    // Shadow RT → PSR은 앞 사용이 바로 앞 패스라 나누지 않는다. back buffer PRESENT → RT도 앞 사용이 없지만 Lighting이 아닌
    // 첫 배치부터 시작할 수 있어 나뉜다 (import의 시작 상태 전이). 끝의 RT → PRESENT는 마지막 패스 바로 뒤라 나누지 않는다.
    const BarrierRecord* begin = FindSplit(on.PassBarriers(shape.gap), BarrierSplit::Begin, shape.gbuffer);
    const BarrierRecord* end = FindSplit(on.PassBarriers(shape.read), BarrierSplit::End, shape.gbuffer);
    REQUIRE(begin != nullptr);
    REQUIRE(end != nullptr);
    CHECK(begin->before == kRt);
    CHECK(begin->after == kPsr);
    CHECK(end->before == kRt);
    CHECK(end->after == kPsr);

    const BarrierRecord* backBegin = FindSplit(on.PassBarriers(shape.write), BarrierSplit::Begin, shape.back);
    const BarrierRecord* backEnd = FindSplit(on.PassBarriers(shape.read), BarrierSplit::End, shape.back);
    REQUIRE(backBegin != nullptr);
    REQUIRE(backEnd != nullptr);
    CHECK(backBegin->before == D3D12_RESOURCE_STATE_PRESENT);
    CHECK(backBegin->after == kRt);
    CHECK(FindSplit(on.PassBarriers(shape.read), BarrierSplit::None, shape.other) != nullptr);
    REQUIRE(on.FinalBarriers().size() == 1);
    CHECK(on.FinalBarriers()[0].split == BarrierSplit::None);

    CHECK(on.Stats().splitBarriers == 2);
    CHECK(on.Stats().barriers == off.Stats().barriers + 2);
    // 끔에서 배리어가 없던 GBuffer, Shadow 배치가 호출 하나씩을 얻는다.
    CHECK(off.Stats().barrierBatches == 2);
    CHECK(on.Stats().barrierBatches == 4);
    // BEGIN을 빼고 END를 보통 전이로 되돌리면 끔과 같다.
    CheckSameBatches(Batches(on, true), Batches(off));

    // 기록 순서: BEGIN_ONLY는 그 배치의 마지막 (그 패스가 필요한 전이 뒤).
    const auto writeBatch = on.PassBarriers(shape.write);
    REQUIRE(writeBatch.size() == 1);
    CHECK(writeBatch[0].split == BarrierSplit::Begin);
}

TEST_CASE("split: a graph without gaps records the same barriers with the option on and off")
{
    // 지금(M4) 프레임 모양: Clear, Mesh, UI, Capture. 모든 전이가 바로 앞 패스의 사용 뒤다.
    const auto declare = [](RG::RenderGraph& graph, bool capture)
    {
        const ResourceHandle back = graph.ImportTexture("BackBuffer", Fake(0x100), Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        RG::TextureDesc depthDesc = Texture();
        depthDesc.format = DXGI_FORMAT_D32_FLOAT;
        const ResourceHandle depth = graph.CreateTexture("Depth", depthDesc);
        graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite).Execute(Noop);
        graph.AddPass("Mesh", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite).Execute(Noop);
        graph.AddPass("UI", PassType::Raster).Write(back, Access::RenderTarget).Execute(Noop);
        if (capture)
        {
            RG::BufferDesc readbackDesc;
            readbackDesc.size = 64 * 64 * 4;
            const ResourceHandle readback = graph.ImportBuffer("CaptureReadback", Fake(0x200), readbackDesc,
                RG::ImportState::Keep(D3D12_RESOURCE_STATE_COPY_DEST));
            graph.AddPass("Capture", PassType::Copy).Read(back, Access::CopySrc).Write(readback, Access::CopyDst).Execute(Noop);
        }
    };
    for (const bool capture : { false, true })
    {
        CAPTURE(capture);
        RG::RenderGraph off;
        declare(off, capture);
        REQUIRE(off.Compile());
        RG::RenderGraph on;
        on.SetSplitBarriers(true);
        declare(on, capture);
        REQUIRE(on.Compile());
        CHECK(on.Stats().splitBarriers == 0);
        CHECK(on.Stats().barriers == off.Stats().barriers);
        CHECK(on.Stats().barrierBatches == off.Stats().barrierBatches);
        CHECK(on.Stats().barriers == (capture ? 3u : 2u));
        CheckSameBatches(Batches(on), Batches(off));
        CHECK(RG::ToDot(on) == RG::ToDot(off));
    }
}

TEST_CASE("split: subresources split separately and merge into ALL_SUBRESOURCES only when their begin positions agree")
{
    // mip 0은 위치 0, mip 1은 위치 1에서 UAV로 쓰고, 위치 2는 다른 리소스, 위치 3에서 모든 밉을 읽는다.
    const auto declare = [](RG::RenderGraph& graph, bool sameWriter, ResourceHandle& chain)
    {
        const ResourceHandle out = graph.ImportTexture("Out", Fake(0x100), Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
        chain = graph.CreateTexture("Chain", Texture(64, 2));
        const ResourceHandle other = graph.CreateTexture("Other", Texture());
        if (sameWriter)
        {
            graph.AddPass("WriteBoth", PassType::Compute).Write(chain, Access::Uav).Execute(Noop);
            graph.AddPass("Idle", PassType::Compute).Write(other, Access::Uav).Execute(Noop);
        }
        else
        {
            graph.AddPass("Write0", PassType::Compute).Write(chain, Access::Uav, SubresourceRange::Mip(0)).Execute(Noop);
            graph.AddPass("Write1", PassType::Compute).Write(chain, Access::Uav, SubresourceRange::Mip(1)).Execute(Noop);
        }
        graph.AddPass("Unrelated", PassType::Compute).Write(other, Access::Uav).Execute(Noop);
        graph.AddPass("ReadAll", PassType::Compute).Read(chain, Access::SrvNonPixel).Read(other, Access::SrvNonPixel).Write(out, Access::Uav).Execute(Noop);
    };

    SUBCASE("different writers: one split per mip")
    {
        RG::RenderGraph off;
        ResourceHandle offChain;
        declare(off, false, offChain);
        REQUIRE(off.Compile());
        // 끔: 두 밉이 같은 전이라 ALL_SUBRESOURCES 하나.
        const auto offRead = off.PassBarriers(off.ExecutionOrder()[3]);
        REQUIRE(FindSplit(offRead, BarrierSplit::None, offChain) != nullptr);

        RG::RenderGraph on;
        on.SetSplitBarriers(true);
        ResourceHandle chain;
        declare(on, false, chain);
        REQUIRE(on.Compile());
        const auto order = on.ExecutionOrder();
        // mip 0: 마지막 사용 위치 0 → BEGIN은 위치 1 배치. mip 1: 마지막 사용 위치 1 → 위치 2 배치.
        CHECK(FindSplit(on.PassBarriers(order[1]), BarrierSplit::Begin, chain, 0) != nullptr);
        CHECK(FindSplit(on.PassBarriers(order[2]), BarrierSplit::Begin, chain, 1) != nullptr);
        CHECK(FindSplit(on.PassBarriers(order[3]), BarrierSplit::End, chain, 0) != nullptr);
        CHECK(FindSplit(on.PassBarriers(order[3]), BarrierSplit::End, chain, 1) != nullptr);
        CHECK(FindSplit(on.PassBarriers(order[3]), BarrierSplit::End, chain, kAll) == nullptr);
        CHECK(on.Stats().splitBarriers == 2);
        // 서브리소스로 나뉘어 끔보다 END가 하나 많다 (ALL_SUBRESOURCES 하나 → 밉 둘).
        CHECK(on.Stats().barriers == off.Stats().barriers + 3);
    }

    SUBCASE("same writer: one ALL_SUBRESOURCES split")
    {
        RG::RenderGraph on;
        on.SetSplitBarriers(true);
        ResourceHandle chain;
        declare(on, true, chain);
        REQUIRE(on.Compile());
        const auto order = on.ExecutionOrder();
        const BarrierRecord* begin = FindSplit(on.PassBarriers(order[1]), BarrierSplit::Begin, chain, kAll);
        REQUIRE(begin != nullptr);
        CHECK(begin->before == kUav);
        CHECK(begin->after == kNpsr);
        CHECK(FindSplit(on.PassBarriers(order[3]), BarrierSplit::End, chain, kAll) != nullptr);
    }
}

TEST_CASE("split: a merged read run transitions once, to the merged state, from after the write")
{
    RG::RenderGraph graph;
    graph.SetSplitBarriers(true);
    const ResourceHandle out = graph.ImportTexture("Out", Fake(0x100), Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
    const ResourceHandle hdr = graph.CreateTexture("HDR", Texture());
    const ResourceHandle other = graph.CreateTexture("Other", Texture());
    graph.AddPass("Write", PassType::Raster).Write(hdr, Access::RenderTarget).Execute(Noop);
    graph.AddPass("Gap", PassType::Raster).Write(other, Access::RenderTarget).Execute(Noop);
    const PassHandle readPixel = graph.AddPass("ReadPixel", PassType::Raster).Read(hdr, Access::SrvPixel).Write(other, Access::RenderTarget).Execute(Noop);
    const PassHandle readCompute = graph.AddPass("ReadCompute", PassType::Compute).Read(hdr, Access::SrvNonPixel).Read(other, Access::SrvNonPixel)
        .Write(out, Access::Uav).Execute(Noop);
    REQUIRE(graph.Compile());

    const BarrierRecord* end = FindSplit(graph.PassBarriers(readPixel), BarrierSplit::End, hdr);
    REQUIRE(end != nullptr);
    CHECK(end->after == (kPsr | kNpsr));
    CHECK(FindSplit(graph.PassBarriers(graph.ExecutionOrder()[1]), BarrierSplit::Begin, hdr) != nullptr);
    // run의 두 번째 읽기는 전이가 없다.
    CHECK(FindSplit(graph.PassBarriers(readCompute), BarrierSplit::None, hdr) == nullptr);
    CHECK(FindSplit(graph.PassBarriers(readCompute), BarrierSplit::End, hdr) == nullptr);
}

TEST_CASE("split: import start and final transitions split when another pass sits between them and the use")
{
    RG::RenderGraph off;
    RG::RenderGraph on;
    on.SetSplitBarriers(true);
    ResourceHandle imported;
    for (RG::RenderGraph* graph : { &off, &on })
    {
        const ResourceHandle back = graph->ImportTexture("BackBuffer", Fake(0x100), Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        // 그래프 밖에서 PSR로 쉬는 텍스처. 위치 1에서 쓰고 위치 3(마지막)은 다른 리소스만 쓴다.
        imported = graph->ImportTexture("History", Fake(0x200), Texture(), RG::ImportState::Keep(kPsr));
        const ResourceHandle temp = graph->CreateTexture("Temp", Texture());
        graph->AddPass("First", PassType::Raster).Write(temp, Access::RenderTarget).Execute(Noop);
        graph->AddPass("WriteHistory", PassType::Raster).Read(temp, Access::SrvPixel).Write(imported, Access::RenderTarget).Execute(Noop);
        graph->AddPass("Middle", PassType::Raster).Write(temp, Access::RenderTarget).Execute(Noop);
        graph->AddPass("Present", PassType::Raster).Read(temp, Access::SrvPixel).Write(back, Access::RenderTarget).Execute(Noop);
        REQUIRE(graph->Compile());
    }
    const auto order = on.ExecutionOrder();
    // 시작: PSR → RT는 앞 사용이 없어 첫 배치(위치 0)에서 시작한다.
    const BarrierRecord* startBegin = FindSplit(on.PassBarriers(order[0]), BarrierSplit::Begin, imported);
    REQUIRE(startBegin != nullptr);
    CHECK(startBegin->before == kPsr);
    CHECK(startBegin->after == kRt);
    CHECK(FindSplit(on.PassBarriers(order[1]), BarrierSplit::End, imported) != nullptr);
    // 끝: RT → PSR은 마지막 사용(위치 1) 다음 배치(위치 2)에서 시작해 그래프 끝 배치에서 끝난다.
    const BarrierRecord* finalBegin = FindSplit(on.PassBarriers(order[2]), BarrierSplit::Begin, imported);
    REQUIRE(finalBegin != nullptr);
    CHECK(finalBegin->before == kRt);
    CHECK(finalBegin->after == kPsr);
    CHECK(FindSplit(on.FinalBarriers(), BarrierSplit::End, imported) != nullptr);
    CHECK(on.Lifetime(imported).finalState == kPsr);
    CheckSameBatches(Batches(on, true), Batches(off));
}

TEST_CASE("split: UAV barriers are never split")
{
    RG::RenderGraph graph;
    graph.SetSplitBarriers(true);
    const ResourceHandle out = graph.ImportTexture("Out", Fake(0x100), Texture(), RG::ImportState::Keep(kUav));
    const ResourceHandle other = graph.CreateTexture("Other", Texture());
    graph.AddPass("A", PassType::Compute).Write(out, Access::Uav).Execute(Noop);
    graph.AddPass("B", PassType::Compute).Write(other, Access::Uav).Execute(Noop);
    graph.AddPass("C", PassType::Compute).Read(other, Access::SrvNonPixel).Write(out, Access::Uav).Execute(Noop);
    REQUIRE(graph.Compile());
    CHECK(graph.Stats().uavBarriers == 1);
    CHECK(graph.Stats().splitBarriers == 0);
    for (const BarrierRecord& record : graph.Barriers())
    {
        CHECK(record.split == BarrierSplit::None);
    }
}

TEST_CASE("split: dot output shows split barriers as dotted pass-to-pass edges and a header line")
{
    RG::RenderGraph off;
    GapShape offShape;
    offShape.Declare(off);
    REQUIRE(off.Compile());
    const std::string offDot = RG::ToDot(off);
    CHECK(offDot.find("split") == std::string::npos);

    RG::RenderGraph on;
    on.SetSplitBarriers(true);
    GapShape shape;
    shape.Declare(on);
    REQUIRE(on.Compile());
    const std::string dot = RG::ToDot(on);
    CHECK(dot.find("// split barriers 2 (BEGIN_ONLY after the previous use, END_ONLY before the next use)") != std::string::npos);
    CHECK(dot.find("p1 -> p2 [style=dotted") != std::string::npos);  // GBuffer: Shadow → Lighting
    CHECK(dot.find("p0 -> p2 [style=dotted") != std::string::npos);  // BackBuffer: GBuffer → Lighting
    CHECK(dot.find("split GBuffer\\nRENDER_TARGET -> PIXEL_SHADER_RESOURCE") != std::string::npos);
    // 사용 간선과 첫머리 배리어 줄은 끔과 같다 (tools/graph-dot-figures.py가 읽는 형식).
    CHECK(dot.find("r1_1 -> p2 [label=\"SrvPixel\"];") != std::string::npos);
}

TEST_CASE("split: Execute without a command list still runs every pass in order")
{
    RG::RenderGraph graph;
    graph.SetSplitBarriers(true);
    std::vector<std::string> calls;
    const ResourceHandle back = graph.ImportTexture("BackBuffer", Fake(0x100), Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
    const ResourceHandle a = graph.CreateTexture("A", Texture());
    const ResourceHandle b = graph.CreateTexture("B", Texture());
    graph.AddPass("A", PassType::Raster).Write(a, Access::RenderTarget).Execute([&](ID3D12GraphicsCommandList*) { calls.push_back("A"); });
    graph.AddPass("B", PassType::Raster).Write(b, Access::RenderTarget).Execute([&](ID3D12GraphicsCommandList*) { calls.push_back("B"); });
    graph.AddPass("C", PassType::Raster).Read(a, Access::SrvPixel).Read(b, Access::SrvPixel).Write(back, Access::RenderTarget)
        .Execute([&](ID3D12GraphicsCommandList*) { calls.push_back("C"); });
    REQUIRE(graph.Compile());
    graph.Execute(nullptr);
    CHECK(calls == std::vector<std::string>{ "A", "B", "C" });
}
