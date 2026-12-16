#include "Renderer/DeferredPasses.h"
#include "Renderer/DeferredPassesInternal.h"

#include "Asset/SceneData.h"
#include "Core/Log.h"
#include "Core/Paths.h"
#include "Core/Text.h"
#include "RHI/DeferredRelease.h"
#include "RHI/Resources.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using DeferredPassesInternal::LoadShader;
using DeferredPassesInternal::NormalEntrySuffix;

namespace
{
    enum RootParam : uint32_t
    {
        kRootConstants = 0,
        kRootResources = 1,
        kRootShadowConstants = 2, // M5-3
        kRootShadowResources = 3,
        kRootReflectionConstants = 4, // M6-4 (라이팅 안 RT 반사 합성만 읽는다)
        kRootParamCount,
    };
    constexpr uint32_t kShadowResourceConstantCount = 2; // ShadowResources: shadowMap, reflection

    DXGI_FORMAT NormalFormat(GBufferLayout layout)
    {
        switch (layout)
        {
        case GBufferLayout::XyzRGB10A2: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case GBufferLayout::XyzRGBA16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case GBufferLayout::OctRG16:
        default: return DXGI_FORMAT_R16G16_UNORM;
        }
    }

    uint32_t FormatBytes(DXGI_FORMAT format)
    {
        switch (format)
        {
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
        default: return 4; // RGBA8, RG16, RGB10A2, R11G11B10
        }
    }
}

bool DeferredPasses::Initialize(ID3D12Device* device, ID3D12RootSignature* meshRootSignature, const RenderFeatures& features,
    DXGI_FORMAT backBufferRtvFormat, DXGI_FORMAT depthFormat)
{
    m_features = features;
    m_gbufferFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    m_gbufferFormats[1] = NormalFormat(features.gbufferLayout);
    m_gbufferFormats[2] = DXGI_FORMAT_R8G8B8A8_UNORM;
    m_hdrFormat = features.hdrFormat == HdrFormat::R11G11B10F ? DXGI_FORMAT_R11G11B10_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
    return CreateRootSignature(device) && CreateGBufferPipelines(device, meshRootSignature, depthFormat)
        && CreateLightingPipelines(device, backBufferRtvFormat)
        && (!m_features.shadows.enabled || CreateShadowPipelines(device, meshRootSignature))
        && CreateMeshPipelines(device, meshRootSignature, depthFormat)
        && CreateSkinnedPipelines(device, meshRootSignature, depthFormat)
        && (!UsesRayTracedShadows(m_features) || CreateRtShadowPipelines(device))
        && (!UsesLightingReflectionComposite(m_features) || CreateReflectionLightingPipelines(device));
}

uint64_t DeferredPasses::GBufferBytesPerPixel() const
{
    uint64_t bytes = 0;
    for (const DXGI_FORMAT format : m_gbufferFormats)
    {
        bytes += FormatBytes(format);
    }
    return bytes;
}

