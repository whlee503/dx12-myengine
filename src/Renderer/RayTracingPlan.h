#pragma once

// 가속 구조 계획 (M6-1, 결정 0042). D3D12를 부르지 않는 부분만 모았다: BLAS 단위 매핑, hit 조회 표, scratch 배치, 크기 정렬.
// GPU 쪽 빌드는 Renderer/RayTracingGeometry.*가 이 계획을 받아 기록한다. 단위 테스트는 tests/RayTracingPlanTests.cpp.

#include <cstdint>
#include <string_view>
#include <vector>

namespace RayTracing
{
    // D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT. 결과·scratch 버퍼의 시작 주소와 scratch 안의 오프셋 정렬.
    inline constexpr uint64_t kAccelerationStructureAlignment = 256;

    constexpr uint64_t AlignUp(uint64_t value, uint64_t alignment)
    {
        return (value + alignment - 1) / alignment * alignment;
    }

    // BLAS 하나에 무엇을 넣나 (결정 0042의 1).
    enum class BlasGranularity : uint8_t
    {
        // glTF 메시 하나 = BLAS 하나, primitive 하나 = geometry 하나 (기본). 같은 메시를 쓰는 노드는 BLAS를 나눠 쓴다.
        Mesh,
        // GpuScene::Draw(primitive) 하나 = BLAS 하나 (비교용). 인스턴스가 primitive 수만큼 생긴다.
        Draw,
    };
    const char* BlasGranularityName(BlasGranularity granularity);
    // "mesh", "draw". 모르는 이름이면 false.
    bool ParseBlasGranularity(std::wstring_view name, BlasGranularity& out);

    // 계획의 입력. GpuScene이 Asset::Scene에서 채운다 (Asset에 묶이지 않게 필요한 값만).
    struct PrimitiveInput
    {
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        uint32_t baseVertex = 0;
        uint32_t vertexCount = 0;
        uint32_t materialIndex = 0; // GpuScene 머티리얼 버퍼 번호 (기본 머티리얼 포함)
        bool alphaTested = false;   // MASK(또는 BLEND를 MASK처럼): non-opaque geometry로 둔다
        bool doubleSided = false;
    };

    struct MeshInput
    {
        uint32_t firstPrimitive = 0; // PrimitiveInput 배열 안의 구간
        uint32_t primitiveCount = 0;
    };

    // hit 조회 표의 한 칸 (16바이트). 셰이더 쪽 구조체는 이것을 읽는 첫 패스(M6-3)가 같은 배치로 만든다.
    // 표 번호 = 인스턴스의 InstanceID + GeometryIndex (RayQuery의 CommittedInstanceID() + CommittedGeometryIndex()).
    struct GeometryRecord
    {
        uint32_t firstIndex = 0;    // 씬 인덱스 버퍼 안의 첫 인덱스
        uint32_t baseVertex = 0;    // 인덱스 값에 더할 정점 번호 (씬 정점 버퍼)
        uint32_t materialIndex = 0;
        uint32_t flags = 0;         // kGeometryFlag*
    };
    static_assert(sizeof(GeometryRecord) == 16, "셰이더 쪽 배치와 크기가 같아야 한다");
    inline constexpr uint32_t kGeometryFlagAlphaTested = 1u << 0;
    inline constexpr uint32_t kGeometryFlagDoubleSided = 1u << 1;

    // BLAS 하나 = geometry 표의 연속 구간 하나. geometry 순서가 BLAS 안의 GeometryIndex다.
    struct BlasPlan
    {
        uint32_t firstGeometry = 0;
        uint32_t geometryCount = 0;
        uint32_t mesh = 0; // MeshInput 번호 (Draw 단위면 그 primitive가 속한 메시)
    };

    // TLAS 인스턴스의 틀 (M6-2가 프록시 트랜스폼을 붙여 TLAS를 만든다).
    struct InstancePlan
    {
        uint32_t objectIndex = 0; // 씬 오브젝트 번호 (GpuScene::Draw::objectIndex, 프록시 슬롯과 같은 번호)
        uint32_t blas = 0;
        uint32_t instanceId = 0;  // D3D12_RAYTRACING_INSTANCE_DESC::InstanceID (24비트) = 그 BLAS의 firstGeometry
    };

