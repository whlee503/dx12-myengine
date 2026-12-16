#include "Renderer/RayTracingGeometry.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/CommandContext.h"
#include "RHI/CommandQueue.h"
#include "RHI/DeferredRelease.h"
#include "RHI/DescriptorHeap.h"
#include "RHI/PixEvents.h"

#include <cstring>

namespace
{
    constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;
    // timestamp: 빌드 시작, 빌드 끝, compaction 시작, compaction 끝.
    constexpr uint32_t kQueryCount = 4;

    D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        return CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
    }
}

RayTracingGeometry::~RayTracingGeometry()
{
    if (m_blasBuffer || m_tableBuffer)
    {
        Log::Warning("RayTracingGeometry destroyed without ReleaseTo ({} BLAS)", m_blasOffsets.size());
    }
}

void RayTracingGeometry::RecordBuilds(ID3D12GraphicsCommandList4* list, std::vector<BuildItem>& items, const RayTracing::ScratchPlan& scratch,
    ID3D12Resource* scratchBuffer)
{
    const D3D12_GPU_VIRTUAL_ADDRESS scratchAddress = scratchBuffer->GetGPUVirtualAddress();
    for (size_t b = 0; b < scratch.batches.size(); ++b)
    {
        const RayTracing::ScratchBatch& batch = scratch.batches[b];
        if (b != 0)
        {
            // 앞 묶음의 빌드가 scratch의 같은 구간을 다 쓴 뒤에 다음 묶음이 쓴다.
            const D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::UAV(scratchBuffer);
            list->ResourceBarrier(1, &barrier);
        }
        for (uint32_t i = batch.firstBuild; i < batch.firstBuild + batch.buildCount; ++i)
        {
            BuildItem& item = items[i];
            item.desc.ScratchAccelerationStructureData = scratchAddress + scratch.offsets[i];
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC postbuild{};
            postbuild.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
            postbuild.DestBuffer = item.compactedSizeAddress;
            list->BuildRaytracingAccelerationStructure(&item.desc, item.compactedSizeAddress != 0 ? 1u : 0u,
                item.compactedSizeAddress != 0 ? &postbuild : nullptr);
        }
    }
}