bool DeferredPasses::CreateRootSignature(ID3D12Device* device)
{
    CD3DX12_ROOT_PARAMETER1 params[kRootParamCount];
    params[kRootConstants].InitAsConstantBufferView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootResources].InitAsConstants(kResourceConstantCount, 1, 0, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootShadowConstants].InitAsConstantBufferView(2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootShadowResources].InitAsConstants(kShadowResourceConstantCount, 3, 0, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootReflectionConstants].InitAsConstantBufferView(4, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_ALL);
    // 섀도우맵 비교 샘플러 (M5-3). 기준 깊이 <= 저장 깊이면 1(빛을 받음). 2x2 선형 비교 필터. 구 둘레에 테두리 텍셀을 두므로
    // 가장자리 밖은 clamp로 충분하다 (CascadeShadows::kBorderTexels).
    CD3DX12_STATIC_SAMPLER_DESC samplers[5];
    samplers[0].Init(0, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 0.0f, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL);
    // RT 섀도우 알파 테스트의 베이스 컬러 샘플 (M6-3). 머티리얼의 샘플러 번호(MeshPass s0~s3)와 같은 순서로 s1~s4.
    samplers[1].Init(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
    samplers[2].Init(2, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
        0.0f, 16);
    samplers[3].Init(3, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    samplers[4].Init(4, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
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
        Log::Error("Root signature serialization (Deferred) failed: hr={} {}", RHI::HResultToString(hr),
            error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : std::string());
        return false;
    }
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
    if (FAILED(hr))
    {
        Log::Error("CreateRootSignature(Deferred) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rootSignature->SetName(L"DeferredRootSignature");
    return true;
}

bool DeferredPasses::CreateGBufferPipelines(ID3D12Device* device, ID3D12RootSignature* meshRootSignature, DXGI_FORMAT depthFormat)
{
    // --motion-vectors gbuffer (M5-4, 결정 0039): 정점 셰이더가 지금·앞 clip 위치를 넘기고 PS가 네 번째 타깃에 모션 벡터를 쓴다.
    const bool motion = GBufferWritesMotion();
    const std::wstring suffix = std::wstring(NormalEntrySuffix(m_features.gbufferLayout)) + (motion ? L"Motion" : L"");
    const std::vector<uint8_t> vs = LoadShader(motion ? L"GBuffer.VSMainMotion" : L"GBuffer.VSMain");
    const std::vector<uint8_t> psOpaque = LoadShader(L"GBuffer.PSOpaque" + suffix);
    const std::vector<uint8_t> psMasked = LoadShader(L"GBuffer.PSMasked" + suffix);
    if (vs.empty() || psOpaque.empty() || psMasked.empty())
    {
        return false;
    }

    // Asset::Vertex (48바이트). MeshPass의 씬 PSO와 같은 입력 레이아웃.
    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Asset::Vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Asset::Vertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Asset::Vertex, tangent), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Asset::Vertex, uv), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    static const wchar_t* const kNames[] = { L"GBufferOpaquePSO", L"GBufferOpaqueDoubleSidedPSO", L"GBufferMaskedPSO",
        L"GBufferMaskedDoubleSidedPSO" };
    static_assert(std::size(kNames) == GpuScene::kPipelineCount);
    for (uint32_t i = 0; i < GpuScene::kPipelineCount; ++i)
    {
        const bool masked = i >= GpuScene::kMasked;
        const bool doubleSided = (i % 2) == 1;
        const std::vector<uint8_t>& ps = masked ? psMasked : psOpaque;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = meshRootSignature;
        desc.VS = { vs.data(), vs.size() };
        desc.PS = { ps.data(), ps.size() };
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.SampleMask = UINT_MAX;
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.CullMode = doubleSided ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
        // 깊이 [0, 1], near → 0, LESS (결정 0005). 포워드 씬 PSO와 같다. --depth-mode reversed(0005 측정용)는 GREATER.
        desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        desc.DepthStencilState.DepthFunc =
            m_features.depthMode == DepthMode::Reversed ? D3D12_COMPARISON_FUNC_GREATER : D3D12_COMPARISON_FUNC_LESS;
        desc.InputLayout = { inputLayout, static_cast<UINT>(std::size(inputLayout)) };
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = kGBufferCount + (motion ? 1 : 0);
        for (uint32_t target = 0; target < kGBufferCount; ++target)
        {
            desc.RTVFormats[target] = m_gbufferFormats[target];
        }
        if (motion)
        {
            desc.RTVFormats[kGBufferCount] = kVelocityFormat;
        }
        desc.DSVFormat = depthFormat;
        desc.SampleDesc.Count = 1;
        const HRESULT hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_gbufferPipelines[i]));
        if (FAILED(hr))
        {
            Log::Error("CreateGraphicsPipelineState(GBuffer {}) failed: hr={}", i, RHI::HResultToString(hr));
            return false;
        }
        m_gbufferPipelines[i]->SetName(kNames[i]);
        m_gbufferPipelineList[i] = m_gbufferPipelines[i].Get();
    }
    return true;
}