    struct ScenePlan
    {
        std::vector<GeometryRecord> geometries;
        std::vector<BlasPlan> blases;
        std::vector<InstancePlan> instances;
        // geometries와 같은 순서의 원본 primitive 번호 (GPU 빌드가 정점 수를 찾는다).
        std::vector<uint32_t> geometryPrimitive;
    };

    // objectMeshes[o] = 오브젝트 o의 메시 번호 (Asset::Scene::meshNodes 순서). 오브젝트가 쓰지 않는 메시는 BLAS를 만들지 않는다.
    // 인덱스가 없는 primitive(indexCount 0)는 빼고, 그래서 비는 메시도 뺀다. instanceId가 24비트를 넘으면 빈 계획.
    ScenePlan PlanScene(const std::vector<PrimitiveInput>& primitives, const std::vector<MeshInput>& meshes,
        const std::vector<uint32_t>& objectMeshes, BlasGranularity granularity);

    // scratch 배치 (결정 0042의 3). 빌드마다 scratch 크기가 있고, 같은 묶음의 빌드는 scratch 한 버퍼의 서로 다른 구간을 써서
    // 배리어 없이 GPU에서 겹쳐 돌 수 있다. 묶음 사이에는 UAV 배리어를 두고 같은 구간을 다시 쓴다.
    // - budget 0: 묶음 하나 (모든 빌드의 scratch 합)
    // - budget 1: 빌드마다 묶음 하나 (가장 큰 scratch 하나를 재사용)
    // - 그 밖: 앞에서부터 합이 budget을 넘지 않게 묶는다. budget보다 큰 빌드는 혼자 묶음이 된다.
    struct ScratchBatch
    {
        uint32_t firstBuild = 0;
        uint32_t buildCount = 0;
        uint64_t bytes = 0; // 정렬 포함
    };
    struct ScratchPlan
    {
        std::vector<ScratchBatch> batches;
        std::vector<uint64_t> offsets; // 빌드마다 scratch 버퍼 안의 오프셋 (묶음 안에서 0부터)
        uint64_t bufferBytes = 0;      // 가장 큰 묶음 = 만들 scratch 버퍼 크기
        uint64_t totalBytes = 0;       // 모든 빌드의 scratch 합 (정렬 포함)
        uint64_t largestBytes = 0;     // 가장 큰 빌드 하나
    };
    ScratchPlan PlanScratch(const std::vector<uint64_t>& scratchSizes, uint64_t budget,
        uint64_t alignment = kAccelerationStructureAlignment);

    // BLAS 결과를 버퍼 하나에 모으는 배치 (compaction 전 결과 버퍼와 compacted 버퍼 둘 다). BLAS마다 오프셋과 정렬한 합.
    // BLAS마다 D3D12MA 할당을 따로 잡으면 placed 버퍼 정렬(64 KiB, tight alignment가 없을 때)만큼 작은 BLAS가 부푼다.
    struct PackedLayout
    {
        std::vector<uint64_t> offsets;
        uint64_t totalBytes = 0;
    };
    PackedLayout PackBuffers(const std::vector<uint64_t>& sizes, uint64_t alignment = kAccelerationStructureAlignment);

    // --- TLAS (M6-2, 결정 0043) -------------------------------------------------------------

    // TLAS를 프레임마다 어떻게 갱신하나 (--rt-tlas-update).
    enum class TlasUpdateMode : uint8_t
    {
        // 바뀐 것이 없으면 건너뛰고, 트랜스폼만 바뀌면 refit, 인스턴스 구성이 바뀌거나 refit이 rebuildInterval번 이어지면 rebuild (기본).
        Auto,
        // 매 프레임 rebuild (ALLOW_UPDATE 없이). 비교 기준.
        Rebuild,
        // 첫 빌드 뒤 매 프레임 refit (구성이 바뀔 때만 rebuild). 비교용.
        Refit,
    };
    const char* TlasUpdateModeName(TlasUpdateMode mode);
    // "auto", "rebuild", "refit".
    bool ParseTlasUpdateMode(std::wstring_view name, TlasUpdateMode& out);

