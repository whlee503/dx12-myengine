// 가속 구조 계획 (M6-1, 결정 0042). src/Renderer/RayTracingPlan.*: BLAS 단위 매핑, hit 조회 표, scratch 배치, 크기 정렬.
// GPU 없이 돈다. GPU 빌드(RayTracingGeometry)는 실행 검사(--rt-blas on, debug layer)로 본다.
#include "Renderer/RayTracingPlan.h"

#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <vector>

namespace
{
    using namespace RayTracing;

    PrimitiveInput Prim(uint32_t firstIndex, uint32_t indexCount, uint32_t baseVertex, uint32_t material, bool alpha = false,
        bool doubleSided = false)
    {
        PrimitiveInput p;
        p.firstIndex = firstIndex;
        p.indexCount = indexCount;
        p.baseVertex = baseVertex;
        p.vertexCount = 4;
        p.materialIndex = material;
        p.alphaTested = alpha;
        p.doubleSided = doubleSided;
        return p;
    }

    // 메시 0: primitive 0, 1 (1은 알파 테스트). 메시 1: primitive 2 (양면). 메시 2: 아무 오브젝트도 쓰지 않음 (primitive 3).
    struct Fixture
    {
        std::vector<PrimitiveInput> primitives{ Prim(0, 6, 0, 0), Prim(6, 3, 4, 1, true), Prim(9, 12, 8, 2, false, true), Prim(21, 3, 12, 0) };
        std::vector<MeshInput> meshes{ { 0, 2 }, { 2, 1 }, { 3, 1 } };
        // 오브젝트 0, 2가 메시 0을 나눠 쓰고 오브젝트 1이 메시 1.
        std::vector<uint32_t> objectMeshes{ 0, 1, 0 };
    };
}

TEST_CASE("AlignUp rounds up to the acceleration structure alignment")
{
    CHECK(AlignUp(0, kAccelerationStructureAlignment) == 0);
    CHECK(AlignUp(1, kAccelerationStructureAlignment) == 256);
    CHECK(AlignUp(256, kAccelerationStructureAlignment) == 256);
    CHECK(AlignUp(257, kAccelerationStructureAlignment) == 512);
}

TEST_CASE("Mesh granularity: one BLAS per used mesh, primitives become geometries")
{
    const Fixture f;
    const ScenePlan plan = PlanScene(f.primitives, f.meshes, f.objectMeshes, BlasGranularity::Mesh);
    REQUIRE(plan.blases.size() == 2); // 메시 2는 쓰는 오브젝트가 없다
    CHECK(plan.blases[0].firstGeometry == 0);
    CHECK(plan.blases[0].geometryCount == 2);
    CHECK(plan.blases[0].mesh == 0);
    CHECK(plan.blases[1].firstGeometry == 2);
    CHECK(plan.blases[1].geometryCount == 1);
    CHECK(plan.blases[1].mesh == 1);

    REQUIRE(plan.geometries.size() == 3);
    CHECK(plan.geometryPrimitive == std::vector<uint32_t>{ 0, 1, 2 });
    // 표의 한 칸이 hit에서 필요한 값을 그대로 갖는다.
    CHECK(plan.geometries[1].firstIndex == 6);
    CHECK(plan.geometries[1].baseVertex == 4);
    CHECK(plan.geometries[1].materialIndex == 1);
    CHECK(plan.geometries[1].flags == kGeometryFlagAlphaTested);
    CHECK(plan.geometries[2].flags == kGeometryFlagDoubleSided);
    CHECK(plan.geometries[0].flags == 0);

    // 오브젝트마다 인스턴스 하나. 같은 메시는 같은 BLAS, InstanceID = 그 BLAS의 첫 geometry.
    REQUIRE(plan.instances.size() == 3);
    CHECK(plan.instances[0].objectIndex == 0);
    CHECK(plan.instances[0].blas == 0);
    CHECK(plan.instances[0].instanceId == 0);
    CHECK(plan.instances[1].objectIndex == 1);
    CHECK(plan.instances[1].blas == 1);
    CHECK(plan.instances[1].instanceId == 2);
    CHECK(plan.instances[2].objectIndex == 2);
    CHECK(plan.instances[2].blas == 0);
}

