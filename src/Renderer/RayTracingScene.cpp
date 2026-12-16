#include "Renderer/RayTracingScene.h"

#include "Core/Log.h"
#include "RHI/DeferredRelease.h"
#include "RHI/DescriptorHeap.h"
#include "Renderer/RayTracingGeometry.h"
#include "Renderer/SceneProxy.h"

#include <algorithm>
#include <cstring>

namespace
{
    constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS BuildFlags(bool allowUpdate)
    {
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        if (allowUpdate)
        {
            flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
        }
        return flags;
    }

    uint32_t Copies(uint32_t baseInstances, const TlasTestOptions& test)
    {
        if (test.instances == 0 || baseInstances == 0)
        {
            return 1;
        }
        return std::max(1u, (test.instances + baseInstances - 1) / baseInstances);
    }
}

RayTracingScene::~RayTracingScene()
{
    if (m_tlas || m_scratch)
    {
        Log::Warning("RayTracingScene destroyed without Release ({} instances capacity)", m_capacity);
    }
}

void RayTracingScene::Initialize(const Context& context)
{
    m_context = context;
}

uint32_t RayTracingScene::CountInstances(const RayTracingGeometry& geometry, std::span<const uint32_t> sceneSlots, const TlasTestOptions& test,
    const TlasDynamicInstances& dynamic)
{
    const uint32_t dynamicCount = dynamic.blas != 0 ? static_cast<uint32_t>(dynamic.objects.size() + dynamic.skinnedObjects.size()) : 0u;
    uint32_t base = 0;
    for (const RayTracing::InstancePlan& instance : geometry.Instances())
    {
        if (instance.objectIndex < sceneSlots.size() && sceneSlots[instance.objectIndex] != SceneProxyTable::kNoSlot)
        {
            ++base;
        }
    }
    if (test.instances == 0 || base == 0)
    {
        return base + dynamicCount;
    }
    return test.instances + dynamicCount;
}

void RayTracingScene::GatherInstances(const RayTracingGeometry& geometry, std::span<const SceneObject> objects,
    std::span<const uint32_t> sceneSlots, const TlasTestOptions& test, uint64_t frame, std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& out,
    const TlasDynamicInstances& dynamic, uint32_t* hiddenOut)
{
    out.clear();
    GatherSceneInstances(geometry, objects, sceneSlots, test, frame, out);

    // 동적 인스턴스 (M9-5, 결정 0064, 0065): 큐브 BLAS 하나를 모두 같이 쓴다. 인스턴스 번호가 오브젝트 배열 번호와 같은 순서라
    // 프록시가 생기거나 없어질 때만 구성이 바뀐다 (Renderer가 구성 번호를 올린다). 숨긴 것은 빼지 않고 마스크 0.
    uint32_t hidden = 0;
    if (dynamic.blas != 0)
    {
        out.reserve(out.size() + dynamic.objects.size());
        const float zero[3] = {};
        for (uint32_t i = 0; i < dynamic.objects.size(); ++i)
        {
            D3D12_RAYTRACING_INSTANCE_DESC desc{};
            RayTracing::ToInstanceTransform(dynamic.objects[i].world.m, zero, desc.Transform);
            desc.InstanceID = RayTracing::DynamicInstanceId(i);
            desc.InstanceMask = RayTracing::DynamicInstanceMask(dynamic.objects[i].world.m);
            desc.InstanceContributionToHitGroupIndex = 0;
            desc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE; // 큐브 geometry는 OPAQUE (후보 루프에 들어오지 않는다)
            desc.AccelerationStructure = dynamic.blas;
            hidden += desc.InstanceMask == RayTracing::kInstanceMaskHidden ? 1u : 0u;
            out.push_back(desc);
        }
        // 스킨드 인스턴스 (M10-3, 결정 0075): 프록시마다 자기 BLAS. 동적 번호는 큐브 뒤에 잇는다. 숨긴 것과 BLAS가 없는 것은 마스크 0.
        const uint32_t cubes = static_cast<uint32_t>(dynamic.objects.size());
        out.reserve(out.size() + dynamic.skinnedObjects.size());
        for (uint32_t j = 0; j < dynamic.skinnedObjects.size(); ++j)
        {
            const D3D12_GPU_VIRTUAL_ADDRESS blas = j < dynamic.skinnedBlas.size() ? dynamic.skinnedBlas[j] : 0;
            D3D12_RAYTRACING_INSTANCE_DESC desc{};
            RayTracing::ToInstanceTransform(dynamic.skinnedObjects[j].world.m, zero, desc.Transform);
            desc.InstanceID = RayTracing::DynamicInstanceId(RayTracing::SkinnedDynamicIndex(cubes, j));
            desc.InstanceMask = blas != 0 ? RayTracing::DynamicInstanceMask(dynamic.skinnedObjects[j].world.m) : RayTracing::kInstanceMaskHidden;
            desc.InstanceContributionToHitGroupIndex = 0;
            desc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE; // 스킨드 geometry도 OPAQUE
            desc.AccelerationStructure = blas != 0 ? blas : dynamic.blas;
            hidden += desc.InstanceMask == RayTracing::kInstanceMaskHidden ? 1u : 0u;
            out.push_back(desc);
        }
    }
    if (hiddenOut != nullptr)
    {
        *hiddenOut = hidden;
    }
}

