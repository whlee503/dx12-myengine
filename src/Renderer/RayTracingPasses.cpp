#include "Renderer/RayTracingPasses.h"

#include "Core/Log.h"
#include "Core/Paths.h"
#include "RHI/DeferredRelease.h"
#include "RHI/Resources.h"

#include <string>
#include <utility>
#include <vector>

namespace
{
    enum RootParam : uint32_t
    {
        kRootConstants = 0, // b0 루트 CBV
        kRootResources = 1, // b1 루트 상수 (M6-4)
        kRootParamCount,
    };

    std::vector<uint8_t> LoadShader(const std::wstring& name)
    {
        return RHI::LoadShaderBytecode(Paths::ExecutableDir() / L"shaders" / (name + L".cso"));
    }

    // 합성 PSO의 HDR 포맷 순서 (HdrFormat 순서: RGBA16F, R11G11B10F).
    constexpr DXGI_FORMAT kHdrFormats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC FullscreenDesc(ID3D12RootSignature* rootSignature, const std::vector<uint8_t>& vs,
        const std::vector<uint8_t>& ps, DXGI_FORMAT rtvFormat)
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = rootSignature;
        desc.VS = { vs.data(), vs.size() };
        desc.PS = { ps.data(), ps.size() };
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.SampleMask = UINT_MAX;
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.DepthStencilState.DepthEnable = FALSE;
        desc.DepthStencilState.StencilEnable = FALSE;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = rtvFormat;
        desc.SampleDesc.Count = 1;
        return desc;
    }
}

