#include "Renderer/DynamicRayTracingGeometry.h"

#include "Asset/SceneData.h"
#include "Core/Log.h"
#include "RHI/DeferredRelease.h"
#include "Renderer/Mesh.h"

#include <cstring>
#include <vector>

namespace
{
    // 래스터 큐브와 같은 모양 (Renderer::Initialize의 CreateCubeMesh(0.5f): 한 변 1 m, 면마다 정점 4개).
    constexpr float kCubeHalfExtent = 0.5f;

    bool WriteUpload(RHI::GpuResource& buffer, const void* data, uint64_t bytes)
    {
        void* mapped = nullptr;
        const D3D12_RANGE noRead{ 0, 0 };
        if (FAILED(buffer.Get()->Map(0, &noRead, &mapped)))
        {
            return false;
        }
        std::memcpy(mapped, data, bytes);
        buffer.Get()->Unmap(0, nullptr);
        return true;
    }
}

DynamicRayTracingGeometry::~DynamicRayTracingGeometry()
{
    if (m_vertexBuffer || m_indexBuffer)
    {
        Log::Warning("DynamicRayTracingGeometry destroyed without ReleaseTo");
    }
}

bool DynamicRayTracingGeometry::Build(const RayTracingGeometry::Context& context, const BlasBuildOptions& options, BlasBuildStats& stats)
{
    const MeshData cube = CreateCubeMesh(kCubeHalfExtent);
    std::vector<Asset::Vertex> vertices(cube.vertices.size());
    for (size_t i = 0; i < cube.vertices.size(); ++i)
    {
        Asset::Vertex& v = vertices[i];
        v = {};
        v.position[0] = cube.vertices[i].position.x;
        v.position[1] = cube.vertices[i].position.y;
        v.position[2] = cube.vertices[i].position.z;
        v.normal[0] = cube.vertices[i].normal.x;
        v.normal[1] = cube.vertices[i].normal.y;
        v.normal[2] = cube.vertices[i].normal.z;
        v.tangent[3] = 1.0f;
    }
    const std::vector<uint32_t> indices(cube.indices.begin(), cube.indices.end());
    const uint64_t vertexBytes = vertices.size() * sizeof(Asset::Vertex);
    const uint64_t indexBytes = indices.size() * sizeof(uint32_t);
    m_vertexBuffer = context.allocator->CreateBuffer(vertexBytes, D3D12_HEAP_TYPE_UPLOAD, L"RT.DynamicCubeVertices");
    m_indexBuffer = context.allocator->CreateBuffer(indexBytes, D3D12_HEAP_TYPE_UPLOAD, L"RT.DynamicCubeIndices");
    if (!m_vertexBuffer || !m_indexBuffer || !WriteUpload(m_vertexBuffer, vertices.data(), vertexBytes)
        || !WriteUpload(m_indexBuffer, indices.data(), indexBytes))
    {
        Log::Error("Ray tracing: failed to create the dynamic cube buffers");
        return false;
    }

    // 메시 하나, primitive 하나, 불투명 (알파 테스트 없음: 후보 루프에 들어오지 않는다).
    RayTracing::PrimitiveInput primitive;
    primitive.firstIndex = 0;
    primitive.indexCount = static_cast<uint32_t>(indices.size());
    primitive.baseVertex = 0;
    primitive.vertexCount = static_cast<uint32_t>(vertices.size());
    primitive.materialIndex = 0; // 쓰지 않는다 (색은 오브젝트 배열)
    const std::vector<RayTracing::PrimitiveInput> primitives{ primitive };
    const std::vector<RayTracing::MeshInput> meshes{ RayTracing::MeshInput{ 0, 1 } };
    const std::vector<uint32_t> objectMeshes{ 0 };
    const RayTracing::ScenePlan plan = RayTracing::PlanScene(primitives, meshes, objectMeshes, RayTracing::BlasGranularity::Mesh);

    RayTracingGeometry::SceneBuffers buffers;
    buffers.vertexBuffer = m_vertexBuffer.Get();
    buffers.vertexBytes = vertexBytes;
    buffers.vertexStride = sizeof(Asset::Vertex);
    buffers.indexBuffer = m_indexBuffer.Get();
    buffers.indexBytes = indexBytes;
    BlasBuildOptions buildOptions = options;
    buildOptions.granularity = RayTracing::BlasGranularity::Mesh;
    return m_geometry.Build(context, buffers, plan, primitives, buildOptions, stats) && stats.built;
}

void DynamicRayTracingGeometry::ReleaseTo(RHI::DeferredReleaseQueue& queue, RHI::DescriptorHeap& heap)
{
    m_geometry.ReleaseTo(queue, heap);
    queue.Release(std::move(m_vertexBuffer));
    queue.Release(std::move(m_indexBuffer));
    m_vertexBuffer.Reset();
    m_indexBuffer.Reset();
}