    enum class TlasAction : uint8_t
    {
        Skip,   // 앞 프레임의 TLAS를 그대로 쓴다
        Build,  // 처음부터 빌드
        Update, // PERFORM_UPDATE (refit): 같은 인스턴스 구성에서 트랜스폼만 다시 반영
    };
    const char* TlasActionName(TlasAction action);

    // 모드가 ALLOW_UPDATE 플래그로 빌드하나 (Rebuild만 아니다). 플래그가 바뀌면 다시 빌드해야 한다.
    constexpr bool TlasModeAllowsUpdate(TlasUpdateMode mode) { return mode != TlasUpdateMode::Rebuild; }

    // 지금 TLAS가 무엇으로 만들어졌나 (렌더러가 들고 있다).
    struct TlasState
    {
        bool built = false;
        bool allowUpdate = false;
        uint32_t instanceCount = 0;
        uint64_t structureVersion = 0;   // 인스턴스 구성(프록시 생성·파괴, 씬 교체, BLAS) 번호
        uint32_t updatesSinceBuild = 0;
    };

    struct TlasFrameInput
    {
        uint32_t instanceCount = 0;
        uint64_t structureVersion = 0;
        bool transformsChanged = false;  // 이번 프레임에 인스턴스 트랜스폼이 바뀌었나 (프록시 갱신, 측정용 움직임)
    };

    // rebuildInterval: Auto에서 refit을 몇 번 이어 한 뒤 rebuild할지 (0이면 구성이 바뀔 때만 rebuild).
    TlasAction ChooseTlasAction(TlasUpdateMode mode, uint32_t rebuildInterval, const TlasState& state, const TlasFrameInput& input);
    // 실행한 동작을 상태에 반영한다.
    void ApplyTlasAction(TlasState& state, TlasAction action, TlasUpdateMode mode, const TlasFrameInput& input);

    // D3D12_RAYTRACING_INSTANCE_DESC::Transform (열 벡터 3x4, 행 우선)으로 바꾼다. 엔진 행렬은 행 벡터 규약(v * M, 평행 이동은
    // m[3][0..2], 결정 0005)이라 전치한다: out[r][c] = m[c][r]. offset은 월드 평행 이동에 더한다 (측정용 복제).
    void ToInstanceTransform(const float (&rowVector)[4][4], const float (&offset)[3], float (&out)[3][4]);

    // 측정용 인스턴스 복제 (--rt-tlas-instances, 결정 0043): 씬 인스턴스 목록을 copy번째 복제가 놓일 평행 이동.
    // copy 0은 원래 자리. 그 뒤는 XZ 평면의 정사각 격자 (spacing 간격, 가운데 빈 칸 없이 원래 자리부터 행 우선).
    void TestCopyOffset(uint32_t copy, uint32_t copies, float spacing, float (&out)[3]);
    // 측정용 움직임 (--rt-tlas-motion): instance번째 인스턴스의 frame 프레임 평행 이동. 반지름 amplitude의 수평 원 (인스턴스마다 위상이 다르다).
    // 프레임 번호로만 정해진다 (같은 실행을 다시 해도 같은 TLAS).
    void TestMotionOffset(uint32_t instance, uint64_t frame, float amplitude, float (&out)[3]);

    // TLAS 버퍼를 다시 잡을 인스턴스 수 (요청보다 크거나 같은 2의 거듭제곱, 최소 64). 인스턴스가 조금씩 늘 때 매번 다시 만들지 않는다.
    uint32_t TlasCapacityFor(uint32_t instanceCount);

    // --- 동적 인스턴스 (M9-5, 결정 0064, 0065) ---------------------------------------------------

