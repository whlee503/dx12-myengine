#pragma once

#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"
#include "Renderer/RayTracingPlan.h"
#include "Renderer/SceneView.h"

#include <cstdint>
#include <span>
#include <vector>

namespace RHI
{
    class DeferredReleaseQueue;
    class DescriptorHeap;
}

class RayTracingGeometry;

// TLAS에 같이 넣을 동적 메시 프록시 (M9-5, 결정 0064; M10-3, 결정 0075). objects는 그 프레임 래스터와 같은 큐브 오브젝트 배열
// (ProxyMesh::Cube), skinnedObjects는 스킨드 오브젝트 배열(ProxyMesh::Skinned)이다. 동적 번호는 큐브 → 스킨드 순서로 잇는다.
// blas(큐브 BLAS)가 0이면 동적 인스턴스를 하나도 넣지 않는다.
struct TlasDynamicInstances
{
    std::span<const SceneObject> objects;
    D3D12_GPU_VIRTUAL_ADDRESS blas = 0;
    std::span<const SceneObject> skinnedObjects;
    // skinnedObjects와 같은 수. 프록시마다 자기 BLAS (SkinnedBlas). 0이면 BLAS가 없는 프록시라 마스크 0으로 큐브 BLAS를 가리킨다
    // (인스턴스 번호를 오브젝트 배열 번호와 맞게 둔다, 0065와 같은 생각).
    std::span<const D3D12_GPU_VIRTUAL_ADDRESS> skinnedBlas;
};

// 측정용 TLAS 인스턴스 설정 (결정 0043). 화면에는 나오지 않고 TLAS에만 들어간다 (RT 디버그 보기에서는 보인다).
struct TlasTestOptions
{
    // 0이면 씬 그대로. 아니면 씬 인스턴스 목록을 이 수가 될 때까지 복제한다 (--rt-tlas-instances).
    uint32_t instances = 0;
    // 복제의 XZ 격자 간격 (m). Sponza 한 채(약 30 x 18 m)가 겹치지 않게.
    float spacing = 40.0f;
    // 0이 아니면 인스턴스마다 반지름 이 값(m)의 수평 원을 120프레임에 한 바퀴 돈다 (--rt-tlas-motion). 매 프레임 트랜스폼이 바뀐다.
    float motion = 0.0f;
};

// 씬 TLAS (UE FRayTracingScene에 해당, M6-2, 결정 0043).
//
// - TLAS 결과와 scratch는 영속 버퍼 하나씩이다 (fif만큼 두지 않는다). 빌드와 읽기는 모두 direct 큐 하나에서 프레임 순서로 돌고,
//   프레임 N의 읽기와 N+1의 빌드 사이에는 ExecuteCommandLists 경계가 있다 (TAA history 쌍과 같은 근거, 0040).
//   인스턴스 desc는 프레임마다 업로드 링에 쓴다 (fif만큼 링이 들고 있다).
// - 인스턴스 수가 용량을 넘거나 빌드 플래그(ALLOW_UPDATE)가 바뀌면 버퍼를 다시 만든다. 옛 버퍼와 SRV는 지연 삭제 (0015).
// - 버퍼 상태: TLAS는 RAYTRACING_ACCELERATION_STRUCTURE 고정, scratch는 COMMON(UAV로 암묵 승격). 그래프에는 Renderer가 import한다 (0044).
// - 씬을 내리면 Release한다 (TLAS가 옛 BLAS 주소를 들고 있다). 다음 씬의 첫 RT 프레임에 다시 만든다.
//
// 렌더 쪽 소유 스레드에서만 쓴다.
class RayTracingScene
{
public:
    struct Context
    {
        ID3D12Device* device = nullptr;
        RHI::GpuAllocator* allocator = nullptr;
        RHI::DeferredReleaseQueue* releaseQueue = nullptr;
        RHI::DescriptorHeap* bindlessHeap = nullptr;
    };