TEST_CASE("Draw granularity: one BLAS per primitive, one instance per object primitive")
{
    const Fixture f;
    const ScenePlan plan = PlanScene(f.primitives, f.meshes, f.objectMeshes, BlasGranularity::Draw);
    REQUIRE(plan.blases.size() == 3);
    for (uint32_t b = 0; b < plan.blases.size(); ++b)
    {
        CHECK(plan.blases[b].geometryCount == 1);
        CHECK(plan.blases[b].firstGeometry == b);
    }
    // 오브젝트 0: primitive 0, 1. 오브젝트 1: primitive 2. 오브젝트 2: primitive 0, 1 (BLAS 공유).
    REQUIRE(plan.instances.size() == 5);
    CHECK(plan.instances[0].blas == 0);
    CHECK(plan.instances[1].blas == 1);
    CHECK(plan.instances[2].blas == 2);
    CHECK(plan.instances[2].objectIndex == 1);
    CHECK(plan.instances[3].blas == 0);
    CHECK(plan.instances[3].objectIndex == 2);
    CHECK(plan.instances[4].blas == 1);
    for (const InstancePlan& instance : plan.instances)
    {
        CHECK(instance.instanceId == plan.blases[instance.blas].firstGeometry);
    }
}

TEST_CASE("Both granularities resolve every geometry to the same record")
{
    // 같은 오브젝트·primitive가 단위와 상관없이 같은 표 값으로 조회된다 (InstanceID + GeometryIndex).
    const Fixture f;
    for (const BlasGranularity granularity : { BlasGranularity::Mesh, BlasGranularity::Draw })
    {
        const ScenePlan plan = PlanScene(f.primitives, f.meshes, f.objectMeshes, granularity);
        std::vector<uint32_t> firstIndices;
        for (const InstancePlan& instance : plan.instances)
        {
            if (instance.objectIndex != 0)
            {
                continue;
            }
            const BlasPlan& blas = plan.blases[instance.blas];
            for (uint32_t g = 0; g < blas.geometryCount; ++g)
            {
                firstIndices.push_back(plan.geometries[instance.instanceId + g].firstIndex);
            }
        }
        CHECK(firstIndices == std::vector<uint32_t>{ 0, 6 });
    }
}

TEST_CASE("Primitives without indices are skipped and empty meshes get no BLAS")
{
    std::vector<PrimitiveInput> primitives{ Prim(0, 0, 0, 0), Prim(0, 3, 0, 0) };
    std::vector<MeshInput> meshes{ { 0, 1 }, { 0, 2 } };
    const ScenePlan plan = PlanScene(primitives, meshes, { 0, 1 }, BlasGranularity::Mesh);
    REQUIRE(plan.blases.size() == 1);
    CHECK(plan.blases[0].mesh == 1);
    CHECK(plan.blases[0].geometryCount == 1);
    REQUIRE(plan.instances.size() == 1);
    CHECK(plan.instances[0].objectIndex == 1);

    const ScenePlan empty = PlanScene({}, {}, {}, BlasGranularity::Mesh);
    CHECK(empty.blases.empty());
    CHECK(empty.instances.empty());
}

TEST_CASE("Scratch plan with no budget puts every build in one batch")
{
    const ScratchPlan plan = PlanScratch({ 1000, 300, 5000 }, 0);
    REQUIRE(plan.batches.size() == 1);
    CHECK(plan.batches[0].firstBuild == 0);
    CHECK(plan.batches[0].buildCount == 3);
    // 1000 → 1024, 300 → 512, 5000 → 5120
    CHECK(plan.offsets == std::vector<uint64_t>{ 0, 1024, 1536 });
    CHECK(plan.bufferBytes == 1024 + 512 + 5120);
    CHECK(plan.totalBytes == plan.bufferBytes);
    CHECK(plan.largestBytes == 5120);
    for (const uint64_t offset : plan.offsets)
    {
        CHECK(offset % kAccelerationStructureAlignment == 0);
    }
}

