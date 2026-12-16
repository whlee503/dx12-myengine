// render graph의 가속 구조 접근 (M6-2, 결정 0044). GPU 없이 돈다.
// 가속 구조 버퍼는 RAYTRACING_ACCELERATION_STRUCTURE 상태에서 바뀌지 않으므로 전이가 없고, 빌드가 끼는 사용 사이에 UAV 배리어가 있다.
#include "RenderGraph/RenderGraph.h"
#include "RenderGraph/RenderGraphDot.h"

#include <doctest/doctest.h>

#include <span>
#include <string>
#include <vector>

namespace
{
    using RG::Access;
    using RG::ErrorCode;
    using RG::PassFlags;
    using RG::PassHandle;
    using RG::PassType;
    using RG::ResourceHandle;

    using Lines = std::vector<std::string>;

    constexpr RG::ImportState kAsState = RG::ImportState::Keep(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);

    RG::TextureDesc Texture()
    {
        RG::TextureDesc desc;
        desc.width = 64;
        desc.height = 64;
        desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        return desc;
    }

    Lines Describe(const RG::RenderGraph& graph, std::span<const RG::BarrierRecord> barriers)
    {
        Lines lines;
        for (const RG::BarrierRecord& barrier : barriers)
        {
            const std::string name(graph.Resource(barrier.resource).name);
            if (barrier.type == RG::BarrierType::Uav)
            {
                lines.push_back(name + " UAV");
                continue;
            }
            lines.push_back(name + ": " + RG::ResourceStateToString(barrier.before) + " -> " + RG::ResourceStateToString(barrier.after));
        }
        return lines;
    }

    // 지금 프레임의 RT 모양: TLAS 빌드(BLAS 읽기, scratch UAV) → RayQuery로 TLAS를 읽는 패스 → back buffer.
    struct RtFrame
    {
        RG::RenderGraph graph;
        ResourceHandle tlas;
        ResourceHandle blas;
        ResourceHandle scratch;
        ResourceHandle back;
        PassHandle build;
        PassHandle trace;
    };

    void DeclareRtFrame(RtFrame& f, bool withBuild, bool withTrace)
    {
        f.tlas = f.graph.ImportBuffer("TLAS", nullptr, { 1u << 20 }, kAsState);
        f.blas = f.graph.ImportBuffer("BLAS", nullptr, { 8u << 20 }, kAsState);
        // scratch는 DEFAULT 버퍼(COMMON)라 UAV로 암묵 승격하고 리스트 끝에서 decay한다 (배리어 없음, 0027).
        f.scratch = f.graph.ImportBuffer("TLASScratch", nullptr, { 1u << 16 });
        f.back = f.graph.ImportTexture("BackBuffer", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_PRESENT));
        if (withBuild)
        {
            f.build = f.graph.AddPass("TlasBuild", PassType::Compute)
                .Read(f.blas, Access::AccelerationStructureRead)
                .Write(f.scratch, Access::Uav)
                .Write(f.tlas, Access::AccelerationStructureBuild);
        }
        if (withTrace)
        {
            f.trace = f.graph.AddPass("RtView", PassType::Raster)
                .Read(f.tlas, Access::AccelerationStructureRead)
                .Write(f.back, Access::RenderTarget);
        }
    }
}

