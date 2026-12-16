// DeferredPasses의 스킨드 프록시 PSO (M10-2, 결정 0072, 0073): G-buffer 넷, 오브젝트 모션 둘. 섀도우 깊이는 씬 PSO를 그대로 쓴다.
// DeferredPasses.cpp가 50 KB를 넘지 않게 따로 둔다 (결정 0048).

#include "Renderer/DeferredPasses.h"
#include "Renderer/DeferredPassesInternal.h"

#include "Asset/SceneData.h"
#include "Core/Log.h"
#include "Core/Text.h"

#include <cstddef>
#include <iterator>
#include <string>
#include <vector>

using DeferredPassesInternal::LoadShader;
using DeferredPassesInternal::NormalEntrySuffix;

bool DeferredPasses::CreateSkinnedPipelines(ID3D12Device* device, ID3D12RootSignature* meshRootSignature, DXGI_FORMAT depthFormat)
{
    // G-buffer: 정점 셰이더만 스킨드 판(precise 위치, 슬롯 1의 앞 위치), 픽셀 셰이더는 씬 G-buffer와 같다 (같은 머티리얼 식).
    const bool motion = GBufferWritesMotion();
    const std::wstring suffix = std::wstring(NormalEntrySuffix(m_features.gbufferLayout)) + (motion ? L"Motion" : L"");
    const std::vector<uint8_t> vsGBuffer = LoadShader(motion ? L"SkinnedMesh.VSGBufferMotion" : L"SkinnedMesh.VSGBuffer");
    const std::vector<uint8_t> psOpaque = LoadShader(L"GBuffer.PSOpaque" + suffix);
    const std::vector<uint8_t> psMasked = LoadShader(L"GBuffer.PSMasked" + suffix);
    const std::vector<uint8_t> vsMotion = LoadShader(L"SkinnedMesh.VSObjectMotion");
    const std::vector<uint8_t> psMotion = LoadShader(L"MeshDeferred.PSObjectMotion");
    if (vsGBuffer.empty() || psOpaque.empty() || psMasked.empty() || vsMotion.empty() || psMotion.empty())
    {
        return false;
    }

    // Asset::Vertex (슬롯 0, 지금 풀) + 앞 위치 (슬롯 1, 앞 풀의 같은 자리, 위치만). 슬롯 1은 모션 정점 셰이더만 읽는다.
    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Asset::Vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Asset::Vertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Asset::Vertex, tangent), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Asset::Vertex, uv), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "POSITION", 1, DXGI_FORMAT_R32G32B32_FLOAT, 1, offsetof(Asset::Vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    const UINT gbufferElements = motion ? 5u : 4u;
    const auto create = [&](D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, UINT elements, RHI::ComPtr<ID3D12PipelineState>& out, const wchar_t* name)
    {
        desc.pRootSignature = meshRootSignature;
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.SampleMask = UINT_MAX;
        desc.InputLayout = { inputLayout, elements };
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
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
    const D3D12_COMPARISON_FUNC sceneDepthFunc =
        m_features.depthMode == DepthMode::Reversed ? D3D12_COMPARISON_FUNC_GREATER : D3D12_COMPARISON_FUNC_LESS;

    static const wchar_t* const kGBufferNames[] = { L"SkinnedGBufferOpaquePSO", L"SkinnedGBufferOpaqueDoubleSidedPSO",
        L"SkinnedGBufferMaskedPSO", L"SkinnedGBufferMaskedDoubleSidedPSO" };
    static_assert(std::size(kGBufferNames) == GpuScene::kPipelineCount);
    for (uint32_t i = 0; i < GpuScene::kPipelineCount; ++i)
    {
        const bool masked = i >= GpuScene::kMasked;
        const bool doubleSided = (i % 2) == 1;
        const std::vector<uint8_t>& ps = masked ? psMasked : psOpaque;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.VS = { vsGBuffer.data(), vsGBuffer.size() };
        desc.PS = { ps.data(), ps.size() };
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.CullMode = doubleSided ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
        desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        desc.DepthStencilState.DepthFunc = sceneDepthFunc;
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
        if (!create(desc, gbufferElements, m_skinnedGBufferPipelines[i], kGBufferNames[i]))
        {
            return false;
        }
        m_skinnedGBufferPipelineList[i] = m_skinnedGBufferPipelines[i].Get();
    }

    // 오브젝트 모션: 깊이는 읽기만, EQUAL. 컬링은 G-buffer와 같게 (양면 머티리얼은 뒷면 픽셀도 G-buffer 깊이를 남겼다).
    // 알파 테스트 머티리얼도 픽셀 셰이더에서 clip 하지 않고 깊이 EQUAL로만 거른다 (구멍 픽셀은 뒤 표면의 깊이라 같지 않다).
    static const wchar_t* const kMotionNames[] = { L"SkinnedObjectMotionPSO", L"SkinnedObjectMotionDoubleSidedPSO" };
    for (uint32_t i = 0; i < 2; ++i)
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.VS = { vsMotion.data(), vsMotion.size() };
        desc.PS = { psMotion.data(), psMotion.size() };
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.CullMode = i == 1 ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
        desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = kVelocityFormat;
        desc.DSVFormat = depthFormat;
        if (!create(desc, 5u, m_skinnedObjectMotionPipelines[i], kMotionNames[i]))
        {
            return false;
        }
    }
    for (uint32_t i = 0; i < GpuScene::kPipelineCount; ++i)
    {
        m_skinnedObjectMotionPipelineList[i] = m_skinnedObjectMotionPipelines[i % 2].Get();
    }
    return true;
}
