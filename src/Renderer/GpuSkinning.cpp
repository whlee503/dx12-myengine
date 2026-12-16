#include "Renderer/GpuSkinning.h"

#include "Anim/Skinning.h"
#include "Asset/SceneData.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/CommandQueue.h"
#include "RHI/DeferredRelease.h"
#include "RHI/DescriptorHeap.h"
#include "RHI/PixEvents.h"
#include "RHI/UploadRing.h"
#include "RenderGraph/RenderGraph.h"
#include "Renderer/RayTracingPlan.h"
#include "Renderer/StagingUploader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

namespace
{
    constexpr uint64_t kVertexBytes = sizeof(Asset::Vertex);
    constexpr uint64_t kMatrixBytes = sizeof(Math::Mat4);
    // 풀의 첫 크기 (정점). Mannequiny(10,366 정점) 여섯 개가 들어간다. 모자라면 두 배씩 키운다.
    constexpr uint32_t kInitialPoolVertices = 64 * 1024;
    // 검사 허용 오차: GPU 스키닝 대 CPU 기준 테스트(tests/SkinningGpuTests.cpp)와 같다.
    constexpr float kPositionTolerance = 1e-5f;
    constexpr float kDirectionTolerance = 1e-4f;

    float MaxAbsDiff(const float* a, const float* b, int count)
    {
        float result = 0.0f;
        for (int i = 0; i < count; ++i)
        {
            const float d = std::fabs(a[i] - b[i]);
            // NaN이면 실패로 센다.
            result = std::isnan(d) ? INFINITY : std::max(result, d);
        }
        return result;
    }
}

const char* SkinningModeName(SkinningMode mode)
{
    switch (mode)
    {
    case SkinningMode::Gpu: return "gpu";
    case SkinningMode::Cpu: return "cpu";
    }
    return "?";
}

bool ParseSkinningMode(std::wstring_view name, SkinningMode& out)
{
    if (name == L"gpu")
    {
        out = SkinningMode::Gpu;
        return true;
    }
    if (name == L"cpu")
    {
        out = SkinningMode::Cpu;
        return true;
    }
    return false;
}

bool GpuSkinning::Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::DescriptorHeap& heap, const SkinningOptions& options)
{
    m_options = options;
    m_allocator = &allocator;
    m_heap = &heap;
    return m_pass.Initialize(device);
}

bool GpuSkinning::CreateRtMesh(Mesh& mesh, const GpuScene::Context& context)
{
    // RT hit 조회 (M10-3, 결정 0075): GpuScene draw 순서 = 스킨드 BLAS의 geometry 순서 (GeometryIndex). baseVertex는 메시 기준이고
    // 프록시의 풀 자리는 프레임마다 동적 인스턴스 표의 vertexBase로 더한다. 1 KiB 아래라 UPLOAD 힙에 둔다 (큐브 표와 같다, 0064).
    const std::vector<GpuScene::Draw>& draws = mesh.geometry->Draws();
    const std::vector<uint32_t>& indices = mesh.scene->indices;
    std::vector<RayTracing::GeometryRecord> records(draws.size());
    mesh.rtPrimitives.resize(draws.size());
    for (size_t i = 0; i < draws.size(); ++i)
    {
        const GpuScene::Draw& draw = draws[i];
        uint32_t maxIndex = 0;
        for (uint32_t k = 0; k < draw.indexCount && draw.firstIndex + k < indices.size(); ++k)
        {
            maxIndex = std::max(maxIndex, indices[draw.firstIndex + k]);
        }
        RtPrimitive& primitive = mesh.rtPrimitives[i];
        primitive.firstIndex = draw.firstIndex;
        primitive.indexCount = draw.indexCount;
        primitive.baseVertex = static_cast<uint32_t>(draw.baseVertex);
        primitive.vertexCount = draw.indexCount == 0 ? 0 : maxIndex + 1;
        records[i].firstIndex = draw.firstIndex;
        records[i].baseVertex = static_cast<uint32_t>(draw.baseVertex);
        records[i].materialIndex = draw.materialIndex;
        // 스킨드 geometry는 모두 OPAQUE로 빌드한다 (알파 테스트 후보 루프의 표 번호가 씬 표를 가리키므로, 결정 0075). 표시만 남긴다.
        records[i].flags = draw.pipeline == GpuScene::kMasked || draw.pipeline == GpuScene::kMaskedDoubleSided
            ? RayTracing::kGeometryFlagAlphaTested : 0u;
    }
    const uint64_t tableBytes = std::max<uint64_t>(records.size(), 1) * sizeof(RayTracing::GeometryRecord);
    mesh.rtTable = context.allocator->CreateBuffer(tableBytes, D3D12_HEAP_TYPE_UPLOAD, L"SkinnedMesh.RtGeometryTable");
    if (!mesh.rtTable)
    {
        return false;
    }
    void* mapped = nullptr;
    const D3D12_RANGE noRead{ 0, 0 };
    if (FAILED(mesh.rtTable.Get()->Map(0, &noRead, &mapped)))
    {
        return false;
    }
    std::memcpy(mapped, records.data(), records.size() * sizeof(RayTracing::GeometryRecord));
    mesh.rtTable.Get()->Unmap(0, nullptr);
    mesh.rtTableSrv = context.bindlessHeap->CreateStructuredBufferSrv(mesh.rtTable.Get(), 0,
        static_cast<uint32_t>(std::max<size_t>(records.size(), 1)), sizeof(RayTracing::GeometryRecord));
    mesh.rtIndexSrv = context.bindlessHeap->CreateRawBufferSrv(mesh.geometry->IndexBuffer(), 0, mesh.geometry->IndexBufferView().SizeInBytes);
    return true;
}

