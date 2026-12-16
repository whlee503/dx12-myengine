#include "Renderer/SkinnedBlas.h"

#include "Asset/SceneData.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/DeferredRelease.h"
#include "RHI/PixEvents.h"
#include "RenderGraph/RenderGraph.h"

#include <algorithm>
#include <unordered_map>

namespace
{
    constexpr uint32_t kNoSlot = UINT32_MAX;
    constexpr uint64_t kVertexBytes = sizeof(Asset::Vertex);
}

SkinnedBlas::~SkinnedBlas()
{
    if (m_result || m_scratch)
    {
        Log::Warning("SkinnedBlas destroyed without Release ({} BLAS)", m_slots.size());
    }
}

void SkinnedBlas::Initialize(const Context& context)
{
    m_context = context;
}

D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS SkinnedBlas::Flags(bool allowUpdate) const
{
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags = m_settings.preference == RayTracing::BlasBuildPreference::FastBuild
        ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD
        : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    if (allowUpdate)
    {
        flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
    }
    return flags;
}

void SkinnedBlas::FillGeometries(const GpuSkinning::RtMesh& mesh, D3D12_GPU_VIRTUAL_ADDRESS vertices)
{
    for (const GpuSkinning::RtPrimitive& primitive : mesh.primitives)
    {
        D3D12_RAYTRACING_GEOMETRY_DESC desc{};
        desc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        // 모두 OPAQUE (결정 0075): 알파 테스트 후보 루프는 InstanceID + GeometryIndex로 씬 표를 읽으므로 동적 인스턴스를 받을 수 없다.
        desc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC& triangles = desc.Triangles;
        triangles.Transform3x4 = 0;
        triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
        triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT; // Asset::Vertex::position (오프셋 0)
        triangles.IndexCount = primitive.indexCount;
        triangles.VertexCount = primitive.vertexCount;
        triangles.IndexBuffer = mesh.indexBuffer + static_cast<uint64_t>(primitive.firstIndex) * sizeof(uint32_t);
        // 인덱스는 primitive의 baseVertex 기준 (RecordDraws의 DrawIndexed baseVertex와 같다). 풀의 프록시 자리 + baseVertex부터.
        triangles.VertexBuffer.StartAddress = vertices + static_cast<uint64_t>(primitive.baseVertex) * kVertexBytes;
        triangles.VertexBuffer.StrideInBytes = kVertexBytes;
        m_geometries.push_back(desc);
    }
}