bool RayTracingPasses::Initialize(ID3D12Device* device, DXGI_FORMAT backBufferRtvFormat)
{
    if (!CreateRootSignature(device))
    {
        return false;
    }
    const std::vector<uint8_t> vs = LoadShader(L"DeferredLighting.VSFullscreen");
    const std::vector<uint8_t> ps = LoadShader(L"RayTracingDebug.PSRtGeometry");
    if (vs.empty() || ps.empty())
    {
        return false;
    }
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = FullscreenDesc(m_rootSignature.Get(), vs, ps, backBufferRtvFormat);
    const HRESULT hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_geometryViewPipeline));
    if (FAILED(hr))
    {
        Log::Error("CreateGraphicsPipelineState(RtGeometryViewPSO) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_geometryViewPipeline->SetName(L"RtGeometryViewPSO");
    return CreateReflectionPipelines(device);
}

bool RayTracingPasses::CreateReflectionPipelines(ID3D12Device* device)
{
    const std::vector<uint8_t> cs = LoadShader(L"RayTracingReflections.CSRtReflections");
    const std::vector<uint8_t> vs = LoadShader(L"DeferredLighting.VSFullscreen");
    const std::vector<uint8_t> composite = LoadShader(L"RayTracingReflections.PSReflectionComposite");
    const std::vector<uint8_t> view = LoadShader(L"RayTracingReflections.PSReflectionView");
    if (cs.empty() || vs.empty() || composite.empty() || view.empty())
    {
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC computeDesc{};
    computeDesc.pRootSignature = m_rootSignature.Get();
    computeDesc.CS = { cs.data(), cs.size() };
    HRESULT hr = device->CreateComputePipelineState(&computeDesc, IID_PPV_ARGS(&m_reflectionPipeline));
    if (FAILED(hr))
    {
        Log::Error("CreateComputePipelineState(RtReflections) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_reflectionPipeline->SetName(L"RtReflectionsPSO");

    for (uint32_t i = 0; i < kHdrFormatCount; ++i)
    {
        // 합성: HDR += 반사 항 − 라이팅의 앰비언트 반사 (음수도 된다). R11G11B10F는 음수를 담지 못하지만 블렌드 결과만 저장한다.
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = FullscreenDesc(m_rootSignature.Get(), vs, composite, kHdrFormats[i]);
        D3D12_RENDER_TARGET_BLEND_DESC& blend = desc.BlendState.RenderTarget[0];
        blend.BlendEnable = TRUE;
        blend.SrcBlend = D3D12_BLEND_ONE;
        blend.DestBlend = D3D12_BLEND_ONE;
        blend.BlendOp = D3D12_BLEND_OP_ADD;
        blend.SrcBlendAlpha = D3D12_BLEND_ZERO;
        blend.DestBlendAlpha = D3D12_BLEND_ONE;
        blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_compositePipelines[i]));
        if (FAILED(hr))
        {
            Log::Error("CreateGraphicsPipelineState(ReflectionComposite {}) failed: hr={}", i, RHI::HResultToString(hr));
            return false;
        }
        m_compositePipelines[i]->SetName(L"ReflectionCompositePSO");

        const D3D12_GRAPHICS_PIPELINE_STATE_DESC viewDesc = FullscreenDesc(m_rootSignature.Get(), vs, view, kHdrFormats[i]);
        hr = device->CreateGraphicsPipelineState(&viewDesc, IID_PPV_ARGS(&m_viewPipelines[i]));
        if (FAILED(hr))
        {
            Log::Error("CreateGraphicsPipelineState(ReflectionView {}) failed: hr={}", i, RHI::HResultToString(hr));
            return false;
        }
        m_viewPipelines[i]->SetName(L"ReflectionViewPSO");
    }
    return true;
}

bool RayTracingPasses::CreateRootSignature(ID3D12Device* device)
{
    CD3DX12_ROOT_PARAMETER1 params[kRootParamCount];
    params[kRootConstants].InitAsConstantBufferView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootResources].InitAsConstants(kResourceConstantCount, 1, 0, D3D12_SHADER_VISIBILITY_ALL);
    // 반사 hit의 머티리얼 텍스처 (M6-4). MeshPass s0~s3과 같은 순서 (머티리얼 samplers의 2비트 번호).
    CD3DX12_STATIC_SAMPLER_DESC samplers[4];
    samplers[0].Init(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
    samplers[1].Init(1, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
        0.0f, 16);
    samplers[2].Init(2, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    samplers[3].Init(3, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    const D3D12_ROOT_SIGNATURE_FLAGS flags =
        D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_AMPLIFICATION_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_MESH_SHADER_ROOT_ACCESS;
    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC desc;
    desc.Init_1_1(static_cast<UINT>(std::size(params)), params, static_cast<UINT>(std::size(samplers)), samplers, flags);

    RHI::ComPtr<ID3DBlob> blob;
    RHI::ComPtr<ID3DBlob> error;
    HRESULT hr = D3DX12SerializeVersionedRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_1, &blob, &error);
    if (FAILED(hr))
    {
        Log::Error("Root signature serialization (RayTracing) failed: hr={} {}", RHI::HResultToString(hr),
            error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : std::string());
        return false;
    }
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
    if (FAILED(hr))
    {
        Log::Error("CreateRootSignature(RayTracing) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rootSignature->SetName(L"RayTracingRootSignature");
    return true;
}

void RayTracingPasses::BindRoot(ID3D12GraphicsCommandList* list, bool compute, D3D12_GPU_VIRTUAL_ADDRESS constants,
    const ReflectionResources& resources) const
{
    if (compute)
    {
        list->SetComputeRootSignature(m_rootSignature.Get());
        list->SetComputeRootConstantBufferView(kRootConstants, constants);
        list->SetComputeRoot32BitConstants(kRootResources, kResourceConstantCount, &resources, 0);
        return;
    }
    list->SetGraphicsRootSignature(m_rootSignature.Get());
    list->SetGraphicsRootConstantBufferView(kRootConstants, constants);
    list->SetGraphicsRoot32BitConstants(kRootResources, kResourceConstantCount, &resources, 0);
}

void RayTracingPasses::RecordGeometryView(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, uint32_t width,
    uint32_t height, D3D12_CPU_DESCRIPTOR_HANDLE backBufferRtv) const
{
    // 루트 상수는 이 셰이더가 읽지 않지만 루트 시그니처의 모든 파라미터를 그리기 전에 채운다.
    BindRoot(list, false, constants, ReflectionResources{});
    list->SetPipelineState(m_geometryViewPipeline.Get());
    const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
    const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &backBufferRtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}

void RayTracingPasses::RecordReflections(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants,
    const ReflectionResources& resources, uint32_t resolutionShift) const
{
    BindRoot(list, true, constants, resources);
    list->SetPipelineState(m_reflectionPipeline.Get());
    const uint32_t step = 1u << resolutionShift;
    const uint32_t width = (resources.width + step - 1) >> resolutionShift;
    const uint32_t height = (resources.height + step - 1) >> resolutionShift;
    list->Dispatch((width + kReflectionGroupSize - 1) / kReflectionGroupSize, (height + kReflectionGroupSize - 1) / kReflectionGroupSize, 1);
}

void RayTracingPasses::RecordReflectionComposite(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants,
    const ReflectionResources& resources, D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv, DXGI_FORMAT hdrFormat, bool view) const
{
    const uint32_t format = hdrFormat == kHdrFormats[1] ? 1u : 0u;
    BindRoot(list, false, constants, resources);
    list->SetPipelineState(view ? m_viewPipelines[format].Get() : m_compositePipelines[format].Get());
    const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(resources.width), static_cast<float>(resources.height), 0.0f, 1.0f };
    const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(resources.width), static_cast<LONG>(resources.height) };
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &hdrRtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}

void RayTracingPasses::ReleaseTo(RHI::DeferredReleaseQueue& releaseQueue)
{
    releaseQueue.Release(std::move(m_geometryViewPipeline));
    releaseQueue.Release(std::move(m_reflectionPipeline));
    for (uint32_t i = 0; i < kHdrFormatCount; ++i)
    {
        releaseQueue.Release(std::move(m_compositePipelines[i]));
        releaseQueue.Release(std::move(m_viewPipelines[i]));
    }
    releaseQueue.Release(std::move(m_rootSignature));
}