bool GpuSkinning::GetRtMesh(SkinnedMeshId meshId, RtMesh& out) const
{
    if (meshId >= m_meshes.size() || !m_meshes[meshId])
    {
        return false;
    }
    const Mesh& mesh = *m_meshes[meshId];
    out.geometryTableSrv = mesh.rtTableSrv;
    out.indexSrv = mesh.rtIndexSrv;
    out.materialSrv = mesh.geometry->MaterialBufferIndex();
    out.indexBuffer = mesh.geometry->IndexBufferView().BufferLocation;
    out.primitives = mesh.rtPrimitives;
    return true;
}

GpuSkinning::FrameInstanceView GpuSkinning::FrameInstance(uint32_t i) const
{
    FrameInstanceView view;
    if (i < m_frame.draws.size())
    {
        const FrameDraw& draw = m_frame.draws[i];
        view.id = draw.id;
        view.mesh = draw.mesh;
        view.offset = draw.offset;
        view.poseRevision = draw.poseRevision;
    }
    return view;
}

SkinnedMeshId GpuSkinning::LoadMesh(const GpuScene::Context& context, std::shared_ptr<const Asset::Scene> scene, SkinnedMeshLoadResult& result)
{
    result = {};
    const int64_t start = Clock::Now();
    if (!scene || scene->vertices.empty() || scene->skins.empty() || scene->skinVertices.empty())
    {
        Log::Error("Skinned mesh: the scene has no skinned primitives");
        return kInvalidSkinnedMesh;
    }
    if (scene->skins.size() > 1)
    {
        Log::Warning("Skinned mesh: {} skins, only skin 0 drives the palette", scene->skins.size());
    }

    auto mesh = std::make_unique<Mesh>();
    mesh->scene = scene;
    mesh->vertexCount = static_cast<uint32_t>(scene->vertices.size());
    mesh->jointCount = static_cast<uint32_t>(scene->skins[0].joints.size());

    // 관절 영향을 정점 순서로 펼친다. 스킨이 없는 primitive의 정점은 가중치 0 (셰이더가 바인드 정점을 그대로 쓴다).
    std::vector<Asset::SkinVertex> influences(mesh->vertexCount, Asset::SkinVertex{});
    std::vector<bool> covered(mesh->vertexCount, false);
    for (const Asset::Primitive& primitive : scene->primitives)
    {
        if (primitive.firstSkinVertex < 0)
        {
            continue;
        }
        const uint32_t first = static_cast<uint32_t>(primitive.firstSkinVertex);
        if (primitive.baseVertex + primitive.vertexCount > mesh->vertexCount || first + primitive.vertexCount > scene->skinVertices.size())
        {
            Log::Error("Skinned mesh: primitive skin range out of bounds");
            return kInvalidSkinnedMesh;
        }
        std::copy_n(scene->skinVertices.begin() + first, primitive.vertexCount, influences.begin() + primitive.baseVertex);
        std::fill_n(covered.begin() + primitive.baseVertex, primitive.vertexCount, true);
        mesh->skinRanges.push_back({ primitive.baseVertex, primitive.vertexCount, first });
    }
    mesh->hasUnskinned = std::find(covered.begin(), covered.end(), false) != covered.end();

    // 바인드 정점, 인덱스, 머티리얼, draw 목록은 씬 업로드 그대로 (BLAS는 M10-3).
    mesh->geometry = std::make_unique<GpuScene>();
    SceneUploadOptions uploadOptions;
    uploadOptions.rayTracing.enabled = false;
    SceneUploadStats uploadStats;
    if (!mesh->geometry->Upload(context, *scene, uploadOptions, uploadStats))
    {
        Log::Error("Skinned mesh: geometry upload failed");
        mesh->geometry->ReleaseTo(*context.releaseQueue, *context.bindlessHeap);
        return kInvalidSkinnedMesh;
    }

    const uint64_t influenceBytes = influences.size() * sizeof(Asset::SkinVertex);
    mesh->influences = context.allocator->CreateBuffer(influenceBytes, D3D12_HEAP_TYPE_DEFAULT, L"SkinnedMesh.Influences");
    if (!mesh->influences)
    {
        mesh->geometry->ReleaseTo(*context.releaseQueue, *context.bindlessHeap);
        return kInvalidSkinnedMesh;
    }
    {
        StagingUploader uploader(context.device, *context.allocator, *context.queue, *context.releaseQueue, *context.bindlessHeap);
        StagingUploader::Desc desc;
        desc.bufferCount = 1;
        desc.bufferBytes = influenceBytes;
        if (!uploader.Begin(desc, nullptr))
        {
            context.releaseQueue->Release(std::move(mesh->influences));
            mesh->geometry->ReleaseTo(*context.releaseQueue, *context.bindlessHeap);
            return kInvalidSkinnedMesh;
        }
        const StagingUploader::Region region = uploader.Allocate(influenceBytes, 16);
        std::memcpy(region.cpu, influences.data(), influenceBytes);
        // 버퍼는 COMMON에서 COPY_DEST로 암묵 승격하고 제출 뒤 COMMON으로 돌아간다 (GpuScene과 같다). 스키닝 패스는 거기서 SRV로 승격한다.
        uploader.List()->CopyBufferRegion(mesh->influences.Get(), 0, region.resource, region.offset, influenceBytes);
        uploader.Finish();
    }

    if (!CreateRtMesh(*mesh, context))
    {
        Log::Error("Skinned mesh: RT geometry table failed");
        if (mesh->rtTableSrv != 0xFFFFFFFFu) { context.bindlessHeap->Release(mesh->rtTableSrv); }
        if (mesh->rtIndexSrv != 0xFFFFFFFFu) { context.bindlessHeap->Release(mesh->rtIndexSrv); }
        if (mesh->rtTable) { context.releaseQueue->Release(std::move(mesh->rtTable)); }
        context.releaseQueue->Release(std::move(mesh->influences));
        mesh->geometry->ReleaseTo(*context.releaseQueue, *context.bindlessHeap);
        return kInvalidSkinnedMesh;
    }

    SkinnedMeshId id = kInvalidSkinnedMesh;
    for (size_t i = 0; i < m_meshes.size(); ++i)
    {
        if (!m_meshes[i])
        {
            id = static_cast<SkinnedMeshId>(i);
            break;
        }
    }
    if (id == kInvalidSkinnedMesh)
    {
        id = static_cast<SkinnedMeshId>(m_meshes.size());
        m_meshes.emplace_back();
    }

    result.loaded = true;
    result.id = id;
    result.vertices = mesh->vertexCount;
    result.joints = mesh->jointCount;
    result.draws = static_cast<uint32_t>(mesh->geometry->Draws().size());
    result.uploadMs = Clock::ToMilliseconds(Clock::Now() - start);
    Log::Info("Skinned mesh {}: {} vertices ({} skinned ranges{}), {} joints, {} draws, {} materials, influences {} bytes, upload {:.2f} ms",
        id, mesh->vertexCount, mesh->skinRanges.size(), mesh->hasUnskinned ? ", some unskinned" : "", mesh->jointCount, result.draws,
        uploadStats.materials, influenceBytes, result.uploadMs);
    m_meshes[id] = std::move(mesh);
    return id;
}

