#pragma once

#include "RHI/GpuAllocator.h"
#include "RHI/RHICommon.h"

#include <cstdint>

namespace RG
{
    class RenderGraph;
}

namespace RHI
{
    class DeferredReleaseQueue;
}

// 측정용 합성 그래프 (--graph-synthetic, M4-3, 결정 0028).
//
// 지금 프레임의 transient는 깊이 하나라 aliasing을 의미 있게 잴 수 없다. 그래서 M5 모양의 transient(G-buffer 렌더 타깃 3장,
// 합성용 깊이, SSAO 반해상도, HDR, 블룸 밉 체인 5단, LDR)와 값싼 패스(clear, 작은 dispatch, 복사)를 실제 프레임 그래프에 더한다.
// M5 패스를 구현한 것이 아니다: 셰이더는 입력을 평균해 쓰는 것 하나(shaders/Synthetic.hlsl)다.
//
// - 화면에 영향이 없다: back buffer와 실제 깊이를 건드리지 않는다. 마지막 패스("Synth.Output", NeverCull)가 LDR 한 텍셀을
//   그래프 밖 작은 버퍼(sink)로 복사해 사슬을 살려 둔다. 결과는 읽지 않는다.
// - 아무도 읽지 않는 "Synth.Debug" 패스를 하나 두어 culling도 지나게 한다 (그 transient는 메모리를 받지 않는다).
// - 패스 이름은 모두 "Synth."로 시작한다 (Renderer의 GPU 구간이 이것들을 "Synthetic" 하나로 묶는다).
class SyntheticGraph
{
public:
    bool Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator);
    // 프레임 그래프에 합성 transient와 패스를 더한다 (Mesh 뒤, UI 앞에서 부른다). 실행 람다는 graph의 뷰를 쓴다.
    void Declare(RG::RenderGraph& graph, uint32_t width, uint32_t height);
    // sink 버퍼를 놓는다 (지연 삭제).
    void Release(RHI::DeferredReleaseQueue& queue);

    static constexpr uint32_t kBloomMips = 5;

private:
    struct Constants
    {
        uint32_t src[4];
        uint32_t dst;
        uint32_t dstWidth;
        uint32_t dstHeight;
        uint32_t srcScale;
    };
    static constexpr uint32_t kConstantCount = sizeof(Constants) / 4;

    void Dispatch(ID3D12GraphicsCommandList* list, const Constants& constants) const;

    RHI::ComPtr<ID3D12RootSignature> m_rootSignature;
    RHI::ComPtr<ID3D12PipelineState> m_pipelineState;
    RHI::GpuResource m_sink;
};