TEST_CASE("Scratch plan with a tiny budget reuses the largest scratch per build")
{
    const ScratchPlan plan = PlanScratch({ 1000, 300, 5000 }, 1);
    REQUIRE(plan.batches.size() == 3);
    CHECK(plan.offsets == std::vector<uint64_t>{ 0, 0, 0 });
    CHECK(plan.bufferBytes == 5120);
    CHECK(plan.totalBytes == 1024 + 512 + 5120);
}

TEST_CASE("Scratch plan with a budget groups builds in order")
{
    // 한도 2048: [1024, 512] (1536), [5120] (혼자, 한도보다 큼), [1024, 1024] (2048)
    const ScratchPlan plan = PlanScratch({ 1000, 300, 5000, 1024, 1000 }, 2048);
    REQUIRE(plan.batches.size() == 3);
    CHECK(plan.batches[0].firstBuild == 0);
    CHECK(plan.batches[0].buildCount == 2);
    CHECK(plan.batches[0].bytes == 1536);
    CHECK(plan.batches[1].firstBuild == 2);
    CHECK(plan.batches[1].buildCount == 1);
    CHECK(plan.batches[2].firstBuild == 3);
    CHECK(plan.batches[2].buildCount == 2);
    CHECK(plan.batches[2].bytes == 2048);
    CHECK(plan.offsets == std::vector<uint64_t>{ 0, 1024, 0, 0, 1024 });
    CHECK(plan.bufferBytes == 5120);

    // 묶음 안의 구간이 겹치지 않는다.
    for (const ScratchBatch& batch : plan.batches)
    {
        uint64_t end = 0;
        for (uint32_t i = batch.firstBuild; i < batch.firstBuild + batch.buildCount; ++i)
        {
            CHECK(plan.offsets[i] >= end);
            end = plan.offsets[i] + 1;
        }
    }
}

TEST_CASE("Scratch plan of zero builds is empty")
{
    const ScratchPlan plan = PlanScratch({}, 0);
    CHECK(plan.batches.empty());
    CHECK(plan.bufferBytes == 0);
}

TEST_CASE("PackBuffers aligns every offset and the total")
{
    const PackedLayout layout = PackBuffers({ 100, 256, 300 });
    CHECK(layout.offsets == std::vector<uint64_t>{ 0, 256, 512 });
    CHECK(layout.totalBytes == 1024);
}

TEST_CASE("BLAS granularity names round-trip")
{
    for (const BlasGranularity granularity : { BlasGranularity::Mesh, BlasGranularity::Draw })
    {
        BlasGranularity parsed{};
        const std::string name = BlasGranularityName(granularity);
        const std::wstring wide(name.begin(), name.end());
        REQUIRE(ParseBlasGranularity(wide, parsed));
        CHECK(parsed == granularity);
    }
    BlasGranularity unused{};
    CHECK_FALSE(ParseBlasGranularity(L"scene", unused));
}

// --- TLAS (M6-2, 결정 0043) ---------------------------------------------------------------

namespace
{
    TlasFrameInput Frame(uint32_t count, uint64_t version, bool moved)
    {
        TlasFrameInput input;
        input.instanceCount = count;
        input.structureVersion = version;
        input.transformsChanged = moved;
        return input;
    }

    // 프레임 입력 목록을 차례로 넣어 고른 동작을 이름으로 돌려준다.
    std::vector<std::string> Run(TlasUpdateMode mode, uint32_t rebuildInterval, const std::vector<TlasFrameInput>& frames)
    {
        TlasState state;
        std::vector<std::string> actions;
        for (const TlasFrameInput& frame : frames)
        {
            const TlasAction action = ChooseTlasAction(mode, rebuildInterval, state, frame);
            ApplyTlasAction(state, action, mode, frame);
            actions.push_back(TlasActionName(action));
        }
        return actions;
    }

    using Actions = std::vector<std::string>;
}