bool DeferredPasses::CreateLightingPipelines(ID3D12Device* device, DXGI_FORMAT backBufferRtvFormat)
{
    const std::vector<uint8_t> vs = LoadShader(L"DeferredLighting.VSFullscreen");
    const std::vector<uint8_t> tonemap = LoadShader(L"DeferredLighting.PSTonemap");
    if (vs.empty() || tonemap.empty())
    {
        return false;
    }

    // 풀스크린 삼각형: 입력 레이아웃 없음, 깊이 없음, 컬링 없음.
    const auto fullscreenDesc = [&](const std::vector<uint8_t>& ps, DXGI_FORMAT rtvFormat)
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
        return desc;
    };

    // 그림자 켬이면 필터 크기로 특수화한 진입점 (M5-3). 끄면 M5-1의 PSLighting/CSLighting.
    const std::wstring shadowSuffix = m_features.shadows.enabled
        ? L"Shadow" + std::to_wstring(static_cast<uint32_t>(m_features.shadows.filter)) : std::wstring();
    if (m_features.lightingPass == LightingPassType::Compute)
    {
        const std::vector<uint8_t> cs = LoadShader(L"DeferredLighting.CSLighting" + shadowSuffix);
        if (cs.empty())
        {
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = m_rootSignature.Get();
        desc.CS = { cs.data(), cs.size() };
        const HRESULT hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&m_lightingPipeline));
        if (FAILED(hr))
        {
            Log::Error("CreateComputePipelineState(Lighting) failed: hr={}", RHI::HResultToString(hr));
            return false;
        }
    }
    else
    {
        const std::vector<uint8_t> ps = LoadShader(L"DeferredLighting.PSLighting" + shadowSuffix);
        if (ps.empty())
        {
            return false;
        }
        const D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = fullscreenDesc(ps, m_hdrFormat);
        const HRESULT hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_lightingPipeline));
        if (FAILED(hr))
        {
            Log::Error("CreateGraphicsPipelineState(Lighting) failed: hr={}", RHI::HResultToString(hr));
            return false;
        }
    }
    m_lightingPipeline->SetName(L"LightingPSO");

    const D3D12_GRAPHICS_PIPELINE_STATE_DESC tonemapDesc = fullscreenDesc(tonemap, backBufferRtvFormat);
    const HRESULT hr = device->CreateGraphicsPipelineState(&tonemapDesc, IID_PPV_ARGS(&m_tonemapPipeline));
    if (FAILED(hr))
    {
        Log::Error("CreateGraphicsPipelineState(Tonemap) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_tonemapPipeline->SetName(L"TonemapPSO");
    return true;
}

bool DeferredPasses::CreateRtShadowPipelines(ID3D12Device* device)
{
    // 라이팅: Mask면 마스크를 읽는 진입점, Inline이면 라이팅 안에서 광선을 쏘는 진입점 (결정 0045). CSM 라이팅 PSO는 그대로 둔다
    // (TLAS가 없는 프레임의 대체).
    const bool mask = m_features.shadows.rt.pass == RtShadowPass::Mask;
    const std::wstring suffix = mask ? L"ShadowMask" : L"ShadowRay";
    if (m_features.lightingPass == LightingPassType::Compute)
    {
        const std::vector<uint8_t> cs = LoadShader(L"DeferredLighting.CSLighting" + suffix);
        if (cs.empty())
        {
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = m_rootSignature.Get();
        desc.CS = { cs.data(), cs.size() };
        const HRESULT hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&m_rtLightingPipeline));
        if (FAILED(hr))
        {
            Log::Error("CreateComputePipelineState(RtLighting) failed: hr={}", RHI::HResultToString(hr));
            return false;
        }
    }
    else
    {
        const std::vector<uint8_t> vs = LoadShader(L"DeferredLighting.VSFullscreen");
        const std::vector<uint8_t> ps = LoadShader(L"DeferredLighting.PSLighting" + suffix);
        if (vs.empty() || ps.empty())
        {
            return false;
        }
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
        desc.RTVFormats[0] = m_hdrFormat;
        desc.SampleDesc.Count = 1;
        const HRESULT hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_rtLightingPipeline));
        if (FAILED(hr))
        {
            Log::Error("CreateGraphicsPipelineState(RtLighting) failed: hr={}", RHI::HResultToString(hr));
            return false;
        }
    }
    m_rtLightingPipeline->SetName(mask ? L"LightingShadowMaskPSO" : L"LightingShadowRayPSO");
    if (!mask)
    {
        return true;
    }
    const std::vector<uint8_t> cs = LoadShader(L"DeferredLighting.CSRtShadowMask");
    if (cs.empty())
    {
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = m_rootSignature.Get();
    desc.CS = { cs.data(), cs.size() };
    const HRESULT hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&m_rtShadowMaskPipeline));
    if (FAILED(hr))
    {
        Log::Error("CreateComputePipelineState(RtShadowMask) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rtShadowMaskPipeline->SetName(L"RtShadowMaskPSO");
    return true;
}

bool DeferredPasses::CreateLightingPipeline(ID3D12Device* device, const std::wstring& suffix, RHI::ComPtr<ID3D12PipelineState>& out,
    const wchar_t* name)
{
    HRESULT hr = E_FAIL;
    if (m_features.lightingPass == LightingPassType::Compute)
    {
        const std::vector<uint8_t> cs = LoadShader(L"DeferredLighting.CSLighting" + suffix);
        if (cs.empty())
        {
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = m_rootSignature.Get();
        desc.CS = { cs.data(), cs.size() };
        hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&out));
    }
    else
    {
        const std::vector<uint8_t> vs = LoadShader(L"DeferredLighting.VSFullscreen");
        const std::vector<uint8_t> ps = LoadShader(L"DeferredLighting.PSLighting" + suffix);
        if (vs.empty() || ps.empty())
        {
            return false;
        }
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
        desc.RTVFormats[0] = m_hdrFormat;
        desc.SampleDesc.Count = 1;
        hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&out));
    }
    if (FAILED(hr))
    {
        Log::Error("Create pipeline state ({}) failed: hr={}", Text::ToUtf8(name), RHI::HResultToString(hr));
        return false;
    }
    out->SetName(name);
    return true;
}