void RayTracingScene::GatherSceneInstances(const RayTracingGeometry& geometry, std::span<const SceneObject> objects,
    std::span<const uint32_t> sceneSlots, const TlasTestOptions& test, uint64_t frame, std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& out)
{
    // 씬 인스턴스 (프록시가 있는 오브젝트만).
    for (const RayTracing::InstancePlan& instance : geometry.Instances())
    {
        if (instance.objectIndex >= sceneSlots.size())
        {
            continue;
        }
        const uint32_t slot = sceneSlots[instance.objectIndex];
        if (slot == SceneProxyTable::kNoSlot || slot >= objects.size())
        {
            continue;
        }
        D3D12_RAYTRACING_INSTANCE_DESC desc{};
        const float zero[3] = {};
        RayTracing::ToInstanceTransform(objects[slot].world.m, zero, desc.Transform);
        desc.InstanceID = instance.instanceId;
        desc.InstanceMask = 0xFF;
        desc.InstanceContributionToHitGroupIndex = 0;
        // 컬링과 불투명 여부는 geometry 플래그(0042)와 광선 플래그(M6-3)로 정한다.
        desc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        desc.AccelerationStructure = geometry.BlasAddress(instance.blas);
        out.push_back(desc);
    }

    const uint32_t base = static_cast<uint32_t>(out.size());
    if (base == 0)
    {
        return;
    }
    const uint32_t target = test.instances == 0 ? base : test.instances;
    const uint32_t copies = Copies(base, test);
    out.reserve(target);
    for (uint32_t copy = 1; copy < copies && out.size() < target; ++copy)
    {
        float offset[3] = {};
        RayTracing::TestCopyOffset(copy, copies, test.spacing, offset);
        for (uint32_t i = 0; i < base && out.size() < target; ++i)
        {
            D3D12_RAYTRACING_INSTANCE_DESC desc = out[i];
            desc.Transform[0][3] += offset[0];
            desc.Transform[1][3] += offset[1];
            desc.Transform[2][3] += offset[2];
            out.push_back(desc);
        }
    }
    if (out.size() > target)
    {
        out.resize(target);
    }
    if (test.motion != 0.0f)
    {
        for (uint32_t i = 0; i < out.size(); ++i)
        {
            float motion[3] = {};
            RayTracing::TestMotionOffset(i, frame, test.motion, motion);
            out[i].Transform[0][3] += motion[0];
            out[i].Transform[1][3] += motion[1];
            out[i].Transform[2][3] += motion[2];
        }
    }
}

