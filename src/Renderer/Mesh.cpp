#include "Renderer/Mesh.h"

#include "Core/Log.h"
#include "RHI/DeferredRelease.h"
#include "RHI/UploadRing.h"

#include <cstring>
#include <string>

MeshData CreateCubeMesh(float halfExtent)
{
    struct Face
    {
        Math::Vec3 normal;
        // 바깥에서 이 면을 볼 때의 위쪽.
        Math::Vec3 up;
    };
    constexpr Face kFaces[] = {
        { { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } },
        { { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f } },
        { { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
        { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
        { { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
        { { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, -1.0f } },
    };

    MeshData mesh;
    mesh.vertices.reserve(24);
    mesh.indices.reserve(36);
    for (const Face& face : kFaces)
    {
        // 왼손 좌표계에서 시선이 forward, 위가 up이면 오른쪽은 Cross(up, forward)다. 시선은 -normal.
        const Math::Vec3 right = Math::Cross(face.up, -face.normal);
        const Math::Vec3 center = face.normal * halfExtent;
        const Math::Vec3 r = right * halfExtent;
        const Math::Vec3 u = face.up * halfExtent;

        const uint16_t base = static_cast<uint16_t>(mesh.vertices.size());
        // 왼쪽 위, 오른쪽 위, 오른쪽 아래, 왼쪽 아래. 바깥에서 보면 시계 방향이다.
        mesh.vertices.push_back({ center - r + u, face.normal });
        mesh.vertices.push_back({ center + r + u, face.normal });
        mesh.vertices.push_back({ center + r - u, face.normal });
        mesh.vertices.push_back({ center - r - u, face.normal });
        const uint16_t quad[] = { 0, 1, 2, 0, 2, 3 };
        for (const uint16_t index : quad)
        {
            mesh.indices.push_back(static_cast<uint16_t>(base + index));
        }
    }
    return mesh;
}

bool GpuMesh::Upload(RHI::GpuAllocator& allocator, ID3D12GraphicsCommandList* list, RHI::UploadRing& ring, const MeshData& data, const wchar_t* name)
{
    const uint64_t vertexBytes = data.vertices.size() * sizeof(MeshVertex);
    const uint64_t indexBytes = data.indices.size() * sizeof(uint16_t);

    m_vertexBuffer = allocator.CreateBuffer(vertexBytes, D3D12_HEAP_TYPE_DEFAULT, (std::wstring(name) + L".VB").c_str());
    m_indexBuffer = allocator.CreateBuffer(indexBytes, D3D12_HEAP_TYPE_DEFAULT, (std::wstring(name) + L".IB").c_str());
    if (!m_vertexBuffer || !m_indexBuffer)
    {
        return false;
    }

    const RHI::UploadRing::Allocation vertexSource = ring.Allocate(vertexBytes, 16);
    std::memcpy(vertexSource.cpu, data.vertices.data(), vertexBytes);
    const RHI::UploadRing::Allocation indexSource = ring.Allocate(indexBytes, 16);
    std::memcpy(indexSource.cpu, data.indices.data(), indexBytes);

    list->CopyBufferRegion(m_vertexBuffer.Get(), 0, vertexSource.resource, vertexSource.offset, vertexBytes);
    list->CopyBufferRegion(m_indexBuffer.Get(), 0, indexSource.resource, indexSource.offset, indexBytes);

    m_vbv.BufferLocation = m_vertexBuffer.GpuAddress();
    m_vbv.SizeInBytes = static_cast<UINT>(vertexBytes);
    m_vbv.StrideInBytes = sizeof(MeshVertex);
    m_ibv.BufferLocation = m_indexBuffer.GpuAddress();
    m_ibv.SizeInBytes = static_cast<UINT>(indexBytes);
    m_ibv.Format = DXGI_FORMAT_R16_UINT;
    m_indexCount = static_cast<uint32_t>(data.indices.size());
    return true;
}

void GpuMesh::ReleaseTo(RHI::DeferredReleaseQueue& queue)
{
    queue.Release(std::move(m_vertexBuffer));
    queue.Release(std::move(m_indexBuffer));
    m_vbv = {};
    m_ibv = {};
    m_indexCount = 0;
}
