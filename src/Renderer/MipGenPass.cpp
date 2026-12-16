#include "Renderer/MipGenPass.h"

#include "Core/Log.h"
#include "Core/Paths.h"
#include "RHI/DescriptorHeap.h"
#include "RHI/Resources.h"
#include "RenderGraph/RenderGraph.h"

#include <algorithm>
#include <string>
#include <vector>

namespace
{
    constexpr uint32_t kThreadGroupSize = 8; // MipGen.hlsl numthreads

    uint32_t MipSize(uint32_t size, uint32_t mip)
    {
        return std::max(1u, size >> mip);
    }
}

bool MipGenPass::Initialize(ID3D12Device* device)
{
    CD3DX12_ROOT_PARAMETER1 params[1];
    params[0].InitAsConstants(kConstantCount, 0, 0, D3D12_SHADER_VISIBILITY_ALL);
    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC desc;
    desc.Init_1_1(1, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED);

    RHI::ComPtr<ID3DBlob> blob;
    RHI::ComPtr<ID3DBlob> error;
    HRESULT hr = D3DX12SerializeVersionedRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_1, &blob, &error);
    if (FAILED(hr))
    {
        Log::Error("Root signature serialization (MipGen) failed: hr={} {}", RHI::HResultToString(hr),
            error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : std::string());
        return false;
    }
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
    if (FAILED(hr))
    {
        Log::Error("CreateRootSignature(MipGen) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rootSignature->SetName(L"MipGenRootSignature");

    const std::vector<uint8_t> cs = RHI::LoadShaderBytecode(Paths::ExecutableDir() / L"shaders" / L"MipGen.CSMain.cso");
    if (cs.empty())
    {
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature = m_rootSignature.Get();
    psoDesc.CS = { cs.data(), cs.size() };
    hr = device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&m_pipelineState));
    if (FAILED(hr))
    {
        Log::Error("CreateComputePipelineState(MipGen) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_pipelineState->SetName(L"MipGenPSO");
    return true;
}

void MipGenPass::Declare(RG::RenderGraph& graph, RHI::DescriptorHeap& heap, std::span<const Job> jobs,
    std::span<const RG::ResourceHandle> textures, Stats& stats)
{
    if (!m_jobs.empty())
    {
        Log::Fatal("MipGenPass::Declare called again before ReleaseDescriptors");
    }
    m_jobs.assign(jobs.begin(), jobs.end());
    m_firstDescriptor.assign(jobs.size(), RHI::DescriptorHeap::kInvalidIndex);

    // 텍스처마다 디스크립터 [SRV 밉 0 .. n-2][UAV 밉 1 .. n-1].
    uint32_t maxMips = 1;
    for (size_t i = 0; i < m_jobs.size(); ++i)
    {
        const Job& job = m_jobs[i];
        maxMips = std::max(maxMips, job.mipCount);
        if (job.mipCount > 1)
        {
            const uint32_t span = job.mipCount - 1;
            const uint32_t first = heap.Allocate(2 * span);
            m_firstDescriptor[i] = first;
            const DXGI_FORMAT srvFormat = job.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
            for (uint32_t mip = 1; mip < job.mipCount; ++mip)
            {
                heap.WriteTexture2DSrv(first + mip - 1, job.texture, srvFormat, 1, mip - 1);
                heap.WriteTexture2DUav(first + span + mip - 1, job.texture, DXGI_FORMAT_R8G8B8A8_UNORM, mip);
            }
            stats.descriptors += 2 * span;
        }
    }

    // 단계 L: 모든 텍스처의 밉 L−1 → 밉 L. 방금 쓴 밉이 다음 단계의 원본이 된다 (그래프가 UAV → 읽기 전이를 넣는다).
    for (uint32_t mip = 1; mip < maxMips; ++mip)
    {
        RG::PassBuilder pass = graph.AddPass("MipGen", RG::PassType::Compute);
        for (size_t i = 0; i < m_jobs.size(); ++i)
        {
            if (mip >= m_jobs[i].mipCount)
            {
                continue;
            }
            pass.Read(textures[i], RG::Access::SrvNonPixel, RG::SubresourceRange::Mip(static_cast<uint16_t>(mip - 1)))
                .Write(textures[i], RG::Access::Uav, RG::SubresourceRange::Mip(static_cast<uint16_t>(mip)));
            ++stats.dispatches;
        }
        pass.Execute([this, mip](ID3D12GraphicsCommandList* list) { RecordLevel(list, mip); });
    }
}

void MipGenPass::RecordLevel(ID3D12GraphicsCommandList* list, uint32_t mip) const
{
    list->SetComputeRootSignature(m_rootSignature.Get());
    list->SetPipelineState(m_pipelineState.Get());
    for (size_t i = 0; i < m_jobs.size(); ++i)
    {
        const Job& job = m_jobs[i];
        if (mip >= job.mipCount)
        {
            continue;
        }
        const uint32_t span = job.mipCount - 1;
        Constants constants{};
        constants.srcIndex = m_firstDescriptor[i] + mip - 1;
        constants.dstIndex = m_firstDescriptor[i] + span + mip - 1;
        constants.srcWidth = MipSize(job.width, mip - 1);
        constants.srcHeight = MipSize(job.height, mip - 1);
        constants.dstWidth = MipSize(job.width, mip);
        constants.dstHeight = MipSize(job.height, mip);
        constants.srgb = job.srgb ? 1u : 0u;
        list->SetComputeRoot32BitConstants(0, kConstantCount, &constants, 0);
        list->Dispatch((constants.dstWidth + kThreadGroupSize - 1) / kThreadGroupSize,
            (constants.dstHeight + kThreadGroupSize - 1) / kThreadGroupSize, 1);
    }
}

void MipGenPass::ReleaseDescriptors(RHI::DescriptorHeap& heap)
{
    for (size_t i = 0; i < m_jobs.size(); ++i)
    {
        if (m_firstDescriptor[i] != RHI::DescriptorHeap::kInvalidIndex)
        {
            heap.Release(m_firstDescriptor[i], 2 * (m_jobs[i].mipCount - 1));
        }
    }
    m_jobs.clear();
    m_firstDescriptor.clear();
}