    // 동적 메시 프록시(ProxyMesh::Cube)의 TLAS 인스턴스는 씬 인스턴스와 같은 TLAS에 들어가고, InstanceID의 가장 높은 비트(23)로
    // 구별한다. 나머지 23비트는 그 프레임 동적 오브젝트 배열(래스터와 같은 배열)의 번호다. hit 셰이딩은 이 번호로 오브젝트 색을 읽고,
    // geometry는 동적 메시 표(큐브 BLAS의 표, GeometryIndex로 찾는다)에서 찾는다. 씬 인스턴스의 InstanceID(= 표 번호)는 이 비트를
    // 쓰지 않는다 (PlanScene이 2^23 미만으로 막는다).
    inline constexpr uint32_t kDynamicInstanceIdBit = 1u << 23;
    inline constexpr uint32_t kMaxDynamicInstances = kDynamicInstanceIdBit; // 번호 0 ~ 2^23 - 1
    constexpr uint32_t DynamicInstanceId(uint32_t dynamicIndex) { return kDynamicInstanceIdBit | dynamicIndex; }
    constexpr bool IsDynamicInstanceId(uint32_t instanceId) { return (instanceId & kDynamicInstanceIdBit) != 0; }

    // 인스턴스 마스크. 광선은 모두 0xFF로 쏜다. 마스크 0인 인스턴스는 어떤 광선에도 시험되지 않는다.
    inline constexpr uint8_t kInstanceMaskVisible = 0xFF;
    inline constexpr uint8_t kInstanceMaskHidden = 0x00;
    // 숨긴 프록시: world의 세 축 중 하나라도 이 길이(m)보다 짧으면 크기가 없는 것으로 본다. 게임은 모은 아이템을 크기 1e-4로 줄여
    // 숨긴다 (결정 0061). 그런 인스턴스는 빼지 않고 마스크 0으로 둔다 (인스턴스 수가 그대로라 refit을 이어 간다, 결정 0065).
    inline constexpr float kHiddenAxisLength = 1e-3f;
    // 행 벡터 규약 world(결정 0005)의 축 길이 = 위 세 행 xyz의 길이.
    bool IsDegenerateTransform(const float (&rowVector)[4][4], float minAxisLength = kHiddenAxisLength);
    uint8_t DynamicInstanceMask(const float (&rowVector)[4][4]);

    // --- 동적 메시 표 (M10-3, 결정 0075) ------------------------------------------------------

    // 동적 인스턴스 번호(InstanceID 하위 23비트)는 그 프레임의 동적 메시 프록시를 큐브 → 스킨드 순서로 이은 번호다.
    // 큐브 c개면 스킨드 프록시 j의 번호는 c + j (둘 다 프록시 표의 목록 순서, 래스터 오브젝트 배열과 같은 순서).
    constexpr uint32_t SkinnedDynamicIndex(uint32_t cubeCount, uint32_t skinnedIndex) { return cubeCount + skinnedIndex; }

    // 동적 인스턴스 표의 한 칸 (32 B, 프레임마다 업로드 링). 반사 hit 셰이딩이 동적 번호로 읽는다
    // (셰이더 RtDynamicInstance, shaders/RayTracingCommon.hlsli). geometry 레코드는 geometryTable[GeometryIndex]이고
    // 그 baseVertex에 vertexBase를 더해 vertexBuffer에서 정점을 읽는다.
    struct DynamicInstanceRecord
    {
        uint32_t geometryTable = 0;  // StructuredBuffer<GeometryRecord> (메시 종류의 표)
        uint32_t vertexBuffer = 0;   // ByteAddressBuffer (Asset::Vertex 48 B): 큐브는 큐브 정점, 스킨드는 이 프레임 스킨드 정점 풀
        uint32_t indexBuffer = 0;    // ByteAddressBuffer (R32)
        uint32_t materialBuffer = 0; // StructuredBuffer<MaterialData>. kDynamicInstanceFlagObjectColor면 쓰지 않는다
        uint32_t vertexBase = 0;     // 정점 번호에 더할 값 (스킨드: 풀 안의 프록시 자리, 큐브 0)
        uint32_t objectOffset = 0;   // 그 프레임 오브젝트 배열 안의 이 오브젝트 바이트 오프셋 (ObjectData 80 B: world + color)
        uint32_t flags = 0;          // kDynamicInstanceFlag*
        uint32_t padding = 0;
    };
    static_assert(sizeof(DynamicInstanceRecord) == 32, "셰이더 쪽 RtDynamicInstance와 크기가 같아야 한다");
    // 머티리얼 대신 오브젝트 색(roughness 0.6, metallic 0)으로 셰이딩한다 (큐브, 결정 0064의 래스터 머티리얼과 같다).
    inline constexpr uint32_t kDynamicInstanceFlagObjectColor = 1u << 0;