TEST_CASE("TLAS auto mode: build once, skip while nothing moves, refit when transforms change")
{
    const Actions actions = Run(TlasUpdateMode::Auto, 0,
        { Frame(3, 1, true), Frame(3, 1, false), Frame(3, 1, false), Frame(3, 1, true), Frame(3, 1, true), Frame(3, 1, false) });
    CHECK(actions == Actions{ "build", "skip", "skip", "update", "update", "skip" });
}

TEST_CASE("TLAS auto mode rebuilds after rebuildInterval refits in a row")
{
    const Actions actions = Run(TlasUpdateMode::Auto, 2,
        { Frame(3, 1, false), Frame(3, 1, true), Frame(3, 1, true), Frame(3, 1, true), Frame(3, 1, true), Frame(3, 1, true) });
    CHECK(actions == Actions{ "build", "update", "update", "build", "update", "update" });
}

TEST_CASE("TLAS: a change of instance count or structure always rebuilds")
{
    for (const TlasUpdateMode mode : { TlasUpdateMode::Auto, TlasUpdateMode::Refit, TlasUpdateMode::Rebuild })
    {
        CAPTURE(TlasUpdateModeName(mode));
        const Actions actions = Run(mode, 0, { Frame(3, 1, false), Frame(4, 1, false), Frame(4, 2, false), Frame(0, 3, false) });
        CHECK(actions == Actions{ "build", "build", "build", "build" });
    }
}

TEST_CASE("TLAS rebuild and refit modes ignore whether anything moved")
{
    CHECK(Run(TlasUpdateMode::Rebuild, 0, { Frame(3, 1, false), Frame(3, 1, false), Frame(3, 1, true) })
        == Actions{ "build", "build", "build" });
    CHECK(Run(TlasUpdateMode::Refit, 0, { Frame(3, 1, false), Frame(3, 1, false), Frame(3, 1, true) })
        == Actions{ "build", "update", "update" });
}

TEST_CASE("TLAS: no instances and nothing built means skip, and switching modes changes the build flags")
{
    CHECK(Run(TlasUpdateMode::Auto, 0, { Frame(0, 1, true), Frame(0, 1, true), Frame(2, 1, false) })
        == Actions{ "skip", "skip", "build" });

    TlasState state;
    const TlasFrameInput frame = Frame(5, 1, true);
    ApplyTlasAction(state, ChooseTlasAction(TlasUpdateMode::Rebuild, 0, state, frame), TlasUpdateMode::Rebuild, frame);
    CHECK_FALSE(state.allowUpdate);
    // Rebuild로 만든 TLAS(ALLOW_UPDATE 없음)는 refit할 수 없다. Auto로 바꾸면 한 번 다시 빌드한다.
    CHECK(ChooseTlasAction(TlasUpdateMode::Auto, 0, state, frame) == TlasAction::Build);
    ApplyTlasAction(state, TlasAction::Build, TlasUpdateMode::Auto, frame);
    CHECK(state.allowUpdate);
    CHECK(ChooseTlasAction(TlasUpdateMode::Auto, 0, state, frame) == TlasAction::Update);
}

TEST_CASE("instance transform is the transposed row-vector matrix plus the offset")
{
    // 행 벡터 규약: 행 0..2가 축, 행 3이 평행 이동 (결정 0005).
    const float m[4][4] = {
        { 1.0f, 2.0f, 3.0f, 0.0f },
        { 4.0f, 5.0f, 6.0f, 0.0f },
        { 7.0f, 8.0f, 9.0f, 0.0f },
        { 10.0f, 11.0f, 12.0f, 1.0f },
    };
    const float offset[3] = { 100.0f, 200.0f, 300.0f };
    float out[3][4] = {};
    ToInstanceTransform(m, offset, out);
    // 열 벡터 3x4: 열 c가 엔진 행 c.
    CHECK(out[0][0] == 1.0f);
    CHECK(out[1][0] == 2.0f);
    CHECK(out[2][0] == 3.0f);
    CHECK(out[0][1] == 4.0f);
    CHECK(out[0][2] == 7.0f);
    CHECK(out[2][2] == 9.0f);
    CHECK(out[0][3] == 110.0f);
    CHECK(out[1][3] == 211.0f);
    CHECK(out[2][3] == 312.0f);

    // 점 p의 변환이 행 벡터 곱과 같다: p * M == T * [p, 1].
    const float p[3] = { 0.5f, -1.0f, 2.0f };
    const float zero[3] = {};
    ToInstanceTransform(m, zero, out);
    for (int axis = 0; axis < 3; ++axis)
    {
        const float rowVector = p[0] * m[0][axis] + p[1] * m[1][axis] + p[2] * m[2][axis] + m[3][axis];
        const float columnVector = out[axis][0] * p[0] + out[axis][1] * p[1] + out[axis][2] * p[2] + out[axis][3];
        CHECK(rowVector == doctest::Approx(columnVector));
    }
}