bool DeferredPasses::CreateReflectionLightingPipelines(ID3D12Device* device)
{
    // 라이팅 안 RT 반사 합성 (M6-4, 결정 0046 비교안). 지금 라이팅 PSO와 같은 그림자 진입점의 *Reflect 판. RT 섀도우면 그 판도
    // (TLAS가 없는 프레임은 반사도 없으므로 대체 CSM PSO의 반사 판도 이것 하나로 충분하다).
    const std::wstring shadowSuffix = m_features.shadows.enabled
        ? L"Shadow" + std::to_wstring(static_cast<uint32_t>(m_features.shadows.filter)) : std::wstring();
    if (!CreateLightingPipeline(device, shadowSuffix + L"Reflect", m_lightingReflectPipeline, L"LightingReflectPSO"))
    {
        return false;
    }
    if (UsesRayTracedShadows(m_features))
    {
        const std::wstring rtSuffix = m_features.shadows.rt.pass == RtShadowPass::Mask ? L"ShadowMaskReflect" : L"ShadowRayReflect";
        return CreateLightingPipeline(device, rtSuffix, m_rtLightingReflectPipeline, L"LightingShadowRtReflectPSO");
    }
    return true;
}

bool DeferredPasses::CreateShadowPipelines(ID3D12Device* device, ID3D12RootSignature* meshRootSignature)
{
    const std::vector<uint8_t> vs = LoadShader(L"ShadowDepth.VSShadow");
    const std::vector<uint8_t> psMasked = LoadShader(L"ShadowDepth.PSShadowMasked");
    if (vs.empty() || psMasked.empty())
    {
        return false;
    }
    // MeshPass의 씬 PSO와 같은 입력 레이아웃 (셰이더 입력 VSInput을 같이 쓴다). 셰이더는 위치와 uv만 읽는다.
    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Asset::Vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Asset::Vertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Asset::Vertex, tangent), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Asset::Vertex, uv), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    static const wchar_t* const kNames[] = { L"ShadowOpaquePSO", L"ShadowOpaqueDoubleSidedPSO", L"ShadowMaskedPSO",
        L"ShadowMaskedDoubleSidedPSO" };
    static_assert(std::size(kNames) == GpuScene::kPipelineCount);
    for (uint32_t i = 0; i < GpuScene::kPipelineCount; ++i)
    {
        const bool masked = i >= GpuScene::kMasked;
        const bool doubleSided = (i % 2) == 1;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = meshRootSignature;
        desc.VS = { vs.data(), vs.size() };
        if (masked)
        {
            desc.PS = { psMasked.data(), psMasked.size() }; // 불투명은 픽셀 셰이더 없이 깊이만
        }
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.SampleMask = UINT_MAX;
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.CullMode = doubleSided ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
        // pancaking: 직교 투영의 near보다 빛 쪽에 있는 가림체도 깊이 0으로 눌러 그린다 (CascadeShadows.h).
        desc.RasterizerState.DepthClipEnable = FALSE;
        // 기울기 비례 bias. 상수 bias는 D32_FLOAT에서 깊이 지수에 따라 달라 쓰지 않고, 나머지는 라이팅의 노멀 오프셋이 맡는다.
        desc.RasterizerState.DepthBias = 0;
        desc.RasterizerState.SlopeScaledDepthBias = m_features.shadows.slopeBias;
        desc.RasterizerState.DepthBiasClamp = 0.0f;
        desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        desc.InputLayout = { inputLayout, static_cast<UINT>(std::size(inputLayout)) };
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 0;
        desc.DSVFormat = kShadowMapFormat;
        desc.SampleDesc.Count = 1;
        const HRESULT hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_shadowPipelines[i]));
        if (FAILED(hr))
        {
            Log::Error("CreateGraphicsPipelineState(Shadow {}) failed: hr={}", i, RHI::HResultToString(hr));
            return false;
        }
        m_shadowPipelines[i]->SetName(kNames[i]);
        m_shadowPipelineList[i] = m_shadowPipelines[i].Get();
    }
    return true;
}

