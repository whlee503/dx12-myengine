#include "Renderer/TemporalPasses.h"

#include "Core/Log.h"
#include "Core/Paths.h"
#include "Core/Text.h"
#include "RHI/DeferredRelease.h"
#include "RHI/DescriptorHeap.h"
#include "RHI/Resources.h"

#include <string>
#include <utility>
#include <vector>

namespace
{
    enum RootParam : uint32_t
    {
        kRootConstants = 0,
        kRootResources = 1,
        kRootParamCount,
    };

    std::vector<uint8_t> LoadShader(const std::wstring& name)
    {
        return RHI::LoadShaderBytecode(Paths::ExecutableDir() / L"shaders" / (name + L".cso"));
    }
}

bool TemporalPasses::Initialize(ID3D12Device* device, DXGI_FORMAT hdrFormat, DXGI_FORMAT backBufferRtvFormat)
{
    if (!CreateRootSignature(device))
    {
        return false;
    }
    const std::vector<uint8_t> vs = LoadShader(L"DeferredLighting.VSFullscreen");
    const std::vector<uint8_t> motion = LoadShader(L"TemporalAA.PSMotionVectors");
    const std::vector<uint8_t> temporal = LoadShader(L"TemporalAA.PSTemporalAA");
    const std::vector<uint8_t> motionView = LoadShader(L"TemporalAA.PSMotionView");
    if (vs.empty() || motion.empty() || temporal.empty() || motionView.empty())
    {
        return false;
    }

    // 풀스크린 삼각형: 입력 레이아웃 없음, 깊이 없음, 컬링 없음 (DeferredPasses의 라이팅·톤매핑과 같다).
    const auto create = [&](const std::vector<uint8_t>& ps, DXGI_FORMAT rtvFormat, const wchar_t* name, RHI::ComPtr<ID3D12PipelineState>& out)
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = m_rootSignature.Get();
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
        const HRESULT hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&out));
        if (FAILED(hr))
        {
            Log::Error("CreateGraphicsPipelineState({}) failed: hr={}", Text::ToUtf8(name), RHI::HResultToString(hr));
            return false;
        }
        out->SetName(name);
        return true;
    };
    return create(motion, kVelocityFormat, L"MotionVectorsPSO", m_motionVectorsPipeline)
        && create(temporal, hdrFormat, L"TemporalAAPSO", m_temporalPipeline)
        && create(motionView, backBufferRtvFormat, L"MotionViewPSO", m_motionViewPipeline);
}

bool TemporalPasses::CreateRootSignature(ID3D12Device* device)
{
    CD3DX12_ROOT_PARAMETER1 params[kRootParamCount];
    params[kRootConstants].InitAsConstantBufferView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_PIXEL);
    params[kRootResources].InitAsConstants(kResourceConstantCount, 1, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    // history를 uv로 읽는 선형 샘플러 (재투영 위치는 픽셀 중심이 아니다). 화면 밖은 셰이더가 먼저 거른다.
    CD3DX12_STATIC_SAMPLER_DESC linearClamp(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    linearClamp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    const D3D12_ROOT_SIGNATURE_FLAGS flags =
        D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_AMPLIFICATION_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_MESH_SHADER_ROOT_ACCESS;
    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC desc;
    desc.Init_1_1(static_cast<UINT>(std::size(params)), params, 1, &linearClamp, flags);

    RHI::ComPtr<ID3DBlob> blob;
    RHI::ComPtr<ID3DBlob> error;
    HRESULT hr = D3DX12SerializeVersionedRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_1, &blob, &error);
    if (FAILED(hr))
    {
        Log::Error("Root signature serialization (Temporal) failed: hr={} {}", RHI::HResultToString(hr),
            error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : std::string());
        return false;
    }
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
    if (FAILED(hr))
    {
        Log::Error("CreateRootSignature(Temporal) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rootSignature->SetName(L"TemporalRootSignature");
    return true;
}

void TemporalPasses::Draw(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline, D3D12_GPU_VIRTUAL_ADDRESS constants,
    const Resources& resources, D3D12_CPU_DESCRIPTOR_HANDLE rtv) const
{
    list->SetGraphicsRootSignature(m_rootSignature.Get());
    list->SetGraphicsRootConstantBufferView(kRootConstants, constants);
    list->SetGraphicsRoot32BitConstants(kRootResources, kResourceConstantCount, &resources, 0);
    list->SetPipelineState(pipeline);
    const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(resources.width), static_cast<float>(resources.height), 0.0f, 1.0f };
    const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(resources.width), static_cast<LONG>(resources.height) };
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}