    // --- 변형하는 BLAS (M10-3, 결정 0074) -----------------------------------------------------

    // 스킨드 프록시의 BLAS를 포즈가 바뀐 프레임에 어떻게 갱신하나 (--rt-skinned-blas). 포즈가 그대로면 어느 모드든 건너뛴다
    // (BLAS는 빌드 뒤 정점 버퍼를 참조하지 않으므로 풀 자리가 바뀌어도 내용이 맞다).
    enum class DeformingBlasUpdate : uint8_t
    {
        Auto,    // refit(ALLOW_UPDATE + PERFORM_UPDATE), refit이 rebuildInterval번 이어지면 rebuild
        Rebuild, // 매번 처음부터 빌드 (ALLOW_UPDATE 없이)
        Refit,   // 첫 빌드 뒤 늘 refit
    };
    const char* DeformingBlasUpdateName(DeformingBlasUpdate mode);
    // "auto", "rebuild", "refit".
    bool ParseDeformingBlasUpdate(std::wstring_view name, DeformingBlasUpdate& out);
    constexpr bool DeformingBlasAllowsUpdate(DeformingBlasUpdate mode) { return mode != DeformingBlasUpdate::Rebuild; }

    // 빌드 선호 플래그 (--rt-skinned-blas-build trace|build): PREFER_FAST_TRACE / PREFER_FAST_BUILD.
    enum class BlasBuildPreference : uint8_t
    {
        FastTrace,
        FastBuild,
    };
    const char* BlasBuildPreferenceName(BlasBuildPreference preference);
    bool ParseBlasBuildPreference(std::wstring_view name, BlasBuildPreference& out);

    // 스킨드 BLAS 갱신 설정 (RayTracingSettings::skinnedBlas).
    struct DeformingBlasSettings
    {
        // 기본은 처음 빌드 뒤 늘 refit + PREFER_FAST_BUILD (결정 0074: Mannequiny 64개에서 refit 0.14 ms 대 rebuild 1.8~2.6 ms,
        // 바인드 포즈로 빌드한 뒤 run으로 refit해도 RT 패스 차이 +0.005 ms 이하).
        DeformingBlasUpdate update = DeformingBlasUpdate::Auto; // --rt-skinned-blas auto|rebuild|refit
        // Auto에서 refit을 몇 번 이어 한 뒤 rebuild하나 (--rt-skinned-blas-interval, 0이면 처음 빌드 뒤 늘 refit).
        uint32_t rebuildInterval = 0;
        BlasBuildPreference preference = BlasBuildPreference::FastBuild; // --rt-skinned-blas-build trace|build

        bool operator==(const DeformingBlasSettings&) const = default;
    };

    // BLAS 하나가 무엇으로 만들어졌나.
    struct DeformingBlasState
    {
        bool built = false;
        bool allowUpdate = false;
        uint32_t updatesSinceBuild = 0;
        uint64_t poseRevision = 0; // 마지막 빌드·refit에 쓴 포즈 번호 (GpuSkinning이 팔레트가 바뀔 때마다 올린다)
    };

    // 이 프레임의 동작. 빌드되지 않았거나 플래그(ALLOW_UPDATE)가 다르면 Build, 포즈가 그대로면 Skip, 그 밖은 모드대로.
    TlasAction ChooseDeformingBlasAction(DeformingBlasUpdate mode, uint32_t rebuildInterval, const DeformingBlasState& state, uint64_t poseRevision);
    void ApplyDeformingBlasAction(DeformingBlasState& state, TlasAction action, DeformingBlasUpdate mode, uint64_t poseRevision);
}