bool SkinnedBlas::Relayout(const GpuSkinning& skinning, const std::vector<uint32_t>& frameSlots)
{
    RHI::ComPtr<ID3D12Device5> device5;
    if (FAILED(m_context.device->QueryInterface(IID_PPV_ARGS(&device5))))
    {
        Log::Fatal("Skinned BLAS: ID3D12Device5 is not available");
    }
    const bool allowUpdate = RayTracing::DeformingBlasAllowsUpdate(m_settings.update);
    const D3D12_GPU_VIRTUAL_ADDRESS pool = skinning.PoolAddress(skinning.CurrentPool());

    // 메시마다 prebuild 한 번 (같은 메시의 프록시는 크기가 같다).
    struct Sizes
    {
        uint64_t result = 0;
        uint64_t scratch = 0;
        uint64_t triangles = 0;
    };
    std::unordered_map<SkinnedMeshId, Sizes> sizes;
    std::vector<uint64_t> resultSizes;
    std::vector<uint64_t> scratchSizes;
    uint64_t triangles = 0;
    m_slots.clear();
    for (uint32_t i = 0; i < frameSlots.size(); ++i)
    {
        if (frameSlots[i] == kNoSlot)
        {
            continue;
        }
        const GpuSkinning::FrameInstanceView view = skinning.FrameInstance(i);
        auto found = sizes.find(view.mesh);
        if (found == sizes.end())
        {
            GpuSkinning::RtMesh mesh;
            if (!skinning.GetRtMesh(view.mesh, mesh) || mesh.primitives.empty())
            {
                Log::Error("Skinned BLAS: mesh {} has no RT geometry", view.mesh);
                return false;
            }
            m_geometries.clear();
            FillGeometries(mesh, pool + static_cast<uint64_t>(view.offset) * kVertexBytes);
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
            inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
            inputs.Flags = Flags(allowUpdate);
            inputs.NumDescs = static_cast<UINT>(m_geometries.size());
            inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
            inputs.pGeometryDescs = m_geometries.data();
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
            device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
            Sizes s;
            s.result = RayTracing::AlignUp(prebuild.ResultDataMaxSizeInBytes, RayTracing::kAccelerationStructureAlignment);
            s.scratch = RayTracing::AlignUp(std::max(prebuild.ScratchDataSizeInBytes, prebuild.UpdateScratchDataSizeInBytes),
                RayTracing::kAccelerationStructureAlignment);
            for (const GpuSkinning::RtPrimitive& primitive : mesh.primitives)
            {
                s.triangles += primitive.indexCount / 3;
            }
            found = sizes.emplace(view.mesh, s).first;
        }
        Slot slot;
        slot.id = view.id;
        slot.mesh = view.mesh;
        slot.resultBytes = found->second.result;
        resultSizes.push_back(found->second.result);
        scratchSizes.push_back(found->second.scratch);
        triangles += found->second.triangles;
        m_slots.push_back(slot);
    }
    m_geometries.clear();

    const RayTracing::PackedLayout results = RayTracing::PackBuffers(resultSizes);
    const RayTracing::PackedLayout scratches = RayTracing::PackBuffers(scratchSizes);
    for (size_t k = 0; k < m_slots.size(); ++k)
    {
        m_slots[k].resultOffset = results.offsets[k];
        m_slots[k].scratchOffset = scratches.offsets[k];
    }
    if (results.totalBytes > m_resultCapacity || scratches.totalBytes > m_scratchCapacity || !m_result)
    {
        // 옛 버퍼는 지연 삭제 (앞 프레임 TLAS가 아직 가리킬 수 있다, 0015). 이번 배치에 맞는 크기로 만든다.
        if (m_result)
        {
            m_context.releaseQueue->Release(std::move(m_result));
        }
        if (m_scratch)
        {
            m_context.releaseQueue->Release(std::move(m_scratch));
        }
        m_resultCapacity = std::max<uint64_t>(results.totalBytes, RayTracing::kAccelerationStructureAlignment);
        m_scratchCapacity = std::max<uint64_t>(scratches.totalBytes, RayTracing::kAccelerationStructureAlignment);
        m_result = m_context.allocator->CreateAccelerationStructureBuffer(m_resultCapacity, L"RT.SkinnedBLAS");
        m_scratch = m_context.allocator->CreateBuffer(m_scratchCapacity, D3D12_HEAP_TYPE_DEFAULT, L"RT.SkinnedBLASScratch", RHI::Placement::Auto,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (!m_result || !m_scratch)
        {
            Log::Fatal("Skinned BLAS: failed to create buffers ({} + {} bytes)", m_resultCapacity, m_scratchCapacity);
        }
        ++m_stats.reallocations;
    }
    ++m_stats.layouts;
    m_stats.maxBlases = std::max(m_stats.maxBlases, static_cast<uint32_t>(m_slots.size()));
    m_stats.resultBytes = results.totalBytes;
    m_stats.scratchBytes = scratches.totalBytes;
    m_stats.resultCapacity = m_resultCapacity;
    m_stats.scratchCapacity = m_scratchCapacity;
    m_stats.triangles = triangles;
    Log::Info("Skinned BLAS layout: {} BLAS ({}, {}{}), {} triangles, result {:.1f} KiB, scratch {:.1f} KiB (buffers {:.1f} + {:.1f} KiB)",
        m_slots.size(), RayTracing::DeformingBlasUpdateName(m_settings.update), RayTracing::BlasBuildPreferenceName(m_settings.preference),
        allowUpdate ? ", ALLOW_UPDATE" : "", triangles, static_cast<double>(results.totalBytes) / 1024.0,
        static_cast<double>(scratches.totalBytes) / 1024.0, static_cast<double>(m_resultCapacity) / 1024.0,
        static_cast<double>(m_scratchCapacity) / 1024.0);
    m_layoutValid = true;
    return true;
}

SkinnedBlas::FrameResult SkinnedBlas::Prepare(const GpuSkinning& skinning, const RayTracing::DeformingBlasSettings& settings)
{
    const int64_t start = Clock::Now();
    FrameResult result;
    const uint32_t count = skinning.FrameInstances();
    m_builds.clear();
    m_geometries.clear();

    // 프레임 순서의 프록시 중 인스턴스가 있는 것에 슬롯 번호를 매기고 배치와 같은지 본다.
    std::vector<uint32_t> frameSlots(count, kNoSlot);
    bool same = m_layoutValid && settings.preference == m_settings.preference
        && RayTracing::DeformingBlasAllowsUpdate(settings.update) == RayTracing::DeformingBlasAllowsUpdate(m_settings.update);
    uint32_t slots = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        const GpuSkinning::FrameInstanceView view = skinning.FrameInstance(i);
        if (view.mesh == kInvalidSkinnedMesh)
        {
            continue;
        }
        if (slots >= m_slots.size() || m_slots[slots].id != view.id || m_slots[slots].mesh != view.mesh)
        {
            same = false;
        }
        frameSlots[i] = slots++;
    }
    same = same && slots == m_slots.size();
    m_settings = settings;
    if (!same)
    {
        // 배치가 없던 채로 그대로 없으면(인스턴스 없는 프록시만) 바뀐 것이 아니다.
        result.layoutChanged = m_layoutValid || slots != 0;
        if (slots == 0 || !Relayout(skinning, frameSlots))
        {
            m_slots.clear();
            m_layoutValid = false;
            frameSlots.assign(count, kNoSlot);
        }
    }
    m_frameSlot = std::move(frameSlots);
    m_addresses.assign(count, 0);
    if (m_slots.empty())
    {
        m_stats.prepareTicks += Clock::Now() - start;
        return result;
    }
    result.any = true;
    ++m_stats.frames;

    const D3D12_GPU_VIRTUAL_ADDRESS pool = skinning.PoolAddress(skinning.CurrentPool());
    const D3D12_GPU_VIRTUAL_ADDRESS base = m_result.GpuAddress();
    for (uint32_t i = 0; i < count; ++i)
    {
        const uint32_t index = m_frameSlot[i];
        if (index == kNoSlot)
        {
            continue;
        }
        Slot& slot = m_slots[index];
        m_addresses[i] = base + slot.resultOffset;
        const GpuSkinning::FrameInstanceView view = skinning.FrameInstance(i);
        const RayTracing::TlasAction action =
            RayTracing::ChooseDeformingBlasAction(settings.update, settings.rebuildInterval, slot.state, view.poseRevision);
        RayTracing::ApplyDeformingBlasAction(slot.state, action, settings.update, view.poseRevision);
        if (action == RayTracing::TlasAction::Skip)
        {
            ++m_stats.skips;
            continue;
        }
        GpuSkinning::RtMesh mesh;
        skinning.GetRtMesh(view.mesh, mesh);
        Build build;
        build.slot = index;
        build.firstGeometry = static_cast<uint32_t>(m_geometries.size());
        build.geometryCount = static_cast<uint32_t>(mesh.primitives.size());
        build.update = action == RayTracing::TlasAction::Update;
        FillGeometries(mesh, pool + static_cast<uint64_t>(view.offset) * kVertexBytes);
        m_builds.push_back(build);
        if (build.update)
        {
            ++m_stats.updates;
        }
        else
        {
            ++m_stats.builds;
        }
    }
    result.contentChanged = !m_builds.empty();
    m_stats.prepareTicks += Clock::Now() - start;
    return result;
}