void GpuSkinning::UnloadMesh(SkinnedMeshId meshId, RHI::DeferredReleaseQueue& releaseQueue, RHI::DescriptorHeap& heap)
{
    if (meshId >= m_meshes.size() || !m_meshes[meshId])
    {
        return;
    }
    uint32_t orphans = 0;
    for (size_t id = 0; id < m_instances.size(); ++id)
    {
        if (m_instances[id].mesh == meshId)
        {
            DestroyInstance(static_cast<ProxyId>(id));
            ++orphans;
        }
    }
    if (orphans > 0)
    {
        Log::Warning("Skinned mesh {} unloaded with {} live proxies; they are no longer drawn", meshId, orphans);
    }
    Mesh& mesh = *m_meshes[meshId];
    heap.Release(mesh.rtTableSrv);
    heap.Release(mesh.rtIndexSrv);
    releaseQueue.Release(std::move(mesh.rtTable));
    mesh.geometry->ReleaseTo(releaseQueue, heap);
    releaseQueue.Release(std::move(mesh.influences));
    m_meshes[meshId].reset();
}

bool GpuSkinning::CreateInstance(ProxyId id, SkinnedMeshId meshId, RHI::DeferredReleaseQueue& releaseQueue)
{
    if (id == kInvalidProxyId || meshId >= m_meshes.size() || !m_meshes[meshId] || HasInstance(id))
    {
        Log::Error("Skinned proxy {}: invalid mesh {} or proxy already has an instance", id, meshId);
        return false;
    }
    const Mesh& mesh = *m_meshes[meshId];
    if (id >= m_instances.size())
    {
        m_instances.resize(static_cast<size_t>(id) + 1);
    }
    Instance& instance = m_instances[id];
    instance.mesh = meshId;
    instance.palette.assign(mesh.jointCount, Math::Mat4::Identity());
    instance.skinnedFrame = UINT64_MAX;
    instance.cutFrame = UINT64_MAX;
    instance.poseRevision = 1;

    uint32_t offset = 0;
    if (!AllocateRange(mesh.vertexCount, offset))
    {
        // 살아 있는 인스턴스(방금 만든 것 포함)를 모두 다시 놓을 크기로 키운다.
        const uint64_t needed = static_cast<uint64_t>(m_poolUsed) + mesh.vertexCount;
        uint64_t capacity = std::max<uint64_t>(m_poolCapacity == 0 ? kInitialPoolVertices : m_poolCapacity, kInitialPoolVertices);
        while (capacity < needed)
        {
            capacity *= 2;
        }
        instance.mesh = kInvalidSkinnedMesh; // GrowPools가 아직 자리 없는 이 인스턴스를 놓지 않게
        if (capacity > UINT32_MAX || !GrowPools(static_cast<uint32_t>(capacity), releaseQueue))
        {
            instance = {};
            return false;
        }
        instance.mesh = meshId;
        if (!AllocateRange(mesh.vertexCount, offset))
        {
            instance = {};
            return false;
        }
    }
    instance.offset = offset;
    return true;
}