    struct Stats
    {
        uint64_t frames = 0;        // TLAS를 켠 프레임
        uint64_t builds = 0;
        uint64_t updates = 0;
        uint64_t skips = 0;
        uint64_t reallocations = 0;
        uint64_t instanceDescBytes = 0;   // 업로드 링에 쓴 합
        int64_t gatherTicks = 0;          // 인스턴스 desc 만들기 + 업로드 링 쓰기 (빌드·갱신 프레임만)
        uint32_t maxInstances = 0;
        // 동적 인스턴스 (M9-5): 가장 많던 수, 마스크 0으로 넣은 인스턴스의 누적 (빌드·refit 프레임마다 센다). 스킨드 포함 (M10-3).
        uint32_t maxDynamicInstances = 0;
        uint32_t maxSkinnedInstances = 0;
        uint64_t hiddenInstances = 0;
        // 마지막으로 만든 버퍼 (씬을 내린 뒤에도 통계 로그에 남긴다).
        uint32_t lastCapacity = 0;
        uint64_t lastTlasBytes = 0;
        uint64_t lastScratchBytes = 0;
    };

    RayTracingScene() = default;
    ~RayTracingScene();

    RayTracingScene(const RayTracingScene&) = delete;
    RayTracingScene& operator=(const RayTracingScene&) = delete;

    void Initialize(const Context& context);

    // 씬 인스턴스(BLAS의 인스턴스 틀 + 프록시 트랜스폼)의 수. 프록시가 없는 오브젝트는 빠진다. 측정용 복제를 곱한다.
    // 동적 인스턴스(blas가 있으면 오브젝트마다 하나, 숨긴 것도 마스크 0으로 들어간다)를 더한다.
    static uint32_t CountInstances(const RayTracingGeometry& geometry, std::span<const uint32_t> sceneSlots, const TlasTestOptions& test,
        const TlasDynamicInstances& dynamic = {});
    // 인스턴스 desc를 out에 만든다 (out을 비우고 채운다). 순서: 씬 인스턴스, 측정용 복제, 동적 인스턴스(오브젝트 배열 순서,
    // InstanceID = RayTracing::DynamicInstanceId(번호), 크기가 없는 프록시는 마스크 0). frame은 측정용 움직임에 쓴다.
    // hiddenOut이 있으면 마스크 0으로 넣은 동적 인스턴스 수를 쓴다.
    static void GatherInstances(const RayTracingGeometry& geometry, std::span<const SceneObject> objects, std::span<const uint32_t> sceneSlots,
        const TlasTestOptions& test, uint64_t frame, std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& out, const TlasDynamicInstances& dynamic = {},
        uint32_t* hiddenOut = nullptr);

    // instanceCount개를 allowUpdate 플래그로 빌드할 수 있게 버퍼를 준비한다. 새로 만들었으면 true (내용이 없다: 다음은 Build).
    bool Reserve(uint32_t instanceCount, bool allowUpdate);

    // 빌드 또는 refit 기록. instanceDescs는 16바이트 정렬 GPU 주소 (업로드 링). Skip이면 아무것도 하지 않는다.
    void Record(ID3D12GraphicsCommandList* list, RayTracing::TlasAction action, D3D12_GPU_VIRTUAL_ADDRESS instanceDescs, uint32_t instanceCount,
        bool allowUpdate) const;

    // 버퍼와 SRV를 지연 삭제 큐로 넘긴다. 다음 Reserve가 다시 만든다.
    void Release();

    bool Exists() const { return static_cast<bool>(m_tlas); }
    ID3D12Resource* Tlas() const { return m_tlas.Get(); }
    ID3D12Resource* Scratch() const { return m_scratch.Get(); }
    uint64_t TlasBytes() const { return m_tlasBytes; }
    uint64_t ScratchBytes() const { return m_scratchBytes; }
    uint32_t Capacity() const { return m_capacity; }
    // bindless 힙의 RaytracingAccelerationStructure SRV.
    uint32_t Srv() const { return m_srv; }

    Stats& MutableStats() { return m_stats; }
    const Stats& GetStats() const { return m_stats; }

private:
    // 씬 인스턴스와 측정용 복제·움직임 (M6-2 그대로). out은 비어 있어야 한다.
    static void GatherSceneInstances(const RayTracingGeometry& geometry, std::span<const SceneObject> objects,
        std::span<const uint32_t> sceneSlots, const TlasTestOptions& test, uint64_t frame, std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& out);

    Context m_context;
    RHI::GpuResource m_tlas;
    RHI::GpuResource m_scratch;
    uint64_t m_tlasBytes = 0;
    uint64_t m_scratchBytes = 0;
    uint32_t m_capacity = 0;
    bool m_allowUpdate = false;
    uint32_t m_srv = 0xFFFFFFFFu;
    Stats m_stats;
};
