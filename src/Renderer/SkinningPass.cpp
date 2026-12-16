#include "Renderer/SkinningPass.h"

#include "Core/Log.h"
#include "Core/Paths.h"
#include "RHI/Resources.h"

#include <string>
#include <vector>

namespace
{
    enum RootParam : uint32_t
    {
        kRootConstants = 0,
        kRootBindVertices,
        kRootInfluences,
        kRootPalette,
        kRootOutput,
        kRootParamCount,
    };
    constexpr uint32_t kConstantCount = 4; // Skinning.hlsl SkinConstants
}

bool SkinningPass::Initialize(ID3D12Device* device)
{
    CD3DX12_ROOT_PARAMETER1 params[kRootParamCount];
    params[kRootConstants].InitAsConstants(kConstantCount, 0, 0, D3D12_SHADER_VISIBILITY_ALL);
    // 입력은 이 프레임의 기록이 실행되는 동안 바뀌지 않는다 (메시는 로드 뒤 고정, 팔레트는 업로드 링). 출력은 dispatch가 쓴다.
    params[kRootBindVertices].InitAsShaderResourceView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootInfluences].InitAsShaderResourceView(1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootPalette].InitAsShaderResourceView(2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootOutput].InitAsUnorderedAccessView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, D3D12_SHADER_VISIBILITY_ALL);
    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC desc;
    desc.Init_1_1(kRootParamCount, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE);

    RHI::ComPtr<ID3DBlob> blob;
    RHI::ComPtr<ID3DBlob> error;
    HRESULT hr = D3DX12SerializeVersionedRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_1, &blob, &error);
    if (FAILED(hr))
    {
        Log::Error("Root signature serialization (Skinning) failed: hr={} {}", RHI::HResultToString(hr),
            error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : std::string());
        return false;
    }
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
    if (FAILED(hr))
    {
        Log::Error("CreateRootSignature(Skinning) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rootSignature->SetName(L"SkinningRootSignature");

    const std::vector<uint8_t> cs = RHI::LoadShaderBytecode(Paths::ExecutableDir() / L"shaders" / L"Skinning.CSSkin.cso");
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
        Log::Error("CreateComputePipelineState(Skinning) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_pipelineState->SetName(L"SkinningPSO");
    return true;
}

void SkinningPass::Bind(ID3D12GraphicsCommandList* list) const
{
    list->SetComputeRootSignature(m_rootSignature.Get());
    list->SetPipelineState(m_pipelineState.Get());
}

void SkinningPass::Dispatch(ID3D12GraphicsCommandList* list, const Job& job) const
{
    if (job.vertexCount == 0 || job.jointCount == 0)
    {
        return;
    }
    const uint32_t constants[kConstantCount] = { job.vertexCount, job.jointCount, 0, 0 };
    list->SetComputeRoot32BitConstants(kRootConstants, kConstantCount, constants, 0);
    list->SetComputeRootShaderResourceView(kRootBindVertices, job.bindVertices);
    list->SetComputeRootShaderResourceView(kRootInfluences, job.influences);
    list->SetComputeRootShaderResourceView(kRootPalette, job.palette);
    list->SetComputeRootUnorderedAccessView(kRootOutput, job.output);
    list->Dispatch((job.vertexCount + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);
}