TEST_CASE("test copies sit on a square XZ grid starting at the original place")
{
    float o[3] = {};
    TestCopyOffset(0, 10, 50.0f, o);
    CHECK((o[0] == 0.0f && o[1] == 0.0f && o[2] == 0.0f));
    TestCopyOffset(3, 10, 50.0f, o); // 한 변 4
    CHECK((o[0] == 150.0f && o[2] == 0.0f));
    TestCopyOffset(4, 10, 50.0f, o);
    CHECK((o[0] == 0.0f && o[2] == 50.0f));
    TestCopyOffset(8, 9, 10.0f, o); // 한 변 3
    CHECK((o[0] == 20.0f && o[2] == 20.0f));
}

TEST_CASE("test motion depends only on the instance and the frame number")
{
    float a[3] = {};
    float b[3] = {};
    TestMotionOffset(7, 33, 0.5f, a);
    TestMotionOffset(7, 33, 0.5f, b);
    CHECK((a[0] == b[0] && a[1] == b[1] && a[2] == b[2]));
    CHECK(a[1] == 0.0f);
    CHECK(std::sqrt(a[0] * a[0] + a[2] * a[2]) == doctest::Approx(0.5f));
    TestMotionOffset(7, 34, 0.5f, b);
    CHECK((a[0] != b[0] || a[2] != b[2]));
    TestMotionOffset(7, 33 + 120, 0.5f, b); // 한 바퀴 120프레임
    CHECK(a[0] == doctest::Approx(b[0]));
    TestMotionOffset(7, 33, 0.0f, b);
    CHECK((b[0] == 0.0f && b[2] == 0.0f));
}

TEST_CASE("TLAS capacity grows in powers of two from 64")
{
    CHECK(TlasCapacityFor(0) == 64);
    CHECK(TlasCapacityFor(1) == 64);
    CHECK(TlasCapacityFor(64) == 64);
    CHECK(TlasCapacityFor(65) == 128);
    CHECK(TlasCapacityFor(103) == 128);
    CHECK(TlasCapacityFor(10000) == 16384);
}

TEST_CASE("TLAS update mode names round trip")
{
    for (const TlasUpdateMode mode : { TlasUpdateMode::Auto, TlasUpdateMode::Rebuild, TlasUpdateMode::Refit })
    {
        const std::string name = TlasUpdateModeName(mode);
        const std::wstring wide(name.begin(), name.end());
        TlasUpdateMode parsed{};
        CHECK(ParseTlasUpdateMode(wide, parsed));
        CHECK(parsed == mode);
    }
    TlasUpdateMode unused{};
    CHECK_FALSE(ParseTlasUpdateMode(L"never", unused));
}

// --- 동적 인스턴스 (M9-5, 결정 0064, 0065) ---

