// render graph transient 메모리 (src/RenderGraph/TransientAllocator, 결정 0028, 0029). GPU 없이 돈다: 가짜 백엔드가 크기와
// 정렬을 정하고 리소스 대신 번호를 돌려준다. 배치(수명이 겹치면 메모리가 겹치지 않는다, 정렬), aliasing 배리어와 첫 사용 초기화,
// 비활성화 전이, 캐시 적중과 힙 키우기, Trim, 뷰 조회를 본다.
#include "RenderGraph/RenderGraph.h"
#include "RenderGraph/RenderGraphDot.h"
#include "RenderGraph/TransientAllocator.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace
{
    using RG::Access;
    using RG::BarrierType;
    using RG::PassFlags;
    using RG::PassHandle;
    using RG::PassType;
    using RG::PlacementPolicy;
    using RG::PlacementRequest;
    using RG::ResourceHandle;

    constexpr uint64_t kPage = 64 * 1024;

    // 크기 = 텍셀 × 4바이트 × 밉 합(근사)을 64KiB로 올림, 정렬 64KiB. 리소스는 1부터 늘어나는 가짜 포인터.
    class FakeBackend final : public RG::TransientBackend
    {
    public:
        struct Created
        {
            uint64_t offset = 0;
            D3D12_RESOURCE_DESC desc{};
            D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
            bool hasClear = false;
            std::string name;
        };

        D3D12_RESOURCE_ALLOCATION_INFO GetAllocationInfo(const D3D12_RESOURCE_DESC& desc) override
        {
            ++infoCalls;
            uint64_t bytes = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? desc.Width : desc.Width * desc.Height * 4;
            if (desc.MipLevels > 1)
            {
                bytes = bytes * 4 / 3;
            }
            bytes *= desc.DepthOrArraySize;
            return { RG::AlignUp(bytes, kPage), kPage };
        }

        bool CreateHeap(uint64_t size) override
        {
            CHECK(heapBytes == 0); // 할당기가 먼저 놓는다
            heapBytes = size;
            ++heapCreates;
            return !failHeap;
        }

        void ReleaseHeap() override
        {
            CHECK(heapBytes != 0);
            heapBytes = 0;
            ++heapReleases;
        }

        ID3D12Resource* CreateResource(uint64_t offset, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
            const D3D12_CLEAR_VALUE* clearValue, Access usedAccess, std::string_view name, RG::TransientViews& views) override
        {
            CHECK(heapBytes != 0);
            ++next;
            created.push_back({ offset, desc, state, clearValue != nullptr, std::string(name) });
            views = {};
            views.mipLevels = desc.MipLevels;
            views.arraySize = desc.DepthOrArraySize;
            if (RG::Any(usedAccess & Access::RenderTarget))
            {
                views.rtv = { 0x10000 + next * 0x100 };
                views.rtvStride = 8;
            }
            if (RG::Any(usedAccess & Access::DepthWrite))
            {
                views.dsv = { 0x20000 + next * 0x100 };
                views.dsvStride = 8;
            }
            if (RG::Any(usedAccess & (Access::SrvPixel | Access::SrvNonPixel)))
            {
                views.srv = static_cast<uint32_t>(next * 100);
                views.srvMip = views.srv + 1;
            }
            if (RG::Any(usedAccess & Access::Uav))
            {
                views.uav = static_cast<uint32_t>(next * 100 + 50);
            }
            ++live;
            return reinterpret_cast<ID3D12Resource*>(next);
        }

        void ReleaseResource(ID3D12Resource* resource, const RG::TransientViews&) override
        {
            CHECK(resource != nullptr);
            ++releases;
            --live;
        }

        uint64_t heapBytes = 0;
        uint32_t heapCreates = 0;
        uint32_t heapReleases = 0;
        uint32_t releases = 0;
        int32_t live = 0;
        uint32_t infoCalls = 0;
        uintptr_t next = 0;
        bool failHeap = false;
        std::vector<Created> created;
    };

    RG::TextureDesc Rt(uint32_t width = 256, uint32_t height = 256, uint16_t mips = 1)
    {
        RG::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.mipLevels = mips;
        desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.clear = RG::ClearValue::Color(0.0f, 0.0f, 0.0f, 1.0f);
        return desc;
    }

    void Noop(ID3D12GraphicsCommandList*) {}

    struct Counts
    {
        uint32_t transitions = 0;
        uint32_t aliasing = 0;
        uint32_t uav = 0;
    };

    Counts CountBarriers(std::span<const RG::BarrierRecord> barriers)
    {
        Counts counts;
        for (const RG::BarrierRecord& record : barriers)
        {
            if (record.type == BarrierType::Transition) ++counts.transitions;
            if (record.type == BarrierType::Aliasing) ++counts.aliasing;
            if (record.type == BarrierType::Uav) ++counts.uav;
        }
        return counts;
    }

    // 두 transient가 차례로 사는 그래프: T1 쓰기 → T1 읽어 Out에 → T2 쓰기 → T2 읽어 Out에.
    struct TwoPhase
    {
        ResourceHandle out, t1, t2;
        PassHandle p0, p1, p2, p3;

        void Declare(RG::RenderGraph& graph, uint32_t size = 256)
        {
            RG::TextureDesc outDesc = Rt(size, size);
            outDesc.clear = {};
            out = graph.ImportTexture("Out", reinterpret_cast<ID3D12Resource*>(0xABC0), outDesc,
                RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
            t1 = graph.CreateTexture("T1", Rt(size, size));
            t2 = graph.CreateTexture("T2", Rt(size, size));
            p0 = graph.AddPass("WriteT1", PassType::Raster).Write(t1, Access::RenderTarget).Execute(Noop);
            p1 = graph.AddPass("UseT1", PassType::Raster).Read(t1, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(Noop);
            p2 = graph.AddPass("WriteT2", PassType::Raster).Write(t2, Access::RenderTarget).Execute(Noop);
            p3 = graph.AddPass("UseT2", PassType::Raster).Read(t2, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(Noop);
        }
    };

    // 수명이 겹치는 두 요청은 메모리가 겹치지 않는다.
    void CheckNoConflicts(std::span<const PlacementRequest> requests, std::span<const uint64_t> offsets)
    {
        for (size_t i = 0; i < requests.size(); ++i)
        {
            CHECK(offsets[i] % requests[i].alignment == 0);
            for (size_t j = i + 1; j < requests.size(); ++j)
            {
                if (RG::LifetimesOverlap(requests[i], requests[j]))
                {
                    CHECK_FALSE(RG::MemoryOverlaps(offsets[i], requests[i].size, offsets[j], requests[j].size));
                }
            }
        }
    }
}

TEST_CASE("placement: overlapping lifetimes never share memory, disjoint ones can")
{
    // X [0,0] 2, Y [0,2] 1, Z [1,1] 3 (정렬 1).
    const PlacementRequest requests[] = {
        { 2, 1, 0, 0, true },
        { 1, 1, 0, 2, true },
        { 3, 1, 1, 1, true },
    };
    uint64_t offsets[3] = {};

    const uint64_t sizeDescending = RG::PlaceTransients(requests, PlacementPolicy::SizeDescending, offsets);
    CheckNoConflicts(requests, offsets);
    CHECK(sizeDescending == 4); // Z@0, X@0 (Z와 수명이 겹치지 않음), Y@3
    CHECK(offsets[2] == 0);
    CHECK(offsets[0] == 0);
    CHECK(offsets[1] == 3);

    const uint64_t executionOrder = RG::PlaceTransients(requests, PlacementPolicy::ExecutionOrder, offsets);
    CheckNoConflicts(requests, offsets);
    CHECK(executionOrder == 6); // X@0, Y@2, Z는 Y 뒤 @3

    const uint64_t none = RG::PlaceTransients(requests, PlacementPolicy::NoAliasing, offsets);
    CheckNoConflicts(requests, offsets);
    CHECK(none == 6);
    CHECK(offsets[0] == 0);
    CHECK(offsets[1] == 2);
    CHECK(offsets[2] == 3);
}

TEST_CASE("placement: alignment is respected and a non-aliasable request shares with nothing")
{
    const PlacementRequest requests[] = {
        { 100, 256, 0, 0, true },
        { 10, 1024, 1, 1, true },      // 수명이 겹치지 않으므로 0을 함께 쓸 수 있다
        { 300, 4096, 2, 2, false },    // Export: 누구와도 나누지 않는다
    };
    uint64_t offsets[3] = {};
    const uint64_t heap = RG::PlaceTransients(requests, PlacementPolicy::SizeDescending, offsets);
    CheckNoConflicts(requests, offsets);
    CHECK(offsets[2] == 0);
    CHECK(offsets[0] >= 300);
    CHECK(offsets[1] >= 300);
    CHECK(offsets[1] % 1024 == 0);
    CHECK(heap >= 300 + 100);
}

TEST_CASE("placement: random requests have no conflicts under every policy and aliasing never uses more memory")
{
    uint32_t state = 12345;
    const auto next = [&state]() { state = state * 1664525u + 1013904223u; return state >> 8; };
    for (int round = 0; round < 50; ++round)
    {
        std::vector<PlacementRequest> requests(1 + next() % 24);
        for (PlacementRequest& request : requests)
        {
            const uint32_t first = next() % 16;
            request.size = 1 + next() % 5000;
            request.alignment = 1ull << (next() % 10);
            request.first = first;
            request.last = first + next() % 6;
            request.aliasable = next() % 10 != 0;
        }
        std::vector<uint64_t> offsets(requests.size());
        const uint64_t none = RG::PlaceTransients(requests, PlacementPolicy::NoAliasing, offsets);
        CheckNoConflicts(requests, offsets);
        for (const PlacementPolicy policy : { PlacementPolicy::SizeDescending, PlacementPolicy::ExecutionOrder })
        {
            const uint64_t heap = RG::PlaceTransients(requests, policy, offsets);
            CheckNoConflicts(requests, offsets);
            CHECK(heap <= none);
        }
    }
}

TEST_CASE("desc conversion: flags follow the used access")
{
    RG::ResourceDesc desc;
    desc.texture = Rt();
    CHECK((RG::ToD3D12Desc(desc, Access::RenderTarget | Access::SrvPixel).Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0);
    const D3D12_RESOURCE_DESC depthOnly = RG::ToD3D12Desc(desc, Access::DepthWrite);
    CHECK((depthOnly.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0);
    CHECK((depthOnly.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0);
    const D3D12_RESOURCE_DESC depthRead = RG::ToD3D12Desc(desc, Access::DepthWrite | Access::SrvNonPixel);
    CHECK((depthRead.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0);
    CHECK((RG::ToD3D12Desc(desc, Access::Uav).Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0);
    RG::ResourceDesc buffer;
    buffer.type = RG::ResourceType::Buffer;
    buffer.buffer.size = 1000;
    const D3D12_RESOURCE_DESC bufferDesc = RG::ToD3D12Desc(buffer, Access::CopyDst);
    CHECK(bufferDesc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER);
    CHECK(bufferDesc.Width == 1000);
    CHECK(RG::ShaderResourceFormat(DXGI_FORMAT_D32_FLOAT) == DXGI_FORMAT_R32_FLOAT);
}

TEST_CASE("aliasing: the second transient reuses the first's memory with an aliasing barrier, discard and deactivation")
{
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    TwoPhase shape;
    shape.Declare(graph);
    REQUIRE(graph.Compile(&allocator));

    const RG::ResourceInfo& t1 = graph.Resource(shape.t1);
    const RG::ResourceInfo& t2 = graph.Resource(shape.t2);
    REQUIRE(t1.realized);
    REQUIRE(t2.realized);
    CHECK(t1.memoryOffset == t2.memoryOffset); // 수명이 겹치지 않아 같은 자리
    CHECK(graph.Stats().transients.requiredBytes == t1.memorySize);
    CHECK(graph.Stats().transients.unaliasedBytes == 2 * t1.memorySize);
    CHECK(graph.Stats().transients.aliasedResources == 2);
    CHECK(backend.created.size() == 2);
    CHECK(backend.created[0].state == D3D12_RESOURCE_STATE_RENDER_TARGET); // 첫 사용 상태로 만든다
    CHECK(backend.created[0].hasClear);

    // WriteT1: T1 활성화 (앞 그래프가 없으니 before는 NULL), Discard.
    const auto p0 = graph.PassBarriers(shape.p0);
    REQUIRE(p0.size() == 1);
    CHECK(p0[0].type == BarrierType::Aliasing);
    CHECK(p0[0].resource == shape.t1);
    CHECK_FALSE(p0[0].aliasBefore.IsValid());
    REQUIRE(graph.PassDiscards(shape.p0).size() == 1);
    CHECK(graph.PassDiscards(shape.p0)[0] == shape.t1);

    // UseT1: T1 RT → PSR.
    const auto p1 = graph.PassBarriers(shape.p1);
    REQUIRE(p1.size() == 1);
    CHECK(p1[0].type == BarrierType::Transition);
    CHECK(p1[0].after == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    // WriteT2: T1을 처음 상태(RT)로 돌려놓고, T1 → T2 aliasing, T2 Discard. 순서가 이대로여야 한다.
    const auto p2 = graph.PassBarriers(shape.p2);
    REQUIRE(p2.size() == 2);
    CHECK(p2[0].type == BarrierType::Transition);
    CHECK(p2[0].resource == shape.t1);
    CHECK(p2[0].before == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    CHECK(p2[0].after == D3D12_RESOURCE_STATE_RENDER_TARGET);
    CHECK(p2[1].type == BarrierType::Aliasing);
    CHECK(p2[1].resource == shape.t2);
    CHECK(p2[1].aliasBefore == shape.t1);
    REQUIRE(graph.PassDiscards(shape.p2).size() == 1);
    CHECK(graph.PassDiscards(shape.p2)[0] == shape.t2);
    CHECK(graph.Stats().deactivations == 1);

    // 끝: T2를 처음 상태로. T1은 이미 돌려놓았다. Out은 RT 그대로.
    const auto final = graph.FinalBarriers();
    REQUIRE(final.size() == 1);
    CHECK(final[0].resource == shape.t2);
    CHECK(final[0].after == D3D12_RESOURCE_STATE_RENDER_TARGET);
    CHECK(graph.Lifetime(shape.t1).finalState == D3D12_RESOURCE_STATE_RENDER_TARGET);
    CHECK(graph.Lifetime(shape.t2).finalState == D3D12_RESOURCE_STATE_RENDER_TARGET);
    CHECK(graph.Stats().aliasingBarriers == 2);
    CHECK(graph.Stats().discards == 2);
    CHECK(RG::ToDot(graph).find("heap @") != std::string::npos); // dot에 메모리 배치가 나온다

    graph.Reset();
    allocator.Trim();
    CHECK(backend.live == 0);
    CHECK(backend.heapBytes == 0);
}

TEST_CASE("aliasing: the next frame hits the cache, creates nothing and keeps the same barriers")
{
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    uint32_t firstBarriers = 0;
    for (int frame = 0; frame < 3; ++frame)
    {
        TwoPhase shape;
        shape.Declare(graph);
        REQUIRE(graph.Compile(&allocator));
        const RG::TransientStats& stats = graph.Stats().transients;
        if (frame == 0)
        {
            CHECK(stats.cacheMisses == 2);
            CHECK(stats.placementComputed);
            firstBarriers = graph.Stats().barriers;
        }
        else
        {
            CHECK(stats.cacheHits == 2);
            CHECK(stats.cacheMisses == 0);
            CHECK_FALSE(stats.placementComputed);
            CHECK(graph.Stats().barriers == firstBarriers); // 같은 메모리를 나누므로 매 프레임 활성화한다
            CHECK(graph.Stats().aliasingBarriers == 2);
        }
        graph.Reset();
    }
    CHECK(backend.created.size() == 2);
    CHECK(backend.heapCreates == 1);
    allocator.Trim();
    CHECK(backend.live == 0);
}

TEST_CASE("no aliasing: separate memory, no aliasing barriers after the first frame")
{
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::NoAliasing);
    RG::RenderGraph graph;
    for (int frame = 0; frame < 2; ++frame)
    {
        TwoPhase shape;
        shape.Declare(graph);
        REQUIRE(graph.Compile(&allocator));
        CHECK(graph.Resource(shape.t1).memoryOffset != graph.Resource(shape.t2).memoryOffset);
        CHECK(graph.Stats().transients.aliasedResources == 0);
        CHECK(graph.Stats().transients.requiredBytes == graph.Stats().transients.unaliasedBytes);
        // 첫 프레임은 새로 만든 리소스라 활성화(NULL aliasing + Discard)한다. 그 뒤는 없다.
        CHECK(graph.Stats().aliasingBarriers == (frame == 0 ? 2u : 0u));
        CHECK(graph.Stats().discards == (frame == 0 ? 2u : 0u));
        CHECK(graph.Stats().deactivations == 0);
        graph.Reset();
    }
    allocator.Trim();
}

TEST_CASE("depth-only frame shape: barriers stay at the M4-2 count once the depth is cached")
{
    // Clear(back RT, depth DS) → Mesh(back RT, depth DS). M4-2의 프레임과 같은 모양에 깊이만 transient다.
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    for (int frame = 0; frame < 3; ++frame)
    {
        RG::TextureDesc backDesc = Rt(1920, 1080);
        backDesc.clear = {};
        const ResourceHandle back = graph.ImportTexture("BackBuffer", reinterpret_cast<ID3D12Resource*>(0xB0), backDesc,
            RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        RG::TextureDesc depthDesc;
        depthDesc.width = 1920;
        depthDesc.height = 1080;
        depthDesc.format = DXGI_FORMAT_D32_FLOAT;
        depthDesc.clear = RG::ClearValue::Depth(1.0f);
        const ResourceHandle depth = graph.CreateTexture("Depth", depthDesc);
        graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite).Execute(Noop);
        graph.AddPass("Mesh", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite).Execute(Noop);
        REQUIRE(graph.Compile(&allocator));
        CHECK(graph.Lifetime(depth).initialState == D3D12_RESOURCE_STATE_DEPTH_WRITE);
        CHECK(graph.Dsv(depth).ptr != 0);
        CHECK(graph.Rtv(depth).ptr == 0);
        const Counts counts = CountBarriers(graph.Barriers());
        CHECK(counts.transitions == 2); // back buffer PRESENT ↔ RT
        CHECK(counts.aliasing == (frame == 0 ? 1u : 0u));
        CHECK(graph.Stats().discards == (frame == 0 ? 1u : 0u));
        CHECK(graph.Stats().barrierBatches == 2);
        graph.Reset();
    }
    CHECK(backend.created.size() == 1);
    CHECK((backend.created[0].desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0);
    allocator.Trim();
    CHECK(backend.live == 0);
}

TEST_CASE("heap growth releases the old heap and every cached resource, Trim releases everything")
{
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    TwoPhase smallShape;
    smallShape.Declare(graph, 128);
    REQUIRE(graph.Compile(&allocator));
    const uint64_t smallHeap = backend.heapBytes;
    graph.Reset();

    TwoPhase largeShape;
    largeShape.Declare(graph, 512);
    REQUIRE(graph.Compile(&allocator));
    CHECK(backend.heapBytes > smallHeap);
    CHECK(backend.heapCreates == 2);
    CHECK(backend.heapReleases == 1);
    CHECK(backend.releases == 2); // 작은 그래프의 두 리소스
    CHECK(graph.Stats().transients.heapCreates == 1);
    graph.Reset();

    // 다시 작아지면 힙은 그대로 두고 그 안에 놓는다.
    TwoPhase again;
    again.Declare(graph, 128);
    REQUIRE(graph.Compile(&allocator));
    CHECK(backend.heapCreates == 2);
    CHECK(graph.Stats().transients.requiredBytes < graph.Stats().transients.heapBytes);
    graph.Reset();

    allocator.Trim();
    CHECK(backend.heapBytes == 0);
    CHECK(backend.heapReleases == 2);
    CHECK(backend.live == 0);
    CHECK(allocator.CachedResources() == 0);
}

TEST_CASE("cache: a layout change activates reused resources, unused entries are evicted")
{
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;

    // 프레임 A: T1만.
    const auto declareA = [&graph]()
    {
        const ResourceHandle out = graph.ImportTexture("Out", reinterpret_cast<ID3D12Resource*>(0xC0), Rt(), {});
        const ResourceHandle t1 = graph.CreateTexture("T1", Rt());
        graph.AddPass("W", PassType::Raster).Write(t1, Access::RenderTarget).Execute(Noop);
        graph.AddPass("R", PassType::Raster).Read(t1, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(Noop);
    };
    declareA();
    REQUIRE(graph.Compile(&allocator));
    graph.Reset();
    declareA();
    REQUIRE(graph.Compile(&allocator));
    CHECK(graph.Stats().aliasingBarriers == 0); // 같은 배치, 혼자 쓰는 메모리
    graph.Reset();

    // 프레임 B: T1 앞에 다른 transient가 생겨 배치가 바뀐다. T1의 캐시 항목은 다시 쓰지만 활성화한다.
    {
        const ResourceHandle out = graph.ImportTexture("Out", reinterpret_cast<ID3D12Resource*>(0xC0), Rt(), {});
        const ResourceHandle extra = graph.CreateTexture("Extra", Rt(512, 512));
        const ResourceHandle t1 = graph.CreateTexture("T1", Rt());
        graph.AddPass("X", PassType::Raster).Write(extra, Access::RenderTarget).Execute(Noop);
        graph.AddPass("W", PassType::Raster).Read(extra, Access::SrvPixel).Write(t1, Access::RenderTarget).Execute(Noop);
        graph.AddPass("R", PassType::Raster).Read(t1, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(Noop);
        REQUIRE(graph.Compile(&allocator));
        CHECK(graph.Stats().transients.placementComputed);
        CHECK(graph.Resource(t1).activated);
        graph.Reset();
    }

    // 프레임 A만 오래 그리면 Extra 항목은 놓인다.
    const uint32_t releasesBefore = backend.releases;
    for (uint64_t i = 0; i < RG::TransientAllocator::kEvictAfterAllocates + 2; ++i)
    {
        declareA();
        REQUIRE(graph.Compile(&allocator));
        graph.Reset();
    }
    CHECK(backend.releases > releasesBefore);
    allocator.Trim();
    CHECK(backend.live == 0);
}

TEST_CASE("views: execute lambdas read the transient's descriptors through the graph")
{
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    const ResourceHandle out = graph.ImportTexture("Out", reinterpret_cast<ID3D12Resource*>(0xD0), Rt(), {});
    const ResourceHandle chain = graph.CreateTexture("Chain", Rt(256, 256, 3));
    D3D12_CPU_DESCRIPTOR_HANDLE seenRtv{};
    uint32_t seenUav = RG::kInvalidIndex;
    uint32_t seenSrvMip = RG::kInvalidIndex;
    ID3D12Resource* seenResource = nullptr;
    graph.AddPass("Mip0", PassType::Raster).Write(chain, Access::RenderTarget, RG::SubresourceRange::Mip(0))
        .Execute([&](ID3D12GraphicsCommandList*) { seenRtv = graph.Rtv(chain, 0); seenResource = graph.GetResource(chain); });
    graph.AddPass("Mip1", PassType::Compute).Read(chain, Access::SrvNonPixel, RG::SubresourceRange::Mip(0))
        .Write(chain, Access::Uav, RG::SubresourceRange::Mip(1))
        .Execute([&](ID3D12GraphicsCommandList*) { seenUav = graph.Uav(chain, 1); seenSrvMip = graph.SrvMip(chain, 0); });
    graph.AddPass("Use", PassType::Raster).Read(chain, Access::SrvPixel, RG::SubresourceRange::Mip(1))
        .Write(out, Access::RenderTarget).Execute(Noop);
    REQUIRE(graph.Compile(&allocator));
    graph.Execute(nullptr);
    CHECK(seenRtv.ptr != 0);
    CHECK(seenResource == graph.Resource(chain).external);
    CHECK(seenUav != RG::kInvalidIndex);
    CHECK(seenSrvMip != RG::kInvalidIndex);
    CHECK(graph.Rtv(chain, 3).ptr == 0); // 밉 범위 밖
    CHECK(graph.Uav(out) == RG::kInvalidIndex); // import한 것은 뷰가 없다
    // 밉 2는 아무도 쓰지 않았다. 끝에서 서브리소스 모두 처음 상태(RT)로 돌아간다.
    for (const RG::BarrierRecord& record : graph.FinalBarriers())
    {
        if (record.resource == chain)
        {
            CHECK(record.after == D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
    }
    CHECK(graph.Lifetime(chain).finalState == D3D12_RESOURCE_STATE_RENDER_TARGET);
    graph.Reset();
    allocator.Trim();
}

TEST_CASE("views: texture array transients have one DSV per slice and a whole-array SRV (M5-3)")
{
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    const ResourceHandle out = graph.ImportTexture("Out", reinterpret_cast<ID3D12Resource*>(0xD0), Rt(), {});
    RG::TextureDesc desc;
    desc.width = 1024;
    desc.height = 1024;
    desc.arraySize = 4;
    desc.format = DXGI_FORMAT_D32_FLOAT;
    desc.clear = RG::ClearValue::Depth(1.0f);
    const ResourceHandle shadow = graph.CreateTexture("ShadowMap", desc);
    D3D12_CPU_DESCRIPTOR_HANDLE slices[4]{};
    D3D12_CPU_DESCRIPTOR_HANDLE outside{};
    graph.AddPass("ShadowDepth", PassType::Raster).Write(shadow, Access::DepthWrite)
        .Execute([&](ID3D12GraphicsCommandList*)
        {
            for (uint32_t slice = 0; slice < 4; ++slice)
            {
                slices[slice] = graph.Dsv(shadow, 0, slice);
            }
            outside = graph.Dsv(shadow, 0, 4);
        });
    graph.AddPass("Lighting", PassType::Raster).Read(shadow, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(Noop);
    REQUIRE(graph.Compile(&allocator));
    graph.Execute(nullptr);
    REQUIRE(backend.created.size() == 1);
    CHECK(backend.created[0].desc.DepthOrArraySize == 4);
    for (uint32_t slice = 0; slice < 4; ++slice)
    {
        CHECK(slices[slice].ptr == slices[0].ptr + slice * 8); // 가짜 백엔드 stride 8, 밉 1개
    }
    CHECK(slices[0].ptr != 0);
    CHECK(outside.ptr == 0); // 슬라이스 범위 밖
    CHECK(graph.Srv(shadow) != RG::kInvalidIndex);
    // 쓰기와 읽기가 리소스 전체라 전이는 슬라이스마다 나뉘지 않는다. DEPTH_WRITE → PIXEL_SHADER_RESOURCE는 하나다.
    uint32_t toSrv = 0;
    for (const RG::BarrierRecord& record : graph.Barriers())
    {
        if (record.resource == shadow && record.type == RG::BarrierType::Transition)
        {
            CHECK(record.subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
            toSrv += record.after == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE ? 1u : 0u;
        }
    }
    CHECK(toSrv == 1);
    graph.Reset();
    allocator.Trim();
    CHECK(backend.live == 0);
}

TEST_CASE("exported transient is placed alone, keeps its last state and is not reused next frame")
{
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    for (int frame = 0; frame < 2; ++frame)
    {
        const ResourceHandle a = graph.CreateTexture("A", Rt());
        const ResourceHandle history = graph.CreateTexture("History", Rt());
        graph.Export(history);
        graph.AddPass("A", PassType::Raster).Write(a, Access::RenderTarget).Execute(Noop);
        graph.AddPass("H", PassType::Raster).Read(a, Access::SrvPixel).Write(history, Access::RenderTarget).Execute(Noop);
        graph.AddPass("Read", PassType::Raster, PassFlags::NeverCull).Read(history, Access::SrvPixel).Execute(Noop);
        REQUIRE(graph.Compile(&allocator));
        CHECK_FALSE(RG::MemoryOverlaps(graph.Resource(a).memoryOffset, graph.Resource(a).memorySize,
            graph.Resource(history).memoryOffset, graph.Resource(history).memorySize));
        CHECK(graph.Lifetime(history).finalState == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        CHECK(graph.Resource(history).activated); // 매번 새로 만든다
        graph.Reset();
    }
    CHECK(backend.created.size() == 3); // A 한 번, History 두 번
    CHECK(backend.releases == 1);       // 첫 프레임의 History
    allocator.Trim();
    CHECK(backend.live == 0);
}

TEST_CASE("allocation failure is a compile error")
{
    FakeBackend backend;
    backend.failHeap = true;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    TwoPhase shape;
    shape.Declare(graph);
    CHECK_FALSE(graph.Compile(&allocator));
    CHECK(graph.HasError(RG::ErrorCode::TransientAllocationFailed));
    graph.Reset();
}

TEST_CASE("load graph shape: mip chain with read-merged final state needs one barrier per level plus the last mip")
{
    // 로드 시점 MipGen (M4-3): 텍스처를 import {COPY_DEST, NON_PIXEL|PIXEL_SHADER_RESOURCE}로 넣고 밉 단계마다 패스 하나.
    RG::RenderGraph graph;
    RG::TextureDesc desc;
    desc.width = 16;
    desc.height = 16;
    desc.mipLevels = 5;
    desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    const D3D12_RESOURCE_STATES shaderRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    const ResourceHandle texture = graph.ImportTexture("Texture", reinterpret_cast<ID3D12Resource*>(0xE0), desc,
        { D3D12_RESOURCE_STATE_COPY_DEST, shaderRead });
    for (uint16_t mip = 1; mip < 5; ++mip)
    {
        graph.AddPass("MipGen", PassType::Compute)
            .Read(texture, Access::SrvNonPixel, RG::SubresourceRange::Mip(static_cast<uint16_t>(mip - 1)))
            .Write(texture, Access::Uav, RG::SubresourceRange::Mip(mip))
            .Execute(Noop);
    }
    REQUIRE(graph.Compile());
    const auto first = graph.PassBarriers(graph.ExecutionOrder()[0]);
    REQUIRE(first.size() == 2);
    CHECK(first[0].after == shaderRead); // 밉 0: COPY_DEST → NON_PIXEL|PIXEL (final을 합친 읽기)
    CHECK(first[1].after == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    // 패스마다 2개(원본 밉 → 읽기, 대상 밉 → UAV), 끝에 마지막 밉 하나. 마지막 읽기 run이 final(NON_PIXEL|PIXEL)로 바로 가므로
    // 밉 0~3은 끝 전이가 없다. 수동 경로(밉 수 × 2 = 10)보다 1개 적다.
    CHECK(graph.Stats().barriers == 4 * 2 + 1);
    CHECK(graph.Stats().barrierBatches == 5);
    CHECK(graph.Stats().uavBarriers == 0);
    REQUIRE(graph.FinalBarriers().size() == 1);
    CHECK(graph.FinalBarriers()[0].subresource == 4);
    CHECK(graph.FinalBarriers()[0].after == shaderRead);
}

// --- split barrier와 transient (결정 0036) ------------------------------------------------------------

namespace
{
    // BEGIN을 빼고 END를 보통 전이로 되돌린 실행 순서별 배치 (끔과 비교용).
    std::vector<std::vector<RG::BarrierRecord>> StrippedBatches(const RG::RenderGraph& graph)
    {
        std::vector<std::vector<RG::BarrierRecord>> batches;
        const auto add = [&](std::span<const RG::BarrierRecord> records)
        {
            std::vector<RG::BarrierRecord>& batch = batches.emplace_back();
            for (RG::BarrierRecord record : records)
            {
                if (record.split == RG::BarrierSplit::Begin)
                {
                    continue;
                }
                record.split = RG::BarrierSplit::None;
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

    void CheckSameAsOff(const RG::RenderGraph& on, const RG::RenderGraph& off)
    {
        const auto a = StrippedBatches(on);
        const auto b = StrippedBatches(off);
        REQUIRE(a.size() == b.size());
        for (size_t i = 0; i < a.size(); ++i)
        {
            CAPTURE(i);
            REQUIRE(a[i].size() == b[i].size());
            for (size_t k = 0; k < a[i].size(); ++k)
            {
                CHECK(a[i][k].type == b[i][k].type);
                CHECK(a[i][k].resource == b[i][k].resource);
                CHECK(a[i][k].subresource == b[i][k].subresource);
                CHECK(a[i][k].before == b[i][k].before);
                CHECK(a[i][k].after == b[i][k].after);
                CHECK(a[i][k].aliasBefore == b[i][k].aliasBefore);
            }
        }
        CHECK(on.Stats().barriers == off.Stats().barriers + on.Stats().splitBarriers);
        CHECK(on.Stats().aliasingBarriers == off.Stats().aliasingBarriers);
        CHECK(on.Stats().discards == off.Stats().discards);
        CHECK(on.Stats().uavBarriers == off.Stats().uavBarriers);
        CHECK(on.Stats().deactivations == off.Stats().deactivations);
    }

    // M4 합성 그래프(--graph-synthetic, src/Renderer/SyntheticGraph.cpp)와 같은 선언: 실제 프레임의 Clear, Mesh 뒤에
    // G-buffer 셋 + 깊이, culling되는 Debug, SSAO, Lighting, Bloom 5밉, Tonemap, Output(sink 버퍼, NeverCull). 람다는 없다.
    void DeclareSyntheticFrame(RG::RenderGraph& graph, uint32_t width = 1920, uint32_t height = 1080)
    {
        const auto texture = [](uint32_t w, uint32_t h, DXGI_FORMAT format, uint16_t mips, bool clear)
        {
            RG::TextureDesc desc;
            desc.width = w;
            desc.height = h;
            desc.mipLevels = mips;
            desc.format = format;
            if (clear)
            {
                desc.clear = format == DXGI_FORMAT_D32_FLOAT ? RG::ClearValue::Depth(1.0f) : RG::ClearValue::Color(0.0f, 0.0f, 0.0f, 0.0f);
            }
            return desc;
        };
        const uint32_t hw = width / 2;
        const uint32_t hh = height / 2;
        const ResourceHandle back = graph.ImportTexture("BackBuffer", reinterpret_cast<ID3D12Resource*>(0xB000),
            texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, false), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        const ResourceHandle depth = graph.CreateTexture("Depth", texture(width, height, DXGI_FORMAT_D32_FLOAT, 1, true));
        graph.AddPass("Clear", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite).Execute(Noop);
        graph.AddPass("Mesh", PassType::Raster).Write(back, Access::RenderTarget).Write(depth, Access::DepthWrite).Execute(Noop);

        const ResourceHandle a = graph.CreateTexture("Synth.GBufferA", texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true));
        const ResourceHandle b = graph.CreateTexture("Synth.GBufferB", texture(width, height, DXGI_FORMAT_R10G10B10A2_UNORM, 1, true));
        const ResourceHandle c = graph.CreateTexture("Synth.GBufferC", texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true));
        const ResourceHandle sdepth = graph.CreateTexture("Synth.Depth", texture(width, height, DXGI_FORMAT_D32_FLOAT, 1, true));
        const ResourceHandle ssao = graph.CreateTexture("Synth.SSAO", texture(hw, hh, DXGI_FORMAT_R8_UNORM, 1, false));
        const ResourceHandle hdr = graph.CreateTexture("Synth.HDR", texture(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, false));
        const ResourceHandle bloom = graph.CreateTexture("Synth.Bloom", texture(hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT, 5, false));
        const ResourceHandle ldr = graph.CreateTexture("Synth.LDR", texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, false));
        const ResourceHandle debug = graph.CreateTexture("Synth.Debug", texture(width / 4, height / 4, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true));
        RG::BufferDesc sinkDesc;
        sinkDesc.size = 256;
        const ResourceHandle sink = graph.ImportBuffer("Synth.Sink", reinterpret_cast<ID3D12Resource*>(0xC000), sinkDesc);

        graph.AddPass("Synth.GBuffer", PassType::Raster).Write(a, Access::RenderTarget).Write(b, Access::RenderTarget)
            .Write(c, Access::RenderTarget).Write(sdepth, Access::DepthWrite).Execute(Noop);
        graph.AddPass("Synth.Debug", PassType::Raster).Write(debug, Access::RenderTarget).Execute(Noop);
        graph.AddPass("Synth.SSAO", PassType::Compute).Read(sdepth, Access::SrvNonPixel).Read(b, Access::SrvNonPixel)
            .Write(ssao, Access::Uav).Execute(Noop);
        graph.AddPass("Synth.Lighting", PassType::Compute).Read(a, Access::SrvNonPixel).Read(b, Access::SrvNonPixel)
            .Read(c, Access::SrvNonPixel).Read(ssao, Access::SrvNonPixel).Write(hdr, Access::Uav).Execute(Noop);
        graph.AddPass("Synth.Bloom0", PassType::Compute).Read(hdr, Access::SrvNonPixel)
            .Write(bloom, Access::Uav, RG::SubresourceRange::Mip(0)).Execute(Noop);
        for (uint16_t mip = 1; mip < 5; ++mip)
        {
            graph.AddPass("Synth.BloomDown", PassType::Compute).Read(bloom, Access::SrvNonPixel, RG::SubresourceRange::Mip(static_cast<uint16_t>(mip - 1)))
                .Write(bloom, Access::Uav, RG::SubresourceRange::Mip(mip)).Execute(Noop);
        }
        graph.AddPass("Synth.Tonemap", PassType::Compute).Read(hdr, Access::SrvNonPixel).Read(bloom, Access::SrvNonPixel)
            .Write(ldr, Access::Uav).Execute(Noop);
        graph.AddPass("Synth.Output", PassType::Copy, PassFlags::NeverCull).Read(ldr, Access::CopySrc).Write(sink, Access::CopyDst).Execute(Noop);
    }
}

TEST_CASE("split + aliasing: a deactivation with a gap splits, the aliasing barrier and discard stay where they were")
{
    // T1 쓰기(0) → T1 읽기(1) → Out만 쓰는 패스(2) → T2 쓰기(3, T1 메모리를 넘겨받음) → T2 읽기(4).
    const auto declare = [](RG::RenderGraph& graph, ResourceHandle& t1, ResourceHandle& t2, std::vector<PassHandle>& passes)
    {
        RG::TextureDesc outDesc = Rt();
        outDesc.clear = {};
        const ResourceHandle out = graph.ImportTexture("Out", reinterpret_cast<ID3D12Resource*>(0xABC0), outDesc,
            RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
        t1 = graph.CreateTexture("T1", Rt());
        t2 = graph.CreateTexture("T2", Rt());
        passes.push_back(graph.AddPass("WriteT1", PassType::Raster).Write(t1, Access::RenderTarget).Execute(Noop));
        passes.push_back(graph.AddPass("UseT1", PassType::Raster).Read(t1, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(Noop));
        passes.push_back(graph.AddPass("OutOnly", PassType::Raster).Write(out, Access::RenderTarget).Execute(Noop));
        passes.push_back(graph.AddPass("WriteT2", PassType::Raster).Write(t2, Access::RenderTarget).Execute(Noop));
        passes.push_back(graph.AddPass("UseT2", PassType::Raster).Read(t2, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(Noop));
    };
    FakeBackend offBackend;
    RG::TransientAllocator offAllocator;
    offAllocator.Initialize(offBackend, PlacementPolicy::SizeDescending);
    RG::RenderGraph off;
    ResourceHandle t1, t2;
    std::vector<PassHandle> passes;
    declare(off, t1, t2, passes);
    REQUIRE(off.Compile(&offAllocator));

    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph on;
    on.SetSplitBarriers(true);
    passes.clear();
    declare(on, t1, t2, passes);
    REQUIRE(on.Compile(&allocator));
    REQUIRE(on.Resource(t1).memoryOffset == on.Resource(t2).memoryOffset);
    CHECK(on.Stats().deactivations == 1);

    // T1 PSR → RT(비활성화): 마지막 사용(UseT1, 위치 1) 다음 배치(OutOnly)에서 BEGIN, WriteT2 배치에서 END. 그 뒤에 aliasing 배리어.
    const auto gap = on.PassBarriers(passes[2]);
    REQUIRE(gap.size() == 1);
    CHECK(gap[0].split == RG::BarrierSplit::Begin);
    CHECK(gap[0].resource == t1);
    CHECK(gap[0].after == D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto activate = on.PassBarriers(passes[3]);
    REQUIRE(activate.size() == 2);
    CHECK(activate[0].split == RG::BarrierSplit::End);
    CHECK(activate[0].resource == t1);
    CHECK(activate[1].type == BarrierType::Aliasing);
    CHECK(activate[1].split == RG::BarrierSplit::None);
    CHECK(activate[1].aliasBefore == t1);
    REQUIRE(on.PassDiscards(passes[3]).size() == 1);
    CHECK(on.PassDiscards(passes[3])[0] == t2);
    // 끝의 T2 복귀는 마지막 패스 바로 뒤라 나누지 않는다.
    REQUIRE(on.FinalBarriers().size() == 1);
    CHECK(on.FinalBarriers()[0].split == RG::BarrierSplit::None);
    CHECK(on.Stats().splitBarriers == 1);
    CheckSameAsOff(on, off);
    on.Reset();
    off.Reset();
    allocator.Trim();
    offAllocator.Trim();
}

TEST_CASE("split + transient: the end-of-graph restore of a cached transient splits after its last use")
{
    // T1 쓰기(0) → T1 읽기(1) → Out만 쓰는 패스(2). 끝에서 T1을 처음 상태(RT)로 돌려놓는 전이는 위치 2 배치에서 시작한다.
    FakeBackend backend;
    RG::TransientAllocator allocator;
    allocator.Initialize(backend, PlacementPolicy::SizeDescending);
    RG::RenderGraph graph;
    graph.SetSplitBarriers(true);
    RG::TextureDesc outDesc = Rt();
    outDesc.clear = {};
    const ResourceHandle out = graph.ImportTexture("Out", reinterpret_cast<ID3D12Resource*>(0xABC0), outDesc,
        RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
    const ResourceHandle t1 = graph.CreateTexture("T1", Rt());
    graph.AddPass("WriteT1", PassType::Raster).Write(t1, Access::RenderTarget).Execute(Noop);
    graph.AddPass("UseT1", PassType::Raster).Read(t1, Access::SrvPixel).Write(out, Access::RenderTarget).Execute(Noop);
    const PassHandle last = graph.AddPass("OutOnly", PassType::Raster).Write(out, Access::RenderTarget).Execute(Noop);
    REQUIRE(graph.Compile(&allocator));
    const auto begin = graph.PassBarriers(last);
    REQUIRE(begin.size() == 1);
    CHECK(begin[0].split == RG::BarrierSplit::Begin);
    CHECK(begin[0].resource == t1);
    CHECK(begin[0].before == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    CHECK(begin[0].after == D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto final = graph.FinalBarriers();
    REQUIRE(final.size() == 1);
    CHECK(final[0].split == RG::BarrierSplit::End);
    CHECK(graph.Lifetime(t1).finalState == D3D12_RESOURCE_STATE_RENDER_TARGET);
    graph.Reset();
    allocator.Trim();
}

TEST_CASE("split: the synthetic frame shape keeps every barrier of the off graph, aliasing on and off, cold and cached")
{
    for (const PlacementPolicy policy : { PlacementPolicy::SizeDescending, PlacementPolicy::NoAliasing })
    {
        CAPTURE(RG::PlacementPolicyName(policy));
        FakeBackend offBackend;
        FakeBackend onBackend;
        RG::TransientAllocator offAllocator;
        RG::TransientAllocator onAllocator;
        offAllocator.Initialize(offBackend, policy);
        onAllocator.Initialize(onBackend, policy);
        RG::RenderGraph off;
        RG::RenderGraph on;
        on.SetSplitBarriers(true);
        for (int frame = 0; frame < 3; ++frame)
        {
            CAPTURE(frame);
            DeclareSyntheticFrame(off);
            DeclareSyntheticFrame(on);
            REQUIRE(off.Compile(&offAllocator));
            REQUIRE(on.Compile(&onAllocator));
            CHECK(on.Stats().culledPasses == 1);
            CHECK(on.Stats().splitBarriers > 0);
            CheckSameAsOff(on, off);
            MESSAGE(std::string(RG::PlacementPolicyName(policy)), " frame ", frame, ": off ", off.Stats().barriers, " barriers in ", off.Stats().barrierBatches,
                " calls, on ", on.Stats().barriers, " in ", on.Stats().barrierBatches, " calls (split ", on.Stats().splitBarriers, ")");
            off.Reset();
            on.Reset();
        }
        offAllocator.Trim();
        onAllocator.Trim();
    }
}