void GpuSkinning::DestroyInstance(ProxyId id)
{
    if (!HasInstance(id))
    {
        return;
    }
    Instance& instance = m_instances[id];
    const Mesh* mesh = m_meshes[instance.mesh].get();
    if (mesh != nullptr)
    {
        ReleaseRange(instance.offset, mesh->vertexCount);
    }
    instance = {};
}

void GpuSkinning::SetPose(ProxyId id, std::span<const Math::Mat4> palette)
{
    if (!HasInstance(id))
    {
        return;
    }
    Instance& instance = m_instances[id];
    const size_t count = std::min(palette.size(), instance.palette.size());
    if (std::memcmp(instance.palette.data(), palette.data(), count * kMatrixBytes) != 0)
    {
        std::copy_n(palette.begin(), count, instance.palette.begin());
        ++instance.poseRevision;
    }
}

void GpuSkinning::MarkCut(ProxyId id, uint64_t frame)
{
    if (HasInstance(id))
    {
        m_instances[id].cutFrame = frame;
    }
}

uint32_t GpuSkinning::JointCount(SkinnedMeshId mesh) const
{
    return mesh < m_meshes.size() && m_meshes[mesh] ? m_meshes[mesh]->jointCount : 0;
}

void GpuSkinning::Prepare(uint64_t frame, std::span<const ProxyId> ids, RHI::UploadRing& uploadRing)
{
    const int64_t start = Clock::Now();
    m_frame.index = frame;
    m_frame.currentPool = static_cast<uint32_t>(frame % 2);
    m_frame.anyPrevious = false;
    m_frame.uploadResource = nullptr;
    m_frame.draws.clear();
    const bool verify = m_options.verifyFrame != 0 && frame == m_options.verifyFrame;
    m_frame.verifyPalettes.clear();

    uint64_t vertices = 0;
    for (const ProxyId id : ids)
    {
        FrameDraw draw;
        draw.id = id;
        if (!HasInstance(id) || !m_meshes[m_instances[id].mesh])
        {
            // 오브젝트 배열의 자리를 맞추려고 빈 항목을 남긴다 (그리지 않는다).
            m_frame.draws.push_back(draw);
            continue;
        }
        const Instance& instance = m_instances[id];
        const Mesh& mesh = *m_meshes[instance.mesh];
        draw.mesh = instance.mesh;
        draw.offset = instance.offset;
        draw.poseRevision = instance.poseRevision;
        draw.previousValid = m_options.skinnedMotion && instance.skinnedFrame != UINT64_MAX && instance.skinnedFrame + 1 == frame
            && instance.cutFrame != frame;
        m_frame.anyPrevious = m_frame.anyPrevious || draw.previousValid;
        if (m_options.mode == SkinningMode::Gpu)
        {
            const uint64_t bytes = instance.palette.size() * kMatrixBytes;
            const RHI::UploadRing::Allocation allocation = uploadRing.Allocate(bytes, 16);
            std::memcpy(allocation.cpu, instance.palette.data(), bytes);
            draw.palette = allocation.gpu;
            m_stats.uploadBytes += bytes;
        }
        else
        {
            // CPU 기준 구현으로 스키닝한 뒤 업로드 링에 복사한다 (비교 경로, 결정 0070). 두 단계를 따로 잰다.
            m_cpuScratch.resize(mesh.vertexCount);
            const int64_t skinStart = Clock::Now();
            SkinOnCpu(mesh, instance.palette, m_cpuScratch);
            const int64_t copyStart = Clock::Now();
            const uint64_t bytes = mesh.vertexCount * kVertexBytes;
            const RHI::UploadRing::Allocation allocation = uploadRing.Allocate(bytes, 16);
            std::memcpy(allocation.cpu, m_cpuScratch.data(), bytes);
            const int64_t copyEnd = Clock::Now();
            m_stats.cpuSkinTicks += copyStart - skinStart;
            m_stats.cpuCopyTicks += copyEnd - copyStart;
            draw.uploadOffset = allocation.offset;
            m_frame.uploadResource = allocation.resource;
            m_stats.uploadBytes += bytes;
        }
        if (verify)
        {
            m_frame.verifyPalettes.push_back(instance.palette);
        }
        vertices += mesh.vertexCount;
        if (draw.previousValid)
        {
            ++m_stats.previousValidFrames;
        }
        ++m_stats.instanceFrames;
        m_frame.draws.push_back(draw);
    }
    if (!m_frame.draws.empty())
    {
        ++m_stats.frames;
    }
    m_stats.vertexFrames += vertices;
    m_stats.prepareTicks += Clock::Now() - start;
}

