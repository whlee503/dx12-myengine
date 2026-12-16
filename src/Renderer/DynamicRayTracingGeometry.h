#pragma once

#include "RHI/GpuAllocator.h"
#include "Renderer/RayTracingGeometry.h"

#include <cstdint>

// 동적 메시 프록시(ProxyMesh::Cube)의 BLAS와 hit 조회 표 (M9-5, 결정 0064).
//
// - 큐브 BLAS 하나를 모든 동적 인스턴스가 같이 쓴다 (캐릭터, 레벨 상자, 아이템, --scene-cubes). 인스턴스마다 다른 것은 트랜스폼과
//   색뿐이고, 색은 hit 셰이딩이 그 프레임의 동적 오브젝트 배열(래스터와 같은 배열)에서 읽는다 (InstanceID = 비트 23 | 배열 번호).
// - 정점·인덱스는 씬 BLAS와 같은 형식(Asset::Vertex 48 B, R32 인덱스)이라 빌드(RayTracingGeometry::Build)와 hit 조회
//   (RayTracingCommon.hlsli의 RtLoadGeometry, RtLoadTriangle)를 그대로 쓴다. 래스터 큐브(GpuMesh, 24 B 정점, R16 인덱스)와 같은
//   모양(CreateCubeMesh(0.5))에서 만든다. 1.3 KiB라 UPLOAD 힙에 두고 복사하지 않는다 (GENERIC_READ는 빌드 입력과 셰이더 읽기 상태를 담는다).
// - 머티리얼은 래스터 G-buffer(MeshDeferred.hlsl)와 같은 값: 오브젝트 색, roughness 0.6, metallic 0. 셰이더 상수로 둔다.
// - 수명은 씬과 같다: 씬 BLAS를 만든 LoadScene이 같이 만들고 UnloadScene이 지연 삭제로 놓는다 (씬 재로드 검사의 "내린 채" 상태가
//   처음과 같다). 빌드는 로드 때 그래프 밖에서 기다린다 (결정 0042, 0044와 같은 자리).
class DynamicRayTracingGeometry
{
public:
    DynamicRayTracingGeometry() = default;
    ~DynamicRayTracingGeometry();

    DynamicRayTracingGeometry(const DynamicRayTracingGeometry&) = delete;
    DynamicRayTracingGeometry& operator=(const DynamicRayTracingGeometry&) = delete;

    // 큐브 정점·인덱스 버퍼를 만들고 BLAS를 빌드한다 (compaction은 options대로). 실패하면 false (만든 것은 ReleaseTo로 놓는다).
    bool Build(const RayTracingGeometry::Context& context, const BlasBuildOptions& options, BlasBuildStats& stats);
    void ReleaseTo(RHI::DeferredReleaseQueue& queue, RHI::DescriptorHeap& heap);

    bool Built() const { return !m_geometry.Empty(); }
    // 큐브 BLAS의 GPU 주소 (모든 동적 인스턴스의 D3D12_RAYTRACING_INSTANCE_DESC::AccelerationStructure).
    D3D12_GPU_VIRTUAL_ADDRESS CubeBlas() const { return m_geometry.BlasAddress(0); }
    // hit 조회 표·정점·인덱스 SRV와 BLAS 버퍼 (TLAS 빌드 패스가 import한다).
    const RayTracingGeometry& Geometry() const { return m_geometry; }

private:
    RHI::GpuResource m_vertexBuffer;
    RHI::GpuResource m_indexBuffer;
    RayTracingGeometry m_geometry;
};