TEST_CASE("dynamic instance ids set bit 23 and keep the dynamic array index below it")
{
    CHECK(DynamicInstanceId(0) == (1u << 23));
    CHECK(DynamicInstanceId(5) == ((1u << 23) | 5u));
    CHECK(IsDynamicInstanceId(DynamicInstanceId(0)));
    CHECK(IsDynamicInstanceId(DynamicInstanceId(kMaxDynamicInstances - 1)));
    CHECK((DynamicInstanceId(kMaxDynamicInstances - 1) & ~kDynamicInstanceIdBit) == kMaxDynamicInstances - 1);
    // InstanceID는 24비트다: 가장 큰 동적 번호도 24비트 안에 든다.
    CHECK(DynamicInstanceId(kMaxDynamicInstances - 1) < (1u << 24));
    // 씬 인스턴스의 InstanceID(= 표 번호)는 비트 23을 쓰지 않는다.
    CHECK_FALSE(IsDynamicInstanceId(0));
    CHECK_FALSE(IsDynamicInstanceId(kDynamicInstanceIdBit - 1));
}

TEST_CASE("hidden (degenerate) dynamic proxies get mask 0, others 0xFF")
{
    const float identity[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 3, 4, 5, 1 } };
    CHECK_FALSE(IsDegenerateTransform(identity));
    CHECK(DynamicInstanceMask(identity) == kInstanceMaskVisible);

    // 모은 아이템: 크기 1e-4로 줄인 상자 (결정 0061).
    const float hidden[4][4] = { { 1e-4f, 0, 0, 0 }, { 0, 1e-4f, 0, 0 }, { 0, 0, 1e-4f, 0 }, { 3, 4, 5, 1 } };
    CHECK(IsDegenerateTransform(hidden));
    CHECK(DynamicInstanceMask(hidden) == kInstanceMaskHidden);

    // 축 하나만 납작해도 크기가 없다. 회전한 축은 길이로 본다.
    const float flat[4][4] = { { 0.6f, 0, 0, 0 }, { 0, 0.0005f, 0, 0 }, { 0, 0, 0.6f, 0 }, { 0, 0, 0, 1 } };
    CHECK(IsDegenerateTransform(flat));
    // 45도 돈 축: 성분은 문턱보다 작아도 길이(0.00099 m)로 본다.
    const float rotatedSmall[4][4] = { { 0.0007f, 0.0007f, 0, 0 }, { -0.7f, 0.7f, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    CHECK(IsDegenerateTransform(rotatedSmall));
    CHECK_FALSE(IsDegenerateTransform(rotatedSmall, 0.0009f));
    const float rotated[4][4] = { { 0.0008f, 0.0008f, 0, 0 }, { -0.7f, 0.7f, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    CHECK_FALSE(IsDegenerateTransform(rotated)); // 첫 축 길이 0.00113 m
    // 레벨 상자처럼 얇지만 크기가 있는 것 (울타리 두께 5 cm)은 보인다.
    const float fence[4][4] = { { 2.0f, 0, 0, 0 }, { 0, 0.5f, 0, 0 }, { 0, 0, 0.05f, 0 }, { 0, 0, 0, 1 } };
    CHECK(DynamicInstanceMask(fence) == kInstanceMaskVisible);
    // NaN은 크기 없음으로 본다.
    const float nan = std::nanf("");
    const float broken[4][4] = { { nan, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    CHECK(IsDegenerateTransform(broken));
}

// --- 스킨드 동적 인스턴스와 변형하는 BLAS (M10-3, 결정 0074, 0075) ---

TEST_CASE("skinned proxies take the dynamic indices after the cubes")
{
    CHECK(SkinnedDynamicIndex(0, 0) == 0);
    CHECK(SkinnedDynamicIndex(16, 0) == 16);
    CHECK(SkinnedDynamicIndex(16, 3) == 19);
    CHECK(DynamicInstanceId(SkinnedDynamicIndex(16, 3)) == ((1u << 23) | 19u));
    CHECK(sizeof(DynamicInstanceRecord) == 32);
}

TEST_CASE("deforming BLAS update names round-trip")
{
    for (const DeformingBlasUpdate mode : { DeformingBlasUpdate::Auto, DeformingBlasUpdate::Rebuild, DeformingBlasUpdate::Refit })
    {
        const std::string name = DeformingBlasUpdateName(mode);
        const std::wstring wide(name.begin(), name.end());
        DeformingBlasUpdate parsed = DeformingBlasUpdate::Auto;
        CHECK(ParseDeformingBlasUpdate(wide, parsed));
        CHECK(parsed == mode);
    }
    DeformingBlasUpdate unchanged = DeformingBlasUpdate::Refit;
    CHECK_FALSE(ParseDeformingBlasUpdate(L"sometimes", unchanged));
    CHECK(unchanged == DeformingBlasUpdate::Refit);
    for (const BlasBuildPreference preference : { BlasBuildPreference::FastTrace, BlasBuildPreference::FastBuild })
    {
        const std::string name = BlasBuildPreferenceName(preference);
        const std::wstring wide(name.begin(), name.end());
        BlasBuildPreference parsed = BlasBuildPreference::FastTrace;
        CHECK(ParseBlasBuildPreference(wide, parsed));
        CHECK(parsed == preference);
    }
    CHECK(DeformingBlasAllowsUpdate(DeformingBlasUpdate::Auto));
    CHECK(DeformingBlasAllowsUpdate(DeformingBlasUpdate::Refit));
    CHECK_FALSE(DeformingBlasAllowsUpdate(DeformingBlasUpdate::Rebuild));
}

namespace
{
    // pose 번호 열을 차례로 넣고 고른 동작을 돌려준다.
    std::vector<TlasAction> RunDeforming(DeformingBlasUpdate mode, uint32_t interval, std::initializer_list<uint64_t> poses)
    {
        DeformingBlasState state;
        std::vector<TlasAction> actions;
        for (const uint64_t pose : poses)
        {
            const TlasAction action = ChooseDeformingBlasAction(mode, interval, state, pose);
            ApplyDeformingBlasAction(state, action, mode, pose);
            actions.push_back(action);
        }
        return actions;
    }
}

TEST_CASE("deforming BLAS builds first, skips an unchanged pose and refits a changed one")
{
    using enum TlasAction;
    CHECK(RunDeforming(DeformingBlasUpdate::Auto, 0, { 1, 1, 2, 3, 3, 4 }) == std::vector<TlasAction>{ Build, Skip, Update, Update, Skip, Update });
    CHECK(RunDeforming(DeformingBlasUpdate::Refit, 2, { 1, 2, 3, 4 }) == std::vector<TlasAction>{ Build, Update, Update, Update });
    CHECK(RunDeforming(DeformingBlasUpdate::Rebuild, 0, { 1, 1, 2, 3 }) == std::vector<TlasAction>{ Build, Skip, Build, Build });
}

TEST_CASE("deforming BLAS auto rebuilds after the interval of refits")
{
    using enum TlasAction;
    // 간격 2: 빌드 뒤 refit 두 번, 그다음 rebuild. 포즈가 그대로인 프레임은 세지 않는다.
    CHECK(RunDeforming(DeformingBlasUpdate::Auto, 2, { 1, 2, 3, 3, 4, 5, 6 })
        == std::vector<TlasAction>{ Build, Update, Update, Skip, Build, Update, Update });
}

TEST_CASE("deforming BLAS rebuilds when the ALLOW_UPDATE flag would change")
{
    DeformingBlasState state;
    ApplyDeformingBlasAction(state, ChooseDeformingBlasAction(DeformingBlasUpdate::Rebuild, 0, state, 1), DeformingBlasUpdate::Rebuild, 1);
    CHECK(state.built);
    CHECK_FALSE(state.allowUpdate);
    // ALLOW_UPDATE 없이 만든 BLAS는 refit할 수 없다: 같은 포즈라도 다시 빌드한다.
    CHECK(ChooseDeformingBlasAction(DeformingBlasUpdate::Refit, 0, state, 1) == TlasAction::Build);
    ApplyDeformingBlasAction(state, TlasAction::Build, DeformingBlasUpdate::Refit, 1);
    CHECK(state.allowUpdate);
    CHECK(ChooseDeformingBlasAction(DeformingBlasUpdate::Refit, 0, state, 2) == TlasAction::Update);
}