GpuSkinning::FrameResources GpuSkinning::Declare(RG::RenderGraph& graph)
{
    FrameResources resources;
    if (m_frame.draws.empty() || !m_pools[0])
    {
        return resources;
    }
    const uint32_t current = m_frame.currentPool;
    RG::BufferDesc poolDesc;
    poolDesc.size = static_cast<uint64_t>(m_poolCapacity) * kVertexBytes;
    // 풀은 COMMON으로 import한다: 버퍼는 리스트 끝에서 COMMON으로 decay하고 다음 리스트에서 쓰는 상태로 암묵 승격한다 (결정 0027, 0071).
    resources.current = graph.ImportBuffer(current == 0 ? "SkinnedVertices0" : "SkinnedVertices1", m_pools[current].Get(), poolDesc);
    if (m_frame.anyPrevious)
    {
        resources.previous = graph.ImportBuffer(current == 0 ? "SkinnedVertices1" : "SkinnedVertices0", m_pools[1 - current].Get(), poolDesc);
    }

    const uint32_t instances = FrameInstances();
    if (m_options.mode == SkinningMode::Gpu)
    {
        graph.AddPass("Skinning", RG::PassType::Compute)
            .Write(resources.current, RG::Access::Uav)
            .Execute([this, instances](ID3D12GraphicsCommandList* list)
            {
                PIX_GPU_SCOPE(list, RHI::PixColor::Mesh, "Skinning (%u proxies)", instances);
                m_pass.Bind(list);
                const D3D12_GPU_VIRTUAL_ADDRESS pool = m_pools[m_frame.currentPool].GpuAddress();
                for (const FrameDraw& draw : m_frame.draws)
                {
                    if (draw.mesh == kInvalidSkinnedMesh)
                    {
                        continue;
                    }
                    const Mesh& mesh = *m_meshes[draw.mesh];
                    SkinningPass::Job job;
                    job.bindVertices = mesh.geometry->VertexBufferView().BufferLocation;
                    job.influences = mesh.influences.GpuAddress();
                    job.palette = draw.palette;
                    job.output = pool + static_cast<uint64_t>(draw.offset) * kVertexBytes;
                    job.vertexCount = mesh.vertexCount;
                    job.jointCount = mesh.jointCount;
                    // 프록시마다 출력 영역이 겹치지 않아 dispatch 사이에 UAV 배리어가 없다.
                    m_pass.Dispatch(list, job);
                }
            });
    }
    else
    {
        graph.AddPass("SkinningCopy", RG::PassType::Copy)
            .Write(resources.current, RG::Access::CopyDst)
            .Execute([this, instances](ID3D12GraphicsCommandList* list)
            {
                PIX_GPU_SCOPE(list, RHI::PixColor::Upload, "Skinning copy (%u proxies)", instances);
                ID3D12Resource* pool = m_pools[m_frame.currentPool].Get();
                for (const FrameDraw& draw : m_frame.draws)
                {
                    if (draw.mesh == kInvalidSkinnedMesh)
                    {
                        continue;
                    }
                    const uint64_t bytes = m_meshes[draw.mesh]->vertexCount * kVertexBytes;
                    list->CopyBufferRegion(pool, static_cast<uint64_t>(draw.offset) * kVertexBytes, m_frame.uploadResource, draw.uploadOffset, bytes);
                }
            });
    }

    // 이 프레임에 풀에 쓴 프록시: 다음 프레임은 이 자리를 앞 위치로 읽는다.
    for (const FrameDraw& draw : m_frame.draws)
    {
        if (draw.mesh != kInvalidSkinnedMesh)
        {
            m_instances[draw.id].skinnedFrame = m_frame.index;
        }
    }

    // 검사 프레임 (--skinning-verify N): 스키닝 결과를 readback으로 옮긴다. 비교는 제출 뒤 FinishFrame.
    if (!m_frame.verifyPalettes.empty())
    {
        uint64_t bytes = 0;
        for (const FrameDraw& draw : m_frame.draws)
        {
            if (draw.mesh != kInvalidSkinnedMesh)
            {
                bytes += m_meshes[draw.mesh]->vertexCount * kVertexBytes;
            }
        }
        m_frame.readback = m_allocator->CreateBuffer(bytes, D3D12_HEAP_TYPE_READBACK, L"SkinningVerifyReadback");
        m_frame.readbackBytes = bytes;
        if (m_frame.readback)
        {
            RG::BufferDesc readbackDesc;
            readbackDesc.size = bytes;
            const RG::ResourceHandle readback = graph.ImportBuffer("SkinningVerifyReadback", m_frame.readback.Get(), readbackDesc,
                RG::ImportState::Keep(D3D12_RESOURCE_STATE_COPY_DEST));
            ID3D12Resource* readbackResource = m_frame.readback.Get();
            graph.AddPass("SkinningVerifyCopy", RG::PassType::Copy, RG::PassFlags::NeverCull)
                .Read(resources.current, RG::Access::CopySrc)
                .Write(readback, RG::Access::CopyDst)
                .Execute([this, readbackResource](ID3D12GraphicsCommandList* list)
                {
                    ID3D12Resource* pool = m_pools[m_frame.currentPool].Get();
                    uint64_t destination = 0;
                    for (const FrameDraw& draw : m_frame.draws)
                    {
                        if (draw.mesh == kInvalidSkinnedMesh)
                        {
                            continue;
                        }
                        const uint64_t bytes = m_meshes[draw.mesh]->vertexCount * kVertexBytes;
                        list->CopyBufferRegion(readbackResource, destination, pool, static_cast<uint64_t>(draw.offset) * kVertexBytes, bytes);
                        destination += bytes;
                    }
                });
        }
    }
    return resources;
}