bool RayTracingScene::Reserve(uint32_t instanceCount, bool allowUpdate)
{
    if (m_tlas && instanceCount <= m_capacity && allowUpdate == m_allowUpdate)
    {
        return false;
    }
    const uint32_t capacity = RayTracing::TlasCapacityFor(std::max(instanceCount, m_allowUpdate == allowUpdate ? m_capacity : 0u));

    RHI::ComPtr<ID3D12Device5> device5;
    if (FAILED(m_context.device->QueryInterface(IID_PPV_ARGS(&device5))))
    {
        Log::Fatal("Ray tracing: ID3D12Device5 is not available");
    }
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    inputs.Flags = BuildFlags(allowUpdate);
    inputs.NumDescs = capacity;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
    device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);

    Release();
    m_tlasBytes = RayTracing::AlignUp(prebuild.ResultDataMaxSizeInBytes, RayTracing::kAccelerationStructureAlignment);
    m_scratchBytes = RayTracing::AlignUp(std::max(prebuild.ScratchDataSizeInBytes, prebuild.UpdateScratchDataSizeInBytes),
        RayTracing::kAccelerationStructureAlignment);
    m_tlas = m_context.allocator->CreateAccelerationStructureBuffer(m_tlasBytes, L"RT.TLAS");
    m_scratch = m_context.allocator->CreateBuffer(m_scratchBytes, D3D12_HEAP_TYPE_DEFAULT, L"RT.TLASScratch", RHI::Placement::Auto,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (!m_tlas || !m_scratch)
    {
        Log::Fatal("Ray tracing: failed to create the TLAS buffers ({} instances, {} + {} bytes)", capacity, m_tlasBytes, m_scratchBytes);
    }
    m_srv = m_context.bindlessHeap->CreateAccelerationStructureSrv(m_tlas.GpuAddress());
    m_capacity = capacity;
    m_allowUpdate = allowUpdate;
    ++m_stats.reallocations;
    m_stats.lastCapacity = capacity;
    m_stats.lastTlasBytes = m_tlasBytes;
    m_stats.lastScratchBytes = m_scratchBytes;
    Log::Info("TLAS buffers: capacity {} instances ({}), result {:.1f} KiB, scratch {:.1f} KiB (build {} / update {} bytes)", capacity,
        allowUpdate ? "ALLOW_UPDATE" : "rebuild only", static_cast<double>(m_tlasBytes) / 1024.0, static_cast<double>(m_scratchBytes) / 1024.0,
        prebuild.ScratchDataSizeInBytes, prebuild.UpdateScratchDataSizeInBytes);
    return true;
}

void RayTracingScene::Record(ID3D12GraphicsCommandList* list, RayTracing::TlasAction action, D3D12_GPU_VIRTUAL_ADDRESS instanceDescs,
    uint32_t instanceCount, bool allowUpdate) const
{
    if (action == RayTracing::TlasAction::Skip)
    {
        return;
    }
    RHI::ComPtr<ID3D12GraphicsCommandList4> list4;
    if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list4))))
    {
        Log::Fatal("Ray tracing: ID3D12GraphicsCommandList4 is not available");
    }
    const bool update = action == RayTracing::TlasAction::Update;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc{};
    desc.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    desc.Inputs.Flags = BuildFlags(allowUpdate);
    if (update)
    {
        desc.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
    }
    desc.Inputs.NumDescs = instanceCount;
    desc.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    desc.Inputs.InstanceDescs = instanceDescs;
    desc.DestAccelerationStructureData = m_tlas.GpuAddress();
    // refit은 제자리에서 (원본 = 결과). D3D12가 허용한다.
    desc.SourceAccelerationStructureData = update ? m_tlas.GpuAddress() : 0;
    desc.ScratchAccelerationStructureData = m_scratch.GpuAddress();
    list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
}

void RayTracingScene::Release()
{
    if (m_srv != kInvalidIndex)
    {
        m_context.bindlessHeap->Release(m_srv);
        m_srv = kInvalidIndex;
    }
    if (m_tlas)
    {
        m_context.releaseQueue->Release(std::move(m_tlas));
    }
    if (m_scratch)
    {
        m_context.releaseQueue->Release(std::move(m_scratch));
    }
    m_tlas.Reset();
    m_scratch.Reset();
    m_capacity = 0;
    m_tlasBytes = 0;
    m_scratchBytes = 0;
}
