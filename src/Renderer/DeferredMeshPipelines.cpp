// DeferredPasses의 동적 메시 프록시 PSO (M9-1, 결정 0050, 0051): G-buffer, 섀도우 깊이, 오브젝트 모션.
// DeferredPasses.cpp가 30 KB를 넘지 않게 따로 둔다 (결정 0048).

#include "Renderer/DeferredPasses.h"
#include "Renderer/DeferredPassesInternal.h"

#include "Core/Log.h"
#include "Core/Text.h"
#include "Renderer/Mesh.h"

#include <cstddef>
#include <iterator>
#include <string>
#include <vector>

using DeferredPassesInternal::LoadShader;
using DeferredPassesInternal::NormalEntrySuffix;

bool DeferredPasses::CreateMeshPipelines(ID3D12Device* device, ID3D12RootSignature* meshRootSignature, DXGI_FORMAT depthFormat)
{
    // 동적 메시 프록시 (M9-1, 결정 0050, 0051). MeshVertex 입력 (Mesh.hlsl과 같은 레이아웃).
    const bool motion = GBufferWritesMotion();
    const std::wstring suffix = std::wstring(NormalEntrySuffix(m_features.gbufferLayout)) + (motion ? L"Motion" : L"");
    const std::vector<uint8_t> vsGBuffer = LoadShader(motion ? L"MeshDeferred.VSGBufferMotion" : L"MeshDeferred.VSGBuffer");
    const std::vector<uint8_t> psGBuffer = LoadShader(L"MeshDeferred.PSGBuffer" + suffix);
    const std::vector<uint8_t> vsShadow = LoadShader(L"MeshDeferred.VSShadow");
    const std::vector<uint8_t> vsMotion = LoadShader(L"MeshDeferred.VSObjectMotion");
    const std::vector<uint8_t> psMotion = LoadShader(L"MeshDeferred.PSObjectMotion");
    if (vsGBuffer.empty() || psGBuffer.empty() || vsShadow.empty() || vsMotion.empty() || psMotion.empty())
    {
        return false;
    }
    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(MeshVertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(MeshVertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    const auto create = [&](D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, RHI::ComPtr<ID3D12PipelineState>& out, const wchar_t* name)
    {
        desc.pRootSignature = meshRootSignature;
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.SampleMask = UINT_MAX;
        desc.InputLayout = { inputLayout, static_cast<UINT>(std::size(inputLayout)) };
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

    // G-buffer: 씬 G-buffer PSO와 같은 깊이 규칙, 뒷면 컬링 (큐브는 바깥에서 시계 방향이 앞면).
    D3D12_GRAPHICS_PIPELINE_STATE_DESC gbuffer{};
    gbuffer.VS = { vsGBuffer.data(), vsGBuffer.size() };
    gbuffer.PS = { psGBuffer.data(), psGBuffer.size() };
    gbuffer.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    gbuffer.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    gbuffer.DepthStencilState.DepthFunc = sceneDepthFunc;
    gbuffer.NumRenderTargets = kGBufferCount + (motion ? 1 : 0);
    for (uint32_t target = 0; target < kGBufferCount; ++target)
    {
        gbuffer.RTVFormats[target] = m_gbufferFormats[target];
    }
    if (motion)
    {
        gbuffer.RTVFormats[kGBufferCount] = kVelocityFormat;
    }
    gbuffer.DSVFormat = depthFormat;
    if (!create(gbuffer, m_meshGBufferPipeline, L"MeshGBufferPSO"))
    {
        return false;
    }

    // 섀도우 깊이: 씬 섀도우 PSO와 같은 래스터 설정 (pancaking, 기울기 bias).
    if (m_features.shadows.enabled)
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC shadow{};
        shadow.VS = { vsShadow.data(), vsShadow.size() };
        shadow.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        shadow.RasterizerState.DepthClipEnable = FALSE;
        shadow.RasterizerState.DepthBias = 0;
        shadow.RasterizerState.SlopeScaledDepthBias = m_features.shadows.slopeBias;
        shadow.RasterizerState.DepthBiasClamp = 0.0f;
        shadow.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        shadow.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        shadow.NumRenderTargets = 0;
        shadow.DSVFormat = kShadowMapFormat;
        if (!create(shadow, m_meshShadowPipeline, L"MeshShadowPSO"))
        {
            return false;
        }
    }

    // 오브젝트 모션: 깊이는 읽기만 (read-only DSV), EQUAL. G-buffer 패스가 남긴 깊이와 같은 값인 픽셀(보이는 동적 프록시 표면)만 쓴다.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC objectMotion{};
    objectMotion.VS = { vsMotion.data(), vsMotion.size() };
    objectMotion.PS = { psMotion.data(), psMotion.size() };
    objectMotion.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    objectMotion.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    objectMotion.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    objectMotion.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
    objectMotion.NumRenderTargets = 1;
    objectMotion.RTVFormats[0] = kVelocityFormat;
    objectMotion.DSVFormat = depthFormat;
    return create(objectMotion, m_objectMotionPipeline, L"ObjectMotionPSO");
}