uint32_t GpuSkinning::RecordDraws(ID3D12GraphicsCommandList* list, const MeshPass& meshPass, D3D12_GPU_VIRTUAL_ADDRESS frameConstants,
    const MeshPass::ObjectBuffer& objects, std::span<ID3D12PipelineState* const> pipelines, Streams streams) const
{
    if (m_frame.draws.empty() || objects.count == 0 || pipelines.size() < GpuScene::kPipelineCount)
    {
        return 0;
    }
    list->SetGraphicsRootSignature(meshPass.RootSignature());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->SetGraphicsRootConstantBufferView(MeshPass::kRootFrameConstants, frameConstants);

    MeshPass::DrawConstants constants;
    constants.objectBufferIndex = objects.descriptorIndex;
    constants.objectBufferOffset = objects.byteOffset;
    constants.previousObjectOffset = objects.previousByteOffset;

    const uint32_t current = m_frame.currentPool;
    const uint32_t count = std::min<uint32_t>(objects.count, FrameInstances());
    ID3D12PipelineState* bound = nullptr;
    uint32_t draws = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        const FrameDraw& draw = m_frame.draws[i];
        if (draw.mesh == kInvalidSkinnedMesh)
        {
            continue;
        }
        const Mesh& mesh = *m_meshes[draw.mesh];
        D3D12_VERTEX_BUFFER_VIEW views[2];
        views[0] = PoolView(current, draw.offset, mesh.vertexCount);
        // 슬롯 1(앞 위치): 앞 프레임에 스키닝한 자리, 없으면 지금 자리 (스킨드 모션 0).
        views[1] = draw.previousValid ? PoolView(1 - current, draw.offset, mesh.vertexCount) : views[0];
        list->IASetVertexBuffers(0, streams == Streams::CurrentAndPrevious ? 2 : 1, views);
        list->IASetIndexBuffer(&mesh.geometry->IndexBufferView());
        constants.objectBase = i;
        constants.materialBufferIndex = mesh.geometry->MaterialBufferIndex();
        for (const GpuScene::Draw& primitive : mesh.geometry->Draws())
        {
            ID3D12PipelineState* pipeline = pipelines[primitive.pipeline];
            if (pipeline == nullptr)
            {
                continue;
            }
            if (pipeline != bound)
            {
                list->SetPipelineState(pipeline);
                bound = pipeline;
            }
            constants.materialIndex = primitive.materialIndex;
            list->SetGraphicsRoot32BitConstants(MeshPass::kRootDrawConstants, MeshPass::kDrawConstantCount, &constants, 0);
            list->DrawIndexedInstanced(primitive.indexCount, 1, primitive.firstIndex, primitive.baseVertex, 0);
            ++draws;
        }
    }
    return draws;
}