TEST_CASE("acceleration structure accesses map to the fixed RAYTRACING_ACCELERATION_STRUCTURE state")
{
    CHECK(RG::ToResourceState(Access::AccelerationStructureRead) == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    CHECK(RG::ToResourceState(Access::AccelerationStructureBuild) == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    CHECK(RG::IsReadOnlyAccess(Access::AccelerationStructureRead));
    CHECK(RG::IsSingleWriteAccess(Access::AccelerationStructureBuild));
    CHECK(RG::HasWrite(Access::AccelerationStructureBuild));
    CHECK_FALSE(RG::IsReadOnlyState(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE));
    CHECK(RG::AccessToString(Access::AccelerationStructureRead) == "AccelerationStructureRead");
    CHECK(RG::ResourceStateToString(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) == "RAYTRACING_ACCELERATION_STRUCTURE");
}

TEST_CASE("TLAS build then trace: no transitions, one UAV barrier between the build and the read")
{
    RtFrame f;
    DeclareRtFrame(f, true, true);
    REQUIRE(f.graph.Compile());
    // 빌드는 그래프 안의 첫 사용이라 배리어가 없다 (앞 프레임과는 ExecuteCommandLists 경계). BLAS와 scratch도 같다.
    CHECK(f.graph.PassBarriers(f.build).empty());
    // 읽기 앞에 TLAS UAV 배리어. back buffer는 PRESENT → RENDER_TARGET.
    CHECK(Describe(f.graph, f.graph.PassBarriers(f.trace)) == Lines{ "TLAS UAV", "BackBuffer: COMMON -> RENDER_TARGET" });
    CHECK(Describe(f.graph, f.graph.FinalBarriers()) == Lines{ "BackBuffer: RENDER_TARGET -> COMMON" });
    CHECK(f.graph.Stats().accelerationStructureBarriers == 1);
    CHECK(f.graph.Stats().uavBarriers == 1);
    CHECK(f.graph.Lifetime(f.tlas).finalState == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    CHECK(f.graph.Lifetime(f.blas).finalState == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
}

TEST_CASE("the TLAS build pass is an output even if nothing reads the TLAS")
{
    RtFrame f;
    DeclareRtFrame(f, true, false);
    // 화면 경로 (TLAS를 읽지 않음).
    f.graph.AddPass("Draw", PassType::Raster).Write(f.back, Access::RenderTarget);
    REQUIRE(f.graph.Compile());
    CHECK_FALSE(f.graph.IsCulled(f.build));
    CHECK(f.graph.PassBarriers(f.build).empty());
    CHECK(f.graph.Stats().accelerationStructureBarriers == 0);
}

TEST_CASE("reading a TLAS that this graph does not build needs no barrier")
{
    // 바뀐 것이 없어 빌드를 건너뛴 프레임: 앞 프레임의 TLAS를 그대로 읽는다.
    RtFrame f;
    DeclareRtFrame(f, false, true);
    REQUIRE(f.graph.Compile());
    CHECK(Describe(f.graph, f.graph.PassBarriers(f.trace)) == Lines{ "BackBuffer: COMMON -> RENDER_TARGET" });
    CHECK(f.graph.Stats().accelerationStructureBarriers == 0);
}

TEST_CASE("acceleration structure barriers: RAW once per read run, WAR and WAW before a rebuild")
{
    RG::RenderGraph graph;
    const ResourceHandle tlas = graph.ImportBuffer("TLAS", nullptr, { 4096 }, kAsState);
    const ResourceHandle out = graph.ImportTexture("Out", nullptr, Texture(), RG::ImportState::Keep(D3D12_RESOURCE_STATE_RENDER_TARGET));
    const PassHandle build = graph.AddPass("Build", PassType::Compute).Write(tlas, Access::AccelerationStructureBuild);
    const PassHandle readA = graph.AddPass("ReadA", PassType::Compute).Read(tlas, Access::AccelerationStructureRead).Write(out, Access::RenderTarget);
    const PassHandle readB = graph.AddPass("ReadB", PassType::Compute).Read(tlas, Access::AccelerationStructureRead).Write(out, Access::RenderTarget);
    const PassHandle update = graph.AddPass("Update", PassType::Compute).Write(tlas, Access::AccelerationStructureBuild);
    const PassHandle update2 = graph.AddPass("Update2", PassType::Compute).Write(tlas, Access::AccelerationStructureBuild);
    const PassHandle readC = graph.AddPass("ReadC", PassType::Compute).Read(tlas, Access::AccelerationStructureRead).Write(out, Access::RenderTarget);
    REQUIRE(graph.Compile());
    CHECK(graph.PassBarriers(build).empty());
    CHECK(Describe(graph, graph.PassBarriers(readA)) == Lines{ "TLAS UAV" });   // RAW
    CHECK(graph.PassBarriers(readB).empty());                                  // 읽기끼리
    CHECK(Describe(graph, graph.PassBarriers(update)) == Lines{ "TLAS UAV" });  // WAR
    CHECK(Describe(graph, graph.PassBarriers(update2)) == Lines{ "TLAS UAV" }); // WAW
    CHECK(Describe(graph, graph.PassBarriers(readC)) == Lines{ "TLAS UAV" });   // RAW
    CHECK(graph.FinalBarriers().empty());
    CHECK(graph.Stats().accelerationStructureBarriers == 4);
}

TEST_CASE("acceleration structure barriers do not split")
{
    RtFrame f;
    f.graph.SetSplitBarriers(true);
    DeclareRtFrame(f, true, false);
    f.graph.AddPass("Between", PassType::Raster).Write(f.back, Access::RenderTarget);
    const PassHandle trace = f.graph.AddPass("RtView", PassType::Raster)
        .Read(f.tlas, Access::AccelerationStructureRead)
        .Write(f.back, Access::RenderTarget);
    REQUIRE(f.graph.Compile());
    for (const RG::BarrierRecord& barrier : f.graph.PassBarriers(trace))
    {
        CHECK(barrier.split == RG::BarrierSplit::None);
    }
    CHECK(Describe(f.graph, f.graph.PassBarriers(trace)) == Lines{ "TLAS UAV" });
    CHECK(f.graph.Stats().splitBarriers == 1); // back buffer의 PRESENT → RENDER_TARGET만 (첫 배치에서 시작)
}

TEST_CASE("invalid acceleration structure declarations are rejected")
{
    SUBCASE("combined with another access")
    {
        RG::RenderGraph graph;
        const ResourceHandle tlas = graph.ImportBuffer("TLAS", nullptr, { 4096 }, kAsState);
        graph.AddPass("Bad", PassType::Compute).Read(tlas, Access::AccelerationStructureRead | Access::SrvNonPixel);
        CHECK_FALSE(graph.Compile());
        CHECK(graph.HasError(ErrorCode::InvalidAccelerationStructureUsage));
    }
    SUBCASE("transient buffer")
    {
        RG::RenderGraph graph;
        const ResourceHandle buffer = graph.CreateBuffer("TransientAS", { 4096 });
        graph.AddPass("Bad", PassType::Compute).Write(buffer, Access::AccelerationStructureBuild);
        CHECK_FALSE(graph.Compile());
        CHECK(graph.HasError(ErrorCode::InvalidAccelerationStructureUsage));
    }
    SUBCASE("texture")
    {
        RG::RenderGraph graph;
        const ResourceHandle texture = graph.ImportTexture("Tex", nullptr, Texture(), kAsState);
        graph.AddPass("Bad", PassType::Compute).Read(texture, Access::AccelerationStructureRead);
        CHECK_FALSE(graph.Compile());
        CHECK(graph.HasError(ErrorCode::InvalidAccelerationStructureUsage));
    }
    SUBCASE("import state other than Keep(RAYTRACING_ACCELERATION_STRUCTURE)")
    {
        RG::RenderGraph graph;
        const ResourceHandle buffer = graph.ImportBuffer("Common", nullptr, { 4096 });
        graph.AddPass("Bad", PassType::Compute, PassFlags::NeverCull).Read(buffer, Access::AccelerationStructureRead);
        CHECK_FALSE(graph.Compile());
        CHECK(graph.HasError(ErrorCode::InvalidAccelerationStructureUsage));
    }
    SUBCASE("acceleration structure buffer used with another access")
    {
        RG::RenderGraph graph;
        const ResourceHandle tlas = graph.ImportBuffer("TLAS", nullptr, { 4096 }, kAsState);
        graph.AddPass("Bad", PassType::Compute, PassFlags::NeverCull).Read(tlas, Access::SrvNonPixel);
        CHECK_FALSE(graph.Compile());
        CHECK(graph.HasError(ErrorCode::InvalidAccelerationStructureUsage));
    }
}

TEST_CASE("dot output shows acceleration structure accesses")
{
    RtFrame f;
    DeclareRtFrame(f, true, true);
    REQUIRE(f.graph.Compile());
    const std::string dot = RG::ToDot(f.graph);
    CHECK(dot.find("AccelerationStructureBuild") != std::string::npos);
    CHECK(dot.find("AccelerationStructureRead") != std::string::npos);
    CHECK(dot.find("TlasBuild") != std::string::npos);
}