void TemporalPasses::RecordMotionVectors(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
    D3D12_CPU_DESCRIPTOR_HANDLE velocityRtv) const
{
    Draw(list, m_motionVectorsPipeline.Get(), constants, resources, velocityRtv);
}

void TemporalPasses::RecordTemporalAA(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
    D3D12_CPU_DESCRIPTOR_HANDLE historyRtv) const
{
    Draw(list, m_temporalPipeline.Get(), constants, resources, historyRtv);
}

void TemporalPasses::RecordMotionView(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
    D3D12_CPU_DESCRIPTOR_HANDLE backBufferRtv) const
{
    Draw(list, m_motionViewPipeline.Get(), constants, resources, backBufferRtv);
}

void TemporalHistory::Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::DeferredReleaseQueue& releaseQueue,
    RHI::DescriptorHeap& bindlessHeap, RHI::DescriptorHeap& rtvHeap)
{
    m_device = device;
    m_allocator = &allocator;
    m_releaseQueue = &releaseQueue;
    m_bindlessHeap = &bindlessHeap;
    m_rtvHeap = &rtvHeap;
}

bool TemporalHistory::Prepare(uint32_t width, uint32_t height, DXGI_FORMAT format)
{
    if (Exists() && width == m_width && height == m_height && format == m_format)
    {
        return true;
    }
    Release();
    const D3D12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(format, width, height, 1, 1, 1, 0,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    static const wchar_t* const kNames[] = { L"TemporalHistory0", L"TemporalHistory1" };
    for (uint32_t i = 0; i < 2; ++i)
    {
        Texture& texture = m_textures[i];
        texture.resource = m_allocator->CreateTexture(desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, kNames[i],
            RHI::Placement::Committed);
        if (!texture.resource)
        {
            Log::Fatal("Failed to create the TAA history ({}x{})", width, height);
        }
        texture.srv = m_bindlessHeap->CreateTexture2DSrv(texture.resource.Get(), format);
        texture.rtvIndex = m_rtvHeap->Allocate(1);
        texture.rtv = m_rtvHeap->Cpu(texture.rtvIndex);
        m_device->CreateRenderTargetView(texture.resource.Get(), nullptr, texture.rtv);
    }
    const D3D12_RESOURCE_ALLOCATION_INFO info = m_device->GetResourceAllocationInfo(0, 1, &desc);
    m_bytes = info.SizeInBytes * 2;
    m_width = width;
    m_height = height;
    m_format = format;
    m_current = 0;
    m_written = false;
    Log::Info("TAA history: 2 x {}x{} format {} ({:.2f} MiB, committed)", width, height, static_cast<uint32_t>(format),
        static_cast<double>(m_bytes) / (1024.0 * 1024.0));
    return false;
}

void TemporalHistory::MarkWritten(uint64_t frameIndex)
{
    m_written = true;
    m_lastWrite = frameIndex;
    m_current ^= 1u;
}

void TemporalHistory::Release()
{
    for (Texture& texture : m_textures)
    {
        if (!texture.resource)
        {
            continue;
        }
        m_bindlessHeap->Release(texture.srv);
        m_rtvHeap->Release(texture.rtvIndex);
        m_releaseQueue->Release(std::move(texture.resource));
        texture = {};
    }
    m_written = false;
    m_bytes = 0;
    m_width = 0;
    m_height = 0;
    m_format = DXGI_FORMAT_UNKNOWN;
}

void TemporalPasses::ReleaseTo(RHI::DeferredReleaseQueue& releaseQueue)
{
    releaseQueue.Release(std::move(m_motionVectorsPipeline));
    releaseQueue.Release(std::move(m_temporalPipeline));
    releaseQueue.Release(std::move(m_motionViewPipeline));
    releaseQueue.Release(std::move(m_rootSignature));
}