void GpuSkinning::FinishFrame(RHI::CommandQueue& queue, uint64_t fenceValue, RHI::DeferredReleaseQueue& releaseQueue)
{
    if (!m_frame.readback)
    {
        return;
    }
    queue.WaitForValue(fenceValue);
    const D3D12_RANGE readRange{ 0, static_cast<SIZE_T>(m_frame.readbackBytes) };
    void* mapped = nullptr;
    if (FAILED(m_frame.readback.Get()->Map(0, &readRange, &mapped)))
    {
        Log::Error("Skinning verify: readback Map failed");
        releaseQueue.Release(std::move(m_frame.readback));
        return;
    }
    const Asset::Vertex* gpu = static_cast<const Asset::Vertex*>(mapped);
    float maxPosition = 0.0f;
    float maxNormal = 0.0f;
    float maxTangent = 0.0f;
    float maxUv = 0.0f;
    uint64_t vertices = 0;
    size_t paletteIndex = 0;
    std::vector<Asset::Vertex> expected;
    for (const FrameDraw& draw : m_frame.draws)
    {
        if (draw.mesh == kInvalidSkinnedMesh)
        {
            continue;
        }
        const Mesh& mesh = *m_meshes[draw.mesh];
        expected.resize(mesh.vertexCount);
        SkinOnCpu(mesh, m_frame.verifyPalettes[paletteIndex++], expected);
        for (uint32_t v = 0; v < mesh.vertexCount; ++v)
        {
            const Asset::Vertex& a = gpu[vertices + v];
            const Asset::Vertex& b = expected[v];
            maxPosition = std::max(maxPosition, MaxAbsDiff(a.position, b.position, 3));
            maxNormal = std::max(maxNormal, MaxAbsDiff(a.normal, b.normal, 3));
            maxTangent = std::max(maxTangent, MaxAbsDiff(a.tangent, b.tangent, 4));
            maxUv = std::max(maxUv, MaxAbsDiff(a.uv, b.uv, 2));
        }
        vertices += mesh.vertexCount;
    }
    const D3D12_RANGE noWrite{ 0, 0 };
    m_frame.readback.Get()->Unmap(0, &noWrite);
    releaseQueue.Release(std::move(m_frame.readback));
    m_frame.readbackBytes = 0;

    const bool pass = maxPosition <= kPositionTolerance && maxNormal <= kDirectionTolerance && maxTangent <= kDirectionTolerance && maxUv == 0.0f;
    ++m_stats.verifyRuns;
    if (!pass)
    {
        ++m_stats.verifyFailures;
    }
    const std::string message = std::format("Skinning verify (frame {}, {}): {} proxies, {} vertices vs CPU reference: max |position| {:.3g} m, "
        "|normal| {:.3g}, |tangent| {:.3g}, |uv| {:.3g} -> {}", m_frame.index, SkinningModeName(m_options.mode), paletteIndex, vertices,
        maxPosition, maxNormal, maxTangent, maxUv, pass ? "PASS" : "FAIL");
    if (pass)
    {
        Log::Info("{}", message);
    }
    else
    {
        Log::Error("{}", message);
    }
}

void GpuSkinning::ReleaseAll(RHI::DeferredReleaseQueue& releaseQueue, RHI::DescriptorHeap& heap)
{
    for (size_t id = 0; id < m_meshes.size(); ++id)
    {
        UnloadMesh(static_cast<SkinnedMeshId>(id), releaseQueue, heap);
    }
    m_meshes.clear();
    m_instances.clear();
    ReleasePoolSrvs();
    for (RHI::GpuResource& pool : m_pools)
    {
        if (pool)
        {
            releaseQueue.Release(std::move(pool));
        }
    }
    if (m_frame.readback)
    {
        releaseQueue.Release(std::move(m_frame.readback));
    }
    m_frame = {};
    m_poolCapacity = 0;
    m_poolUsed = 0;
    m_free.clear();
}

void GpuSkinning::ReleasePoolsIfUnused(RHI::DeferredReleaseQueue& releaseQueue)
{
    for (const Instance& instance : m_instances)
    {
        if (instance.mesh != kInvalidSkinnedMesh)
        {
            return;
        }
    }
    ReleasePoolSrvs();
    for (RHI::GpuResource& pool : m_pools)
    {
        if (pool)
        {
            releaseQueue.Release(std::move(pool));
        }
    }
    m_poolCapacity = 0;
    m_poolUsed = 0;
    m_free.clear();
}

bool GpuSkinning::AllocateRange(uint32_t count, uint32_t& offset)
{
    // 처음 맞는 빈 구간 (프록시 생성·파괴는 드물다).
    for (size_t i = 0; i < m_free.size(); ++i)
    {
        if (m_free[i].count >= count)
        {
            offset = m_free[i].offset;
            m_free[i].offset += count;
            m_free[i].count -= count;
            if (m_free[i].count == 0)
            {
                m_free.erase(m_free.begin() + static_cast<std::ptrdiff_t>(i));
            }
            return true;
        }
    }
    if (static_cast<uint64_t>(m_poolUsed) + count <= m_poolCapacity)
    {
        offset = m_poolUsed;
        m_poolUsed += count;
        return true;
    }
    return false;
}

