#pragma once

#include "RHI/RHICommon.h"
#include "Renderer/SceneView.h"

#include <cstdint>
#include <span>

class GpuMesh;
class GpuScene;

// 메시 패스의 루트 시그니처와 PSO, 그리기 기록.
//
// 루트 시그니처 (shaders/MeshCommon.hlsli와 맞춘다, 결정 0018. M1의 모양은 결정 0007)
//   0: 루트 CBV  b0  프레임 상수 (업로드 링 주소)
//   1: 루트 상수 b1  DrawConstants (DWORD 6개. 여섯째는 앞 world 행렬 배열의 위치, M9-1 결정 0051)
//   static sampler s0~s3
// 플래그 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED. 버퍼와 텍스처는 셰이더가 ResourceDescriptorHeap[index]로 읽는다.
// 기록하기 전에 bindless 힙이 SetDescriptorHeaps로 묶여 있어야 한다 (Renderer가 프레임 시작에 묶는다).
class MeshPass
{
public:
    enum RootParam : uint32_t
    {
        kRootFrameConstants = 0,
        kRootDrawConstants = 1,
        kRootParamCount,
    };

    // 루트 상수. HLSL DrawConstants와 같은 배치다.
    struct DrawConstants
    {
        uint32_t objectBufferIndex = UINT32_MAX;
        uint32_t objectBufferOffset = 0;
        uint32_t objectBase = 0;
        uint32_t materialBufferIndex = UINT32_MAX;
        uint32_t materialIndex = UINT32_MAX;
        // 앞 world 행렬 배열(Math::Mat4, 64 B)의 바이트 오프셋 (objectBufferIndex와 같은 버퍼, M9-1 결정 0051). 오브젝트 모션을 쓰는
        // 동적 메시 PSO만 읽는다.
        uint32_t previousObjectOffset = UINT32_MAX;
    };
    static constexpr uint32_t kDrawConstantCount = sizeof(DrawConstants) / 4;
    static_assert(kDrawConstantCount == 6, "HLSL DrawConstants와 크기가 같아야 한다");

    // 오브젝트 배열의 위치. bindless 인덱스(업로드 링 전체를 덮는 ByteAddressBuffer SRV)와 그 안의 바이트 오프셋.
    struct ObjectBuffer
    {
        uint32_t descriptorIndex = UINT32_MAX;
        uint32_t byteOffset = 0;
        uint32_t count = 0;
        // 같은 버퍼 안의 앞 world 행렬 배열 (count개, 오브젝트와 같은 순서). 올리지 않았으면 UINT32_MAX (M9-1, 결정 0051).
        uint32_t previousByteOffset = UINT32_MAX;
    };

    // 프레임 상수. HLSL FrameConstants와 같은 배치다.
    struct FrameConstants
    {
        Math::Mat4 viewProjection;
        Math::Vec3 lightDirection;
        float time = 0.0f;
        // GPU 부하 조절 (SceneView::pixelShaderIterations).
        uint32_t pixelShaderIterations = 0;
        uint32_t padding[3] = {};
        // 모션 벡터 (M5-4, 결정 0039). G-buffer 패스가 모션 벡터를 함께 쓸 때(--motion-vectors gbuffer)만 읽는다.
        // jitter 없는 지금 viewProjection과 앞 프레임 viewProjection.
        Math::Mat4 motionViewProjection;
        Math::Mat4 previousViewProjection;
    };
    static_assert(sizeof(FrameConstants) == 224, "HLSL FrameConstants와 크기가 같아야 한다");

    // 셰이더는 실행 파일 옆 shaders/에서 읽는다 (빌드할 때 dxc로 컴파일한 .cso).
    bool Initialize(ID3D12Device* device, DXGI_FORMAT rtvFormat, DXGI_FORMAT dsvFormat);

    // 렌더 타깃, 뷰포트, 클리어는 호출한 쪽이 한다. 오브젝트가 0개면 아무것도 기록하지 않는다.
    void Record(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS frameConstants, const ObjectBuffer& objects,
        MeshDrawMode mode, const GpuMesh& mesh) const;
    // 같은 기록을 다른 PSO(이 루트 시그니처, MeshVertex 입력)로 한다. 씬과 한 패스에 그리는 동적 메시 프록시(큐브)의 G-buffer,
    // 섀도우 깊이, 오브젝트 모션 패스가 쓴다 (M9-1, 결정 0050). objects.previousByteOffset을 루트 상수로 넘긴다.
    void Record(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS frameConstants, const ObjectBuffer& objects,
        MeshDrawMode mode, const GpuMesh& mesh, ID3D12PipelineState* pipeline) const;

    // glTF 씬 (shaders/Scene.hlsl). objects는 씬 프록시 배열(ProxyMesh::Scene)을 올린 자리다. draw마다 objectBase,
    // materialBufferIndex, materialIndex(루트 상수 오프셋 2~4)를 넣는다. objectBase는 objectSlots[draw.objectIndex]
    // (씬 오브젝트 번호 → 프록시 배열 안의 자리, SceneProxyTable::SceneSlots)이고, 자리가 없으면 그 draw는 건너뛴다.
    // PSO는 GpuScene::Pipeline 순서로 바꾼다 (draw 목록이 그 순서로 정렬되어 있다). 돌려주는 값은 기록한 draw 수.
    uint32_t RecordScene(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS frameConstants, const ObjectBuffer& objects,
        std::span<const uint32_t> objectSlots, const GpuScene& scene) const;
    // 같은 기록을 다른 PSO 넷(GpuScene::Pipeline 순서, 이 루트 시그니처로 만든 것)으로 한다. G-buffer 패스가 쓴다 (M5-1).
    uint32_t RecordScene(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS frameConstants, const ObjectBuffer& objects,
        std::span<const uint32_t> objectSlots, const GpuScene& scene, std::span<ID3D12PipelineState* const> pipelines) const;

    // G-buffer PSO가 같은 루트 시그니처를 쓴다 (DeferredPasses).
    ID3D12RootSignature* RootSignature() const { return m_rootSignature.Get(); }

private:
    bool CreateRootSignature(ID3D12Device* device);
    bool CreateScenePipelines(ID3D12Device* device, DXGI_FORMAT rtvFormat, DXGI_FORMAT dsvFormat);

    RHI::ComPtr<ID3D12RootSignature> m_rootSignature;
    RHI::ComPtr<ID3D12PipelineState> m_pipelineState;
    // GpuScene::Pipeline 순서: 불투명, 불투명 양면, 알파 테스트, 알파 테스트 양면.
    RHI::ComPtr<ID3D12PipelineState> m_scenePipelines[4];
};
