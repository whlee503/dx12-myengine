#pragma once

#include "RHI/RHICommon.h"

#include "RenderGraph/RenderGraphTypes.h"

#include <cstdint>
#include <span>
#include <vector>

namespace RHI
{
    class DescriptorHeap;
}

namespace RG
{
    class RenderGraph;
}

// compute로 밉을 만드는 패스 (결정 0019). 셰이더: shaders/MipGen.hlsl
//
// 텍스처 여러 장을 밉 단계 순서로 처리한다. 단계 L에서 모든 텍스처의 밉 L을 dispatch한다. 텍스처마다 밉을 끝까지 만드는
// 순서보다 배리어 묶음 수(직렬화 지점)가 텍스처 수에 비례하지 않는다.
//
// M4-3부터 로드 그래프의 패스다 (Declare). 단계 L마다 패스 "MipGen" 하나가 모든 텍스처의 밉 L−1을 읽고(SrvNonPixel) 밉 L에
// 쓴다(Uav). 배리어(서브리소스 단위 전이)는 그래프가 넣는다. 손으로 넣던 배리어 코드는 없앴다.
//
// 상태 (그래프의 import 상태로 표현한다, GpuScene)
// - 들어올 때: 모든 서브리소스가 COPY_DEST, 밉 0은 내용이 복사된 상태 (같은 command list 안).
// - 나갈 때: 모든 서브리소스가 NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE (kSceneTextureState).
//
// 디스크립터: 텍스처마다 2 × (밉 수 − 1)개를 bindless 힙에서 연속으로 받는다 (원본 SRV, 대상 UAV). Declare에서 받고,
// 그래프를 실행한 뒤 ReleaseDescriptors로 놓는다. 지연 삭제 큐가 이 list의 펜스 값 뒤에 할당기로 돌려준다.
// 실행하기 전에 bindless 힙이 SetDescriptorHeaps로 묶여 있어야 한다.
class MipGenPass
{
public:
    struct Job
    {
        ID3D12Resource* texture = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t mipCount = 0;
        // 리소스가 R8G8B8A8_TYPELESS이고 sRGB로 다룬다. false면 R8G8B8A8_UNORM 리소스.
        bool srgb = false;
    };

    struct Stats
    {
        uint64_t dispatches = 0;
        uint64_t barrierBatches = 0;
        uint64_t barriers = 0;
        uint64_t descriptors = 0;
    };

    bool Initialize(ID3D12Device* device);

    // 그래프에 밉 단계마다 패스 하나를 선언한다. textures[i]는 jobs[i].texture를 import한 핸들이다. 실행 람다가 이 객체의 상태(일감,
    // 디스크립터)를 쓰므로 그래프를 실행하고 ReleaseDescriptors를 부를 때까지 다시 Declare하지 않는다.
    void Declare(RG::RenderGraph& graph, RHI::DescriptorHeap& heap, std::span<const Job> jobs,
        std::span<const RG::ResourceHandle> textures, Stats& stats);
    // Declare에서 받은 디스크립터를 놓는다 (그래프 실행 뒤).
    void ReleaseDescriptors(RHI::DescriptorHeap& heap);

private:
    struct Constants
    {
        uint32_t srcIndex;
        uint32_t dstIndex;
        uint32_t srcWidth;
        uint32_t srcHeight;
        uint32_t dstWidth;
        uint32_t dstHeight;
        uint32_t srgb;
    };
    static constexpr uint32_t kConstantCount = sizeof(Constants) / 4;

    void RecordLevel(ID3D12GraphicsCommandList* list, uint32_t mip) const;

    RHI::ComPtr<ID3D12RootSignature> m_rootSignature;
    RHI::ComPtr<ID3D12PipelineState> m_pipelineState;
    // Declare한 일감과 텍스처마다의 첫 디스크립터 (ReleaseDescriptors까지)
    std::vector<Job> m_jobs;
    std::vector<uint32_t> m_firstDescriptor;
};