void GpuSkinning::ReleaseRange(uint32_t offset, uint32_t count)
{
    // 오프셋 순서로 넣고 이웃과 합친다. 끝에 닿으면 사용 끝을 줄인다.
    auto it = std::lower_bound(m_free.begin(), m_free.end(), offset, [](const FreeRange& range, uint32_t value) { return range.offset < value; });
    it = m_free.insert(it, FreeRange{ offset, count });
    if (it + 1 != m_free.end() && it->offset + it->count == (it + 1)->offset)
    {
        it->count += (it + 1)->count;
        m_free.erase(it + 1);
    }
    if (it != m_free.begin() && (it - 1)->offset + (it - 1)->count == it->offset)
    {
        (it - 1)->count += it->count;
        it = m_free.erase(it) - 1;
    }
    if (it->offset + it->count == m_poolUsed)
    {
        m_poolUsed = it->offset;
        m_free.erase(it);
    }
}

bool GpuSkinning::GrowPools(uint32_t capacity, RHI::DeferredReleaseQueue& releaseQueue)
{
    // 옛 풀은 지연 삭제 (앞 프레임들이 아직 읽고 있을 수 있다). 새 풀에는 앞 위치가 없으므로 모든 인스턴스의 앞 위치를 지운다.
    // 풀 SRV도 같이 놓는다 (디스크립터 인덱스는 Release한 프레임의 펜스 뒤에 다시 쓰인다).
    ReleasePoolSrvs();
    for (RHI::GpuResource& pool : m_pools)
    {
        if (pool)
        {
            releaseQueue.Release(std::move(pool));
        }
    }
    const uint64_t bytes = static_cast<uint64_t>(capacity) * kVertexBytes;
    static const wchar_t* const kNames[2] = { L"SkinnedVertices0", L"SkinnedVertices1" };
    for (uint32_t i = 0; i < 2; ++i)
    {
        m_pools[i] = m_allocator->CreateBuffer(bytes, D3D12_HEAP_TYPE_DEFAULT, kNames[i], RHI::Placement::Auto,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (!m_pools[i])
        {
            Log::Error("Skinned vertex pool: CreateBuffer({} bytes) failed", bytes);
            return false;
        }
        // 반사 hit가 스킨드 정점을 읽는 raw SRV (M10-3, 결정 0075).
        m_poolSrv[i] = m_heap->CreateRawBufferSrv(m_pools[i].Get(), 0, bytes);
    }
    m_poolCapacity = capacity;
    m_poolUsed = 0;
    m_free.clear();
    for (Instance& instance : m_instances)
    {
        if (instance.mesh == kInvalidSkinnedMesh)
        {
            continue;
        }
        instance.offset = m_poolUsed;
        m_poolUsed += m_meshes[instance.mesh]->vertexCount;
        instance.skinnedFrame = UINT64_MAX;
    }
    ++m_stats.poolGrows;
    m_stats.poolBytes = bytes;
    Log::Info("Skinned vertex pools: {} vertices x 2 ({:.2f} MiB each), {} vertices placed", capacity,
        static_cast<double>(bytes) / (1024.0 * 1024.0), m_poolUsed);
    return true;
}

void GpuSkinning::ReleasePoolSrvs()
{
    for (uint32_t& srv : m_poolSrv)
    {
        if (srv != 0xFFFFFFFFu)
        {
            m_heap->Release(srv);
            srv = 0xFFFFFFFFu;
        }
    }
}

D3D12_VERTEX_BUFFER_VIEW GpuSkinning::PoolView(uint32_t pool, uint32_t offset, uint32_t vertexCount) const
{
    D3D12_VERTEX_BUFFER_VIEW view;
    view.BufferLocation = m_pools[pool].GpuAddress() + static_cast<uint64_t>(offset) * kVertexBytes;
    view.SizeInBytes = static_cast<UINT>(static_cast<uint64_t>(vertexCount) * kVertexBytes);
    view.StrideInBytes = static_cast<UINT>(kVertexBytes);
    return view;
}

void GpuSkinning::SkinOnCpu(const Mesh& mesh, std::span<const Math::Mat4> palette, std::span<Asset::Vertex> out) const
{
    const std::span<const Asset::Vertex> bind(mesh.scene->vertices);
    if (mesh.hasUnskinned)
    {
        std::copy(bind.begin(), bind.end(), out.begin());
    }
    const std::span<const Asset::SkinVertex> influences(mesh.scene->skinVertices);
    for (const SkinRange& range : mesh.skinRanges)
    {
        Anim::SkinVertices(bind.subspan(range.baseVertex, range.vertexCount), influences.subspan(range.firstSkinVertex, range.vertexCount),
            palette, out.subspan(range.baseVertex, range.vertexCount));
    }
}
