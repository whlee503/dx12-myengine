#include "Renderer/SyntheticGraph.h"

#include "Core/Log.h"
#include "Core/Paths.h"
#include "RHI/DeferredRelease.h"
#include "RHI/PixEvents.h"
#include "RHI/Resources.h"
#include "RenderGraph/RenderGraph.h"

#include <algorithm>
#include <string>
#include <vector>

namespace
{
    constexpr uint32_t kThreadGroupSize = 8; // Synthetic.hlsl numthreads
    constexpr uint32_t kNone = RG::kInvalidIndex;
    constexpr uint64_t kSinkBytes = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    constexpr float kClearColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

    RG::TextureDesc Texture(uint32_t width, uint32_t height, DXGI_FORMAT format, uint16_t mips = 1, RG::ClearValue clear = {})
    {
        RG::TextureDesc desc;
        desc.width = std::max(width, 1u);
        desc.height = std::max(height, 1u);
        desc.mipLevels = mips;
        desc.format = format;
        desc.clear = clear;
        return desc;
    }
}

bool SyntheticGraph::Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator)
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
        Log::Error("Root signature serialization (Synthetic) failed: hr={} {}", RHI::HResultToString(hr),
            error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : std::string());
        return false;
    }
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
    if (FAILED(hr))
    {
        Log::Error("CreateRootSignature(Synthetic) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rootSignature->SetName(L"SyntheticRootSignature");

    const std::vector<uint8_t> cs = RHI::LoadShaderBytecode(Paths::ExecutableDir() / L"shaders" / L"Synthetic.CSMain.cso");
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
        Log::Error("CreateComputePipelineState(Synthetic) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_pipelineState->SetName(L"SyntheticPSO");

    m_sink = allocator.CreateBuffer(kSinkBytes, D3D12_HEAP_TYPE_DEFAULT, L"SyntheticSink");
    if (!m_sink)
    {
        return false;
    }
    Log::Info("Synthetic graph (--graph-synthetic): G-buffer 3 render targets, depth, SSAO half resolution, HDR, bloom {} mips, LDR, "
        "one culled pass; output copied to a {} byte sink buffer (not shown on screen)", kBloomMips, kSinkBytes);
    return true;
}

void SyntheticGraph::Release(RHI::DeferredReleaseQueue& queue)
{
    queue.Release(std::move(m_sink));
}

void SyntheticGraph::Dispatch(ID3D12GraphicsCommandList* list, const Constants& constants) const
{
    list->SetComputeRootSignature(m_rootSignature.Get());
    list->SetPipelineState(m_pipelineState.Get());
    list->SetComputeRoot32BitConstants(0, kConstantCount, &constants, 0);
    list->Dispatch((constants.dstWidth + kThreadGroupSize - 1) / kThreadGroupSize,
        (constants.dstHeight + kThreadGroupSize - 1) / kThreadGroupSize, 1);
}

void SyntheticGraph::Declare(RG::RenderGraph& graph, uint32_t width, uint32_t height)
{
    using RG::Access;
    using RG::PassType;
    using RG::SubresourceRange;
    RG::RenderGraph* const g = &graph;
    const uint32_t halfWidth = std::max(width / 2, 1u);
    const uint32_t halfHeight = std::max(height / 2, 1u);
    const RG::ClearValue black = RG::ClearValue::Color(0.0f, 0.0f, 0.0f, 0.0f);

    const RG::ResourceHandle gbufferA = graph.CreateTexture("Synth.GBufferA", Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, black));
    const RG::ResourceHandle gbufferB = graph.CreateTexture("Synth.GBufferB", Texture(width, height, DXGI_FORMAT_R10G10B10A2_UNORM, 1, black));
    const RG::ResourceHandle gbufferC = graph.CreateTexture("Synth.GBufferC", Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, black));
    const RG::ResourceHandle depth = graph.CreateTexture("Synth.Depth",
        Texture(width, height, DXGI_FORMAT_D32_FLOAT, 1, RG::ClearValue::Depth(1.0f)));
    const RG::ResourceHandle ssao = graph.CreateTexture("Synth.SSAO", Texture(halfWidth, halfHeight, DXGI_FORMAT_R8_UNORM));
    const RG::ResourceHandle hdr = graph.CreateTexture("Synth.HDR", Texture(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT));
    const RG::ResourceHandle bloom = graph.CreateTexture("Synth.Bloom",
        Texture(halfWidth, halfHeight, DXGI_FORMAT_R16G16B16A16_FLOAT, static_cast<uint16_t>(kBloomMips)));
    const RG::ResourceHandle ldr = graph.CreateTexture("Synth.LDR", Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
    const RG::ResourceHandle debug = graph.CreateTexture("Synth.Debug",
        Texture(std::max(width / 4, 1u), std::max(height / 4, 1u), DXGI_FORMAT_R8G8B8A8_UNORM, 1, black));
    RG::BufferDesc sinkDesc;
    sinkDesc.size = kSinkBytes;
    const RG::ResourceHandle sink = graph.ImportBuffer("Synth.Sink", m_sink.Get(), sinkDesc);

    // G-buffer: 렌더 타깃 셋과 깊이를 clear한다 (기하 그리기 대신).
    graph.AddPass("Synth.GBuffer", PassType::Raster)
        .Write(gbufferA, Access::RenderTarget)
        .Write(gbufferB, Access::RenderTarget)
        .Write(gbufferC, Access::RenderTarget)
        .Write(depth, Access::DepthWrite)
        .Execute([g, gbufferA, gbufferB, gbufferC, depth](ID3D12GraphicsCommandList* list)
        {
            list->ClearRenderTargetView(g->Rtv(gbufferA), kClearColor, 0, nullptr);
            list->ClearRenderTargetView(g->Rtv(gbufferB), kClearColor, 0, nullptr);
            list->ClearRenderTargetView(g->Rtv(gbufferC), kClearColor, 0, nullptr);
            list->ClearDepthStencilView(g->Dsv(depth), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        });

    // 아무도 읽지 않는다: culling된다.
    graph.AddPass("Synth.Debug", PassType::Raster)
        .Write(debug, Access::RenderTarget)
        .Execute([g, debug](ID3D12GraphicsCommandList* list)
        {
            list->ClearRenderTargetView(g->Rtv(debug), kClearColor, 0, nullptr);
        });

    graph.AddPass("Synth.SSAO", PassType::Compute)
        .Read(depth, Access::SrvNonPixel)
        .Read(gbufferB, Access::SrvNonPixel)
        .Write(ssao, Access::Uav)
        .Execute([this, g, depth, gbufferB, ssao, halfWidth, halfHeight](ID3D12GraphicsCommandList* list)
        {
            Dispatch(list, { { g->Srv(depth), g->Srv(gbufferB), kNone, kNone }, g->Uav(ssao), halfWidth, halfHeight, 2 });
        });

    graph.AddPass("Synth.Lighting", PassType::Compute)
        .Read(gbufferA, Access::SrvNonPixel)
        .Read(gbufferB, Access::SrvNonPixel)
        .Read(gbufferC, Access::SrvNonPixel)
        .Read(ssao, Access::SrvNonPixel)
        .Write(hdr, Access::Uav)
        .Execute([this, g, gbufferA, gbufferB, gbufferC, ssao, hdr, width, height](ID3D12GraphicsCommandList* list)
        {
            Dispatch(list, { { g->Srv(gbufferA), g->Srv(gbufferB), g->Srv(gbufferC), g->Srv(ssao) }, g->Uav(hdr), width, height, 1 });
        });

    graph.AddPass("Synth.Bloom0", PassType::Compute)
        .Read(hdr, Access::SrvNonPixel)
        .Write(bloom, Access::Uav, SubresourceRange::Mip(0))
        .Execute([this, g, hdr, bloom, halfWidth, halfHeight](ID3D12GraphicsCommandList* list)
        {
            Dispatch(list, { { g->Srv(hdr), kNone, kNone, kNone }, g->Uav(bloom, 0), halfWidth, halfHeight, 2 });
        });
    for (uint32_t mip = 1; mip < kBloomMips; ++mip)
    {
        const uint16_t source = static_cast<uint16_t>(mip - 1);
        const uint32_t mipWidth = std::max(halfWidth >> mip, 1u);
        const uint32_t mipHeight = std::max(halfHeight >> mip, 1u);
        graph.AddPass("Synth.BloomDown", PassType::Compute)
            .Read(bloom, Access::SrvNonPixel, SubresourceRange::Mip(source))
            .Write(bloom, Access::Uav, SubresourceRange::Mip(static_cast<uint16_t>(mip)))
            .Execute([this, g, bloom, mip, mipWidth, mipHeight](ID3D12GraphicsCommandList* list)
            {
                Dispatch(list, { { g->SrvMip(bloom, mip - 1), kNone, kNone, kNone }, g->Uav(bloom, mip), mipWidth, mipHeight, 2 });
            });
    }

    graph.AddPass("Synth.Tonemap", PassType::Compute)
        .Read(hdr, Access::SrvNonPixel)
        .Read(bloom, Access::SrvNonPixel)
        .Write(ldr, Access::Uav)
        .Execute([this, g, hdr, bloom, ldr, width, height](ID3D12GraphicsCommandList* list)
        {
            Dispatch(list, { { g->Srv(hdr), g->Srv(bloom), kNone, kNone }, g->Uav(ldr), width, height, 1 });
        });

    // 결과를 그래프 밖 버퍼로 한 텍셀 복사한다. 그래프 밖 부수 효과라 NeverCull. sink는 COMMON에서 승격하고 끝에서 decay한다.
    ID3D12Resource* const sinkResource = m_sink.Get();
    graph.AddPass("Synth.Output", PassType::Copy, RG::PassFlags::NeverCull)
        .Read(ldr, Access::CopySrc)
        .Write(sink, Access::CopyDst)
        .Execute([g, ldr, sinkResource](ID3D12GraphicsCommandList* list)
        {
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
            footprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT };
            const CD3DX12_TEXTURE_COPY_LOCATION dst(sinkResource, footprint);
            const CD3DX12_TEXTURE_COPY_LOCATION src(g->GetResource(ldr), 0);
            const D3D12_BOX box{ 0, 0, 0, 1, 1, 1 };
            list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        });
}