void DeferredPasses::BindRoot(ID3D12GraphicsCommandList* list, bool compute, D3D12_GPU_VIRTUAL_ADDRESS constants,
    const Resources& resources, const ShadowBinding& shadow) const
{
    const D3D12_GPU_VIRTUAL_ADDRESS shadowConstants = shadow.constants != 0 ? shadow.constants : constants;
    const D3D12_GPU_VIRTUAL_ADDRESS reflectionConstants = shadow.reflectionConstants != 0 ? shadow.reflectionConstants : constants;
    const uint32_t shadowResources[kShadowResourceConstantCount] = { shadow.shadowMap, shadow.reflection };
    if (compute)
    {
        list->SetComputeRootSignature(m_rootSignature.Get());
        list->SetComputeRootConstantBufferView(kRootConstants, constants);
        list->SetComputeRoot32BitConstants(kRootResources, kResourceConstantCount, &resources, 0);
        list->SetComputeRootConstantBufferView(kRootShadowConstants, shadowConstants);
        list->SetComputeRoot32BitConstants(kRootShadowResources, kShadowResourceConstantCount, shadowResources, 0);
        list->SetComputeRootConstantBufferView(kRootReflectionConstants, reflectionConstants);
        return;
    }
    list->SetGraphicsRootSignature(m_rootSignature.Get());
    list->SetGraphicsRootConstantBufferView(kRootConstants, constants);
    list->SetGraphicsRoot32BitConstants(kRootResources, kResourceConstantCount, &resources, 0);
    list->SetGraphicsRootConstantBufferView(kRootShadowConstants, shadowConstants);
    list->SetGraphicsRoot32BitConstants(kRootShadowResources, kShadowResourceConstantCount, shadowResources, 0);
    list->SetGraphicsRootConstantBufferView(kRootReflectionConstants, reflectionConstants);
}