void RayTracingGeometry::RecordCompaction(ID3D12GraphicsCommandList4* list, const std::vector<D3D12_GPU_VIRTUAL_ADDRESS>& sources,
    const std::vector<D3D12_GPU_VIRTUAL_ADDRESS>& destinations)
{
    for (size_t i = 0; i < sources.size(); ++i)
    {
        list->CopyRaytracingAccelerationStructure(destinations[i], sources[i],
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
    }
}

bool RayTracingGeometry::Build(const Context& context, const SceneBuffers& buffers, const RayTracing::ScenePlan& plan,
    const std::vector<RayTracing::PrimitiveInput>& primitives, const BlasBuildOptions& options, BlasBuildStats& stats)
{
    const int64_t start = Clock::Now();
    stats = {};
    if (plan.blases.empty())
    {
        Log::Warning("Ray tracing: the scene has no triangles for a BLAS");
        return true;
    }
    RHI::ComPtr<ID3D12Device5> device5;
    if (FAILED(context.device->QueryInterface(IID_PPV_ARGS(&device5))))
    {
        Log::Error("Ray tracing: ID3D12Device5 is not available");
        return false;
    }
    RHI::GpuAllocator& allocator = *context.allocator;
    RHI::DeferredReleaseQueue& releaseQueue = *context.releaseQueue;
    RHI::DescriptorHeap& heap = *context.bindlessHeap;
    const uint32_t blasCount = static_cast<uint32_t>(plan.blases.size());

    // geometry 기술과 prebuild 크기.
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometryDescs(plan.geometries.size());
    const D3D12_GPU_VIRTUAL_ADDRESS vertexAddress = buffers.vertexBuffer->GetGPUVirtualAddress();
    const D3D12_GPU_VIRTUAL_ADDRESS indexAddress = buffers.indexBuffer->GetGPUVirtualAddress();
    for (size_t g = 0; g < plan.geometries.size(); ++g)
    {
        const RayTracing::PrimitiveInput& primitive = primitives[plan.geometryPrimitive[g]];
        D3D12_RAYTRACING_GEOMETRY_DESC& desc = geometryDescs[g];
        desc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        // 알파 테스트 머티리얼은 non-opaque: RayQuery의 candidate 루프(M6-3)에서 텍스처 알파로 commit을 정한다.
        desc.Flags = primitive.alphaTested ? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE : D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC& triangles = desc.Triangles;
        triangles.Transform3x4 = 0;
        triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
        triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT; // Asset::Vertex::position (오프셋 0)
        triangles.IndexCount = primitive.indexCount;
        triangles.VertexCount = primitive.vertexCount;
        // 인덱스 값은 primitive의 baseVertex 기준이다 (Asset::Primitive). 정점 시작 주소를 그만큼 옮긴다.
        triangles.IndexBuffer = indexAddress + static_cast<uint64_t>(primitive.firstIndex) * sizeof(uint32_t);
        triangles.VertexBuffer.StartAddress = vertexAddress + static_cast<uint64_t>(primitive.baseVertex) * buffers.vertexStride;
        triangles.VertexBuffer.StrideInBytes = buffers.vertexStride;
        stats.triangles += primitive.indexCount / 3;
        stats.alphaTestedGeometries += primitive.alphaTested ? 1u : 0u;
    }

    const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS buildFlags =
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE
        | (options.compaction ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION
                              : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE);
    const int64_t prebuildStart = Clock::Now();
    std::vector<BuildItem> items(blasCount);
    std::vector<uint64_t> resultSizes(blasCount);
    std::vector<uint64_t> scratchSizes(blasCount);
    for (uint32_t b = 0; b < blasCount; ++b)
    {
        const RayTracing::BlasPlan& blas = plan.blases[b];
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs = items[b].desc.Inputs;
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.Flags = buildFlags;
        inputs.NumDescs = blas.geometryCount;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.pGeometryDescs = geometryDescs.data() + blas.firstGeometry;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
        device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
        if (prebuild.ResultDataMaxSizeInBytes == 0)
        {
            Log::Error("Ray tracing: BLAS {} prebuild info is empty ({} geometries)", b, blas.geometryCount);
            return false;
        }
        resultSizes[b] = RayTracing::AlignUp(prebuild.ResultDataMaxSizeInBytes, RayTracing::kAccelerationStructureAlignment);
        scratchSizes[b] = prebuild.ScratchDataSizeInBytes;
    }

    stats.prebuildMs = Clock::ToMilliseconds(Clock::Now() - prebuildStart);
    int64_t createStart = Clock::Now();

    // 빌드 동안만 사는 버퍼(scratch, compaction 전 결과, compacted 크기)의 배치. committed면 놓을 때 메모리가 바로 돌아가고,
    // placed면 D3D12MA 블록이 그 크기만큼 늘어난 채 빈 블록으로 남을 수 있다 (결정 0042의 5).
    const RHI::Placement temporaryPlacement = options.committedTemporaries ? RHI::Placement::Committed : RHI::Placement::Auto;

    // 결과 버퍼 하나 (BLAS마다 256 B 정렬 오프셋). compaction이면 임시다.
    const RayTracing::PackedLayout resultLayout = RayTracing::PackBuffers(resultSizes);
    RHI::GpuResource resultBuffer = allocator.CreateAccelerationStructureBuffer(resultLayout.totalBytes, L"RT.BLAS",
        options.compaction ? temporaryPlacement : RHI::Placement::Auto);
    if (!resultBuffer)
    {
        return false;
    }
    stats.resultBytes = resultLayout.totalBytes;
    stats.resultAllocatedBytes = resultBuffer.AllocatedBytes();
    for (uint32_t b = 0; b < blasCount; ++b)
    {
        items[b].desc.DestAccelerationStructureData = resultBuffer.GpuAddress() + resultLayout.offsets[b];
    }

    const RayTracing::ScratchPlan scratch = RayTracing::PlanScratch(scratchSizes, options.scratchBudgetBytes);
    RHI::GpuResource scratchBuffer = allocator.CreateBuffer(scratch.bufferBytes, D3D12_HEAP_TYPE_DEFAULT, L"RT.BLASScratch",
        temporaryPlacement, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    stats.scratchBufferBytes = scratch.bufferBytes;
    stats.scratchTotalBytes = scratch.totalBytes;
    stats.scratchLargestBytes = scratch.largestBytes;
    stats.scratchBatches = static_cast<uint32_t>(scratch.batches.size());

    // compacted 크기 (BLAS마다 8바이트, UAV로 쓰고 readback으로 복사).
    RHI::GpuResource postbuildBuffer;
    RHI::GpuResource postbuildReadback;
    const uint64_t postbuildBytes = static_cast<uint64_t>(blasCount) * sizeof(uint64_t);
    if (options.compaction)
    {
        postbuildBuffer = allocator.CreateBuffer(postbuildBytes, D3D12_HEAP_TYPE_DEFAULT, L"RT.BLASCompactedSize",
            RHI::Placement::Auto, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        postbuildReadback = allocator.CreateBuffer(postbuildBytes, D3D12_HEAP_TYPE_READBACK, L"RT.BLASCompactedSizeReadback");
        for (uint32_t b = 0; b < blasCount; ++b)
        {
            items[b].compactedSizeAddress = postbuildBuffer ? postbuildBuffer.GpuAddress() + b * sizeof(uint64_t) : 0;
        }
    }

    // hit 조회 표: UPLOAD에 쓰고 DEFAULT로 복사.
    const uint64_t tableBytes = plan.geometries.size() * sizeof(RayTracing::GeometryRecord);
    RHI::GpuResource tableUpload = allocator.CreateBuffer(tableBytes, D3D12_HEAP_TYPE_UPLOAD, L"RT.GeometryTableUpload");
    m_tableBuffer = allocator.CreateBuffer(tableBytes, D3D12_HEAP_TYPE_DEFAULT, L"RT.GeometryTable");
    stats.tableBytes = tableBytes;

    RHI::ComPtr<ID3D12QueryHeap> queryHeap;
    D3D12_QUERY_HEAP_DESC queryDesc{};
    queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    queryDesc.Count = kQueryCount;
    RHI_CHECK(context.device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&queryHeap)));
    queryHeap->SetName(L"RT.BLASTimestamps");
    RHI::GpuResource queryReadback = allocator.CreateBuffer(kQueryCount * sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK, L"RT.BLASTimestampReadback");

    const auto releaseTemporaries = [&]
    {
        releaseQueue.Release(std::move(resultBuffer));
        releaseQueue.Release(std::move(scratchBuffer));
        releaseQueue.Release(std::move(postbuildBuffer));
        releaseQueue.Release(std::move(postbuildReadback));
        releaseQueue.Release(std::move(tableUpload));
        releaseQueue.Release(std::move(queryReadback));
        releaseQueue.Release(RHI::ComPtr<IUnknown>(queryHeap));
        queryHeap.Reset();
    };
    if (!scratchBuffer || !m_tableBuffer || !tableUpload || !queryReadback
        || (options.compaction && (!postbuildBuffer || !postbuildReadback)))
    {
        releaseTemporaries();
        return false;
    }
    {
        void* mapped = nullptr;
        const D3D12_RANGE noRead{ 0, 0 };
        RHI_CHECK(tableUpload.Get()->Map(0, &noRead, &mapped));
        std::memcpy(mapped, plan.geometries.data(), tableBytes);
        tableUpload.Get()->Unmap(0, nullptr);
    }

    RHI::CommandContext commandContext;
    if (!commandContext.Initialize(context.device, D3D12_COMMAND_LIST_TYPE_DIRECT, L"BlasBuild", 1))
    {
        releaseTemporaries();
        return false;
    }
    stats.createMs = Clock::ToMilliseconds(Clock::Now() - createStart);
    RHI::CommandQueue& queue = *context.queue;
    double waitMs = 0.0;
    int64_t recordStart = Clock::Now();
    const auto submitAndWait = [&](ID3D12GraphicsCommandList* list)
    {
        queue.Execute(list);
        const uint64_t fence = queue.Signal();
        const int64_t waitStart = Clock::Now();
        stats.recordMs += Clock::ToMilliseconds(waitStart - recordStart);
        queue.WaitForValue(fence);
        waitMs += Clock::ToMilliseconds(Clock::Now() - waitStart);
    };

    // 1. 표 복사, BLAS 빌드 (+ compacted 크기 복사).
    {
        ID3D12GraphicsCommandList* base = commandContext.Begin(0);
        RHI::ComPtr<ID3D12GraphicsCommandList4> list;
        RHI_CHECK(base->QueryInterface(IID_PPV_ARGS(&list)));
        {
            PIX_GPU_SCOPE(list.Get(), RHI::PixColor::Upload, "Build BLAS (%u)", blasCount);
            // 버퍼는 COMMON에서 COPY_DEST(표)와 NON_PIXEL_SHADER_RESOURCE(빌드 입력 정점·인덱스)로 암묵적으로 승격된다.
            list->CopyBufferRegion(m_tableBuffer.Get(), 0, tableUpload.Get(), 0, tableBytes);
            D3D12_RESOURCE_BARRIER toUav[2];
            uint32_t toUavCount = 0;
            toUav[toUavCount++] = Transition(scratchBuffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (options.compaction)
            {
                toUav[toUavCount++] = Transition(postbuildBuffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            list->ResourceBarrier(toUavCount, toUav);
            list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
            RecordBuilds(list.Get(), items, scratch, scratchBuffer.Get());
            list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
            if (options.compaction)
            {
                const D3D12_RESOURCE_BARRIER toCopy = Transition(postbuildBuffer.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_COPY_SOURCE);
                list->ResourceBarrier(1, &toCopy);
                list->CopyBufferRegion(postbuildReadback.Get(), 0, postbuildBuffer.Get(), 0, postbuildBytes);
            }
        }
        list->ResolveQueryData(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, queryReadback.Get(), 0);
        submitAndWait(commandContext.End());
    }

    // 2. compaction: 크기를 읽어 compacted 버퍼 하나에 복사한다. 원본은 지연 삭제.
    if (options.compaction)
    {
        std::vector<uint64_t> compactedSizes(blasCount);
        {
            void* mapped = nullptr;
            const D3D12_RANGE readRange{ 0, postbuildBytes };
            RHI_CHECK(postbuildReadback.Get()->Map(0, &readRange, &mapped));
            std::memcpy(compactedSizes.data(), mapped, postbuildBytes);
            const D3D12_RANGE noWrite{ 0, 0 };
            postbuildReadback.Get()->Unmap(0, &noWrite);
        }
        for (uint32_t b = 0; b < blasCount; ++b)
        {
            if (compactedSizes[b] == 0 || compactedSizes[b] > resultSizes[b])
            {
                Log::Error("Ray tracing: BLAS {} compacted size {} is invalid (result {})", b, compactedSizes[b], resultSizes[b]);
                releaseTemporaries();
                return false;
            }
        }
        const RayTracing::PackedLayout compactedLayout = RayTracing::PackBuffers(compactedSizes);
        createStart = Clock::Now();
        m_blasBuffer = allocator.CreateAccelerationStructureBuffer(compactedLayout.totalBytes, L"RT.BLASCompacted");
        if (!m_blasBuffer)
        {
            releaseTemporaries();
            return false;
        }
        stats.createMs += Clock::ToMilliseconds(Clock::Now() - createStart);
        recordStart = Clock::Now();
        stats.compactedBytes = compactedLayout.totalBytes;
        stats.compactedAllocatedBytes = m_blasBuffer.AllocatedBytes();
        std::vector<D3D12_GPU_VIRTUAL_ADDRESS> sources(blasCount);
        std::vector<D3D12_GPU_VIRTUAL_ADDRESS> destinations(blasCount);
        for (uint32_t b = 0; b < blasCount; ++b)
        {
            sources[b] = resultBuffer.GpuAddress() + resultLayout.offsets[b];
            destinations[b] = m_blasBuffer.GpuAddress() + compactedLayout.offsets[b];
        }
        m_blasOffsets = compactedLayout.offsets;

        ID3D12GraphicsCommandList* base = commandContext.Begin(0);
        RHI::ComPtr<ID3D12GraphicsCommandList4> list;
        RHI_CHECK(base->QueryInterface(IID_PPV_ARGS(&list)));
        {
            PIX_GPU_SCOPE(list.Get(), RHI::PixColor::Upload, "Compact BLAS (%u)", blasCount);
            list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2);
            RecordCompaction(list.Get(), sources, destinations);
            list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3);
        }
        list->ResolveQueryData(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2, 2, queryReadback.Get(), 2 * sizeof(uint64_t));
        submitAndWait(commandContext.End());
    }
    else
    {
        m_blasBuffer = std::move(resultBuffer);
        m_blasOffsets = resultLayout.offsets;
    }

    // GPU 시간.
    {
        uint64_t frequency = 0;
        RHI_CHECK(queue.Native()->GetTimestampFrequency(&frequency));
        void* mapped = nullptr;
        const D3D12_RANGE readRange{ 0, kQueryCount * sizeof(uint64_t) };
        RHI_CHECK(queryReadback.Get()->Map(0, &readRange, &mapped));
        const uint64_t* ticks = static_cast<const uint64_t*>(mapped);
        const double toMs = 1000.0 / static_cast<double>(frequency);
        stats.gpuBuildMs = static_cast<double>(ticks[1] - ticks[0]) * toMs;
        stats.gpuCompactMs = options.compaction ? static_cast<double>(ticks[3] - ticks[2]) * toMs : 0.0;
        const D3D12_RANGE noWrite{ 0, 0 };
        queryReadback.Get()->Unmap(0, &noWrite);
    }

    // hit 조회용 SRV.
    m_tableSrv = heap.CreateStructuredBufferSrv(m_tableBuffer.Get(), 0, static_cast<uint32_t>(plan.geometries.size()),
        sizeof(RayTracing::GeometryRecord));
    m_vertexSrv = heap.CreateRawBufferSrv(buffers.vertexBuffer, 0, buffers.vertexBytes);
    m_indexSrv = heap.CreateRawBufferSrv(buffers.indexBuffer, 0, buffers.indexBytes);
    m_instances = plan.instances;

    releaseTemporaries();
    stats.built = true;
    stats.blases = blasCount;
    stats.geometries = static_cast<uint32_t>(plan.geometries.size());
    stats.instances = static_cast<uint32_t>(plan.instances.size());
    stats.waitMs = waitMs;
    stats.totalMs = Clock::ToMilliseconds(Clock::Now() - start);
    stats.cpuMs = stats.totalMs - waitMs;
    return true;
}

void RayTracingGeometry::ReleaseTo(RHI::DeferredReleaseQueue& queue, RHI::DescriptorHeap& heap)
{
    heap.Release(m_tableSrv);
    heap.Release(m_vertexSrv);
    heap.Release(m_indexSrv);
    m_tableSrv = m_vertexSrv = m_indexSrv = kInvalidIndex;
    queue.Release(std::move(m_blasBuffer));
    queue.Release(std::move(m_tableBuffer));
    m_blasOffsets.clear();
    m_instances.clear();
}
