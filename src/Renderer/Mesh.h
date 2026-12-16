#pragma once

#include "Math/Vector.h"
#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"

#include <cstdint>
#include <vector>

namespace RHI
{
    class DeferredReleaseQueue;
    class UploadRing;
}

struct MeshVertex
{
    Math::Vec3 position;
    Math::Vec3 normal;
};

// CPU 쪽 메시 데이터. M1은 절차적으로 만든다. glTF는 M2.
struct MeshData
{
    std::vector<MeshVertex> vertices;
    std::vector<uint16_t> indices;
};

// 원점 중심, 한 변이 2 * halfExtent인 큐브. 면마다 정점 4개(면 노멀)라 24정점, 36인덱스.
// 바깥에서 볼 때 시계 방향이 앞면이다 (D3D 기본 FrontCounterClockwise = FALSE).
MeshData CreateCubeMesh(float halfExtent);

// DEFAULT 힙의 정점/인덱스 버퍼.
class GpuMesh
{
public:
    // 정점과 인덱스를 업로드 링에 쓰고, DEFAULT 힙 버퍼로 복사하는 명령을 list에 기록한다.
    // 링 영역은 호출한 쪽이 이 list를 제출한 뒤 UploadRing::Commit으로 그 펜스 값에 묶는다.
    // 버퍼는 COMMON으로 만들어지고, 복사에서 COPY_DEST로, 그리기에서 VERTEX_AND_CONSTANT_BUFFER / INDEX_BUFFER로
    // 암묵적으로 승격된다. ExecuteCommandLists가 끝나면 COMMON으로 돌아가므로(버퍼의 decay) 배리어가 필요 없다.
    // 버퍼는 allocator로 만든다. 메시를 버릴 때 GPU가 아직 그릴 수 있으면 ReleaseTo로 지연 삭제 큐에 넘긴다.
    bool Upload(RHI::GpuAllocator& allocator, ID3D12GraphicsCommandList* list, RHI::UploadRing& ring, const MeshData& data, const wchar_t* name);

    // 버퍼를 지연 삭제 큐로 넘기고 비운다.
    void ReleaseTo(RHI::DeferredReleaseQueue& queue);

    const D3D12_VERTEX_BUFFER_VIEW& VertexBufferView() const { return m_vbv; }
    const D3D12_INDEX_BUFFER_VIEW& IndexBufferView() const { return m_ibv; }
    uint32_t IndexCount() const { return m_indexCount; }
    uint64_t UploadedBytes() const { return m_vbv.SizeInBytes + static_cast<uint64_t>(m_ibv.SizeInBytes); }

private:
    RHI::GpuResource m_vertexBuffer;
    RHI::GpuResource m_indexBuffer;
    D3D12_VERTEX_BUFFER_VIEW m_vbv{};
    D3D12_INDEX_BUFFER_VIEW m_ibv{};
    uint32_t m_indexCount = 0;
};