void DeferredPasses::SetViewport(ID3D12GraphicsCommandList* list, const Resources& resources) const
{
    const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(resources.width), static_cast<float>(resources.height), 0.0f, 1.0f };
    const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(resources.width), static_cast<LONG>(resources.height) };
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
}

void DeferredPasses::RecordLighting(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
    const ShadowBinding& shadow, D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv, bool rayTraced, bool reflect) const
{
    ID3D12PipelineState* pipeline = rayTraced && m_rtLightingPipeline ? m_rtLightingPipeline.Get() : m_lightingPipeline.Get();
    if (reflect)
    {
        ID3D12PipelineState* reflectPipeline =
            rayTraced && m_rtLightingReflectPipeline ? m_rtLightingReflectPipeline.Get() : m_lightingReflectPipeline.Get();
        pipeline = reflectPipeline != nullptr ? reflectPipeline : pipeline;
    }
    list->SetPipelineState(pipeline);
    if (m_features.lightingPass == LightingPassType::Compute)
    {
        BindRoot(list, true, constants, resources, shadow);
        list->Dispatch((resources.width + kComputeGroupSize - 1) / kComputeGroupSize,
            (resources.height + kComputeGroupSize - 1) / kComputeGroupSize, 1);
        return;
    }
    BindRoot(list, false, constants, resources, shadow);
    SetViewport(list, resources);
    list->OMSetRenderTargets(1, &hdrRtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}

void DeferredPasses::RecordRtShadowMask(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants,
    const Resources& resources, const ShadowBinding& shadow) const
{
    list->SetPipelineState(m_rtShadowMaskPipeline.Get());
    BindRoot(list, true, constants, resources, shadow);
    list->Dispatch((resources.width + kRtShadowGroupSize - 1) / kRtShadowGroupSize,
        (resources.height + kRtShadowGroupSize - 1) / kRtShadowGroupSize, 1);
}

void DeferredPasses::RecordTonemap(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
    const ShadowBinding& shadow, D3D12_CPU_DESCRIPTOR_HANDLE backBufferRtv) const
{
    BindRoot(list, false, constants, resources, shadow);
    list->SetPipelineState(m_tonemapPipeline.Get());
    SetViewport(list, resources);
    list->OMSetRenderTargets(1, &backBufferRtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}

void DeferredPasses::ReleaseTo(RHI::DeferredReleaseQueue& releaseQueue)
{
    for (uint32_t i = 0; i < GpuScene::kPipelineCount; ++i)
    {
        releaseQueue.Release(std::move(m_gbufferPipelines[i]));
        releaseQueue.Release(std::move(m_shadowPipelines[i]));
        m_gbufferPipelineList[i] = nullptr;
        m_shadowPipelineList[i] = nullptr;
        releaseQueue.Release(std::move(m_skinnedGBufferPipelines[i]));
        m_skinnedGBufferPipelineList[i] = nullptr;
        m_skinnedObjectMotionPipelineList[i] = nullptr;
    }
    for (RHI::ComPtr<ID3D12PipelineState>& pipeline : m_skinnedObjectMotionPipelines)
    {
        releaseQueue.Release(std::move(pipeline));
    }
    releaseQueue.Release(std::move(m_lightingPipeline));
    releaseQueue.Release(std::move(m_rtLightingPipeline));
    releaseQueue.Release(std::move(m_rtShadowMaskPipeline));
    releaseQueue.Release(std::move(m_lightingReflectPipeline));
    releaseQueue.Release(std::move(m_rtLightingReflectPipeline));
    releaseQueue.Release(std::move(m_tonemapPipeline));
    releaseQueue.Release(std::move(m_meshGBufferPipeline));
    releaseQueue.Release(std::move(m_meshShadowPipeline));
    releaseQueue.Release(std::move(m_objectMotionPipeline));
    releaseQueue.Release(std::move(m_rootSignature));
}