RG::ResourceHandle SkinnedBlas::Declare(RG::RenderGraph& graph, RG::ResourceHandle pool)
{
    if (m_slots.empty() || !m_result)
    {
        return {};
    }
    // 가속 구조는 RAYTRACING_ACCELERATION_STRUCTURE 고정 상태로 import한다 (결정 0044). scratch는 COMMON 버퍼라 UAV로 암묵 승격한다.
    RG::BufferDesc resultDesc;
    resultDesc.size = m_resultCapacity;
    const RG::ResourceHandle blas = graph.ImportBuffer("SkinnedBLAS", m_result.Get(), resultDesc,
        RG::ImportState::Keep(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE));
    if (m_builds.empty() || !pool.IsValid())
    {
        return blas; // 포즈가 그대로: 앞 프레임에 만든 BLAS를 TLAS가 그대로 읽는다
    }
    RG::BufferDesc scratchDesc;
    scratchDesc.size = m_scratchCapacity;
    const RG::ResourceHandle scratch = graph.ImportBuffer("SkinnedBLASScratch", m_scratch.Get(), scratchDesc);
    const uint32_t builds = static_cast<uint32_t>(m_builds.size());
    graph.AddPass("SkinnedBlasBuild", RG::PassType::Compute)
        .Read(pool, RG::Access::SrvNonPixel) // BLAS 빌드 입력(정점)의 요구 상태 NON_PIXEL_SHADER_RESOURCE
        .Write(scratch, RG::Access::Uav)
        .Write(blas, RG::Access::AccelerationStructureBuild)
        .Execute([this, builds](ID3D12GraphicsCommandList* commandList)
        {
            PIX_GPU_SCOPE(commandList, RHI::PixColor::Upload, "Skinned BLAS (%u builds)", builds);
            RHI::ComPtr<ID3D12GraphicsCommandList4> list4;
            if (FAILED(commandList->QueryInterface(IID_PPV_ARGS(&list4))))
            {
                Log::Fatal("Skinned BLAS: ID3D12GraphicsCommandList4 is not available");
            }
            const bool allowUpdate = RayTracing::DeformingBlasAllowsUpdate(m_settings.update);
            const D3D12_GPU_VIRTUAL_ADDRESS result = m_result.GpuAddress();
            const D3D12_GPU_VIRTUAL_ADDRESS scratchAddress = m_scratch.GpuAddress();
            // BLAS마다 결과·scratch 구간이 달라 빌드 사이에 배리어가 없다 (0042의 한 묶음과 같다).
            for (const Build& build : m_builds)
            {
                const Slot& slot = m_slots[build.slot];
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc{};
                desc.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                desc.Inputs.Flags = Flags(allowUpdate);
                if (build.update)
                {
                    desc.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
                }
                desc.Inputs.NumDescs = build.geometryCount;
                desc.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
                desc.Inputs.pGeometryDescs = m_geometries.data() + build.firstGeometry;
                desc.DestAccelerationStructureData = result + slot.resultOffset;
                // refit은 제자리에서 (원본 = 결과). 정점 주소는 빌드 때와 달라도 된다 (풀이 프레임마다 바뀐다, 개수·형식·인덱스는 같다).
                desc.SourceAccelerationStructureData = build.update ? result + slot.resultOffset : 0;
                desc.ScratchAccelerationStructureData = scratchAddress + slot.scratchOffset;
                list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
            }
        });
    return blas;
}

void SkinnedBlas::Release()
{
    if (m_result)
    {
        m_context.releaseQueue->Release(std::move(m_result));
    }
    if (m_scratch)
    {
        m_context.releaseQueue->Release(std::move(m_scratch));
    }
    m_result.Reset();
    m_scratch.Reset();
    m_resultCapacity = 0;
    m_scratchCapacity = 0;
    m_slots.clear();
    m_frameSlot.clear();
    m_addresses.clear();
    m_builds.clear();
    m_geometries.clear();
    m_layoutValid = false;
}
