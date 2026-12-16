#pragma once

#include "RHI/RHICommon.h"

#include <cstdint>

// compute 스키닝 패스의 루트 시그니처·PSO와 dispatch 기록 (M10-2, 결정 0070). 셰이더: shaders/Skinning.hlsl
//
// 루트 시그니처에 디스크립터 테이블이 없다. 입력 셋(바인드 정점, 관절 영향, 팔레트)은 루트 SRV, 출력은 루트 UAV로 GPU 주소만
// 넘긴다. 그래서 프록시마다 디스크립터를 만들지 않고, 풀 안의 자리는 주소 오프셋으로 가리킨다.
//
// 상태: 입력 버퍼는 COMMON에서 SRV로 암묵 승격하는 DEFAULT 버퍼(메시)나 업로드 링(GENERIC_READ)이다. 출력은 기록할 때
// UNORDERED_ACCESS여야 한다 (render graph가 풀 버퍼를 Uav로 선언해 맞춘다). 여러 dispatch가 서로 다른 출력 영역에 쓰므로
// 그 사이에 UAV 배리어가 필요 없다.
//
// GpuSkinning(렌더러)과 GPU 스키닝 대 CPU 기준 테스트(tests/SkinningGpuTests.cpp)가 같이 쓴다.
class SkinningPass
{
public:
    static constexpr uint32_t kThreadGroupSize = 64; // CSSkin numthreads

    struct Job
    {
        D3D12_GPU_VIRTUAL_ADDRESS bindVertices = 0; // Asset::Vertex × vertexCount
        D3D12_GPU_VIRTUAL_ADDRESS influences = 0;   // Asset::SkinVertex × vertexCount
        D3D12_GPU_VIRTUAL_ADDRESS palette = 0;      // Math::Mat4 × jointCount (16 B 정렬)
        D3D12_GPU_VIRTUAL_ADDRESS output = 0;       // Asset::Vertex × vertexCount
        uint32_t vertexCount = 0;
        uint32_t jointCount = 0;
    };

    // 셰이더는 실행 파일 옆 shaders/Skinning.CSSkin.cso.
    bool Initialize(ID3D12Device* device);
    // 루트 시그니처와 PSO를 묶는다. 같은 리스트에서 Dispatch를 여러 번 부르기 전에 한 번.
    void Bind(ID3D12GraphicsCommandList* list) const;
    void Dispatch(ID3D12GraphicsCommandList* list, const Job& job) const;

    ID3D12PipelineState* Pipeline() const { return m_pipelineState.Get(); }

private:
    RHI::ComPtr<ID3D12RootSignature> m_rootSignature;
    RHI::ComPtr<ID3D12PipelineState> m_pipelineState;
};
