#include "Renderer/MeshPass.h"

#include "Asset/SceneData.h"
#include "Core/Log.h"
#include "Core/Paths.h"
#include "RHI/Resources.h"
#include "Renderer/GpuScene.h"
#include "Renderer/Mesh.h"

#include <cstddef>
#include <string>
#include <vector>

bool MeshPass::Initialize(ID3D12Device* device, DXGI_FORMAT rtvFormat, DXGI_FORMAT dsvFormat)
{
    if (!CreateRootSignature(device))
    {
        return false;
    }

    const std::filesystem::path shaderDir = Paths::ExecutableDir() / L"shaders";
    const std::vector<uint8_t> vs = RHI::LoadShaderBytecode(shaderDir / L"Mesh.VSMain.cso");
    const std::vector<uint8_t> ps = RHI::LoadShaderBytecode(shaderDir / L"Mesh.PSMain.cso");
    if (vs.empty() || ps.empty())
    {
        return false;
    }

    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(MeshVertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(MeshVertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = m_rootSignature.Get();
    desc.VS = { vs.data(), vs.size() };
    desc.PS = { ps.data(), ps.size() };
    desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    desc.SampleMask = UINT_MAX;
    // 바깥에서 볼 때 시계 방향이 앞면(FrontCounterClockwise = FALSE), 뒷면 컬링.
    desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    // 깊이 [0, 1], near → 0. 클리어 1.0, 비교 LESS (결정 0005).
    desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    desc.InputLayout = { inputLayout, static_cast<UINT>(std::size(inputLayout)) };
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = rtvFormat;
    desc.DSVFormat = dsvFormat;
    desc.SampleDesc.Count = 1;

    const HRESULT hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_pipelineState));
    if (FAILED(hr))
    {
        Log::Error("CreateGraphicsPipelineState(Mesh) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_pipelineState->SetName(L"MeshPSO");
    return CreateScenePipelines(device, rtvFormat, dsvFormat);
}

bool MeshPass::CreateScenePipelines(ID3D12Device* device, DXGI_FORMAT rtvFormat, DXGI_FORMAT dsvFormat)
{
    const std::filesystem::path shaderDir = Paths::ExecutableDir() / L"shaders";
    const std::vector<uint8_t> vs = RHI::LoadShaderBytecode(shaderDir / L"Scene.VSMain.cso");
    const std::vector<uint8_t> psOpaque = RHI::LoadShaderBytecode(shaderDir / L"Scene.PSOpaque.cso");
    const std::vector<uint8_t> psMasked = RHI::LoadShaderBytecode(shaderDir / L"Scene.PSMasked.cso");
    if (vs.empty() || psOpaque.empty() || psMasked.empty())
    {
        return false;
    }

    // Asset::Vertex (48바이트). 씬 전체가 정점 버퍼 하나를 쓴다.
    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Asset::Vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Asset::Vertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Asset::Vertex, tangent), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Asset::Vertex, uv), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    static const wchar_t* const kNames[] = { L"SceneOpaquePSO", L"SceneOpaqueDoubleSidedPSO", L"SceneMaskedPSO", L"SceneMaskedDoubleSidedPSO" };
    static_assert(std::size(kNames) == GpuScene::kPipelineCount);
    for (uint32_t i = 0; i < GpuScene::kPipelineCount; ++i)
    {
        const bool masked = i >= GpuScene::kMasked;
        const bool doubleSided = (i % 2) == 1;
        const std::vector<uint8_t>& ps = masked ? psMasked : psOpaque;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = m_rootSignature.Get();
        desc.VS = { vs.data(), vs.size() };
        desc.PS = { ps.data(), ps.size() };
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.SampleMask = UINT_MAX;
        // 로더가 감기를 엔진 규약(바깥에서 시계 방향 = 앞면)으로 바꿔 둔다 (SceneData.h). glTF doubleSided는 컬링을 끈다.
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.CullMode = doubleSided ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
        desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        desc.InputLayout = { inputLayout, static_cast<UINT>(std::size(inputLayout)) };
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = rtvFormat;
        desc.DSVFormat = dsvFormat;
        desc.SampleDesc.Count = 1;
        const HRESULT hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_scenePipelines[i]));
        if (FAILED(hr))
        {
            Log::Error("CreateGraphicsPipelineState(Scene {}) failed: hr={}", i, RHI::HResultToString(hr));
            return false;
        }
        m_scenePipelines[i]->SetName(kNames[i]);
    }
    return true;
}

bool MeshPass::CreateRootSignature(ID3D12Device* device)
{
    CD3DX12_ROOT_PARAMETER1 params[kRootParamCount];
    // 루트 디스크립터는 기본(DATA_STATIC_WHILE_SET_AT_EXECUTE)으로 둔다. 업로드 링의 데이터는 제출 뒤 바뀌지 않는다.
    params[kRootFrameConstants].InitAsConstantBufferView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_ALL);
    // 머티리얼 인덱스는 PS도 읽으므로(M2-4) 모든 단계에 보인다.
    params[kRootDrawConstants].InitAsConstants(kDrawConstantCount, 1, 0, D3D12_SHADER_VISIBILITY_ALL);

    // static sampler (MeshCommon.hlsli s0~s3). glTF 샘플러는 이 넷 중 가장 가까운 것으로 옮긴다 (결정 0018).
    CD3DX12_STATIC_SAMPLER_DESC samplers[4];
    samplers[0].Init(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
    samplers[1].Init(1, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
        0.0f, 16);
    samplers[2].Init(2, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    samplers[3].Init(3, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);

    const D3D12_ROOT_SIGNATURE_FLAGS flags =
        D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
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
        Log::Error("Root signature serialization failed: hr={} {}", RHI::HResultToString(hr),
            error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : std::string());
        return false;
    }
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
    if (FAILED(hr))
    {
        Log::Error("CreateRootSignature(Mesh) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rootSignature->SetName(L"MeshRootSignature");
    return true;
}

void MeshPass::Record(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS frameConstants, const ObjectBuffer& objects,
    MeshDrawMode mode, const GpuMesh& mesh) const
{
    Record(list, frameConstants, objects, mode, mesh, m_pipelineState.Get());
}

void MeshPass::Record(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS frameConstants, const ObjectBuffer& objects,
    MeshDrawMode mode, const GpuMesh& mesh, ID3D12PipelineState* pipeline) const
{
    if (objects.count == 0 || pipeline == nullptr)
    {
        return;
    }
    // DIRECTLY_INDEXED 루트 시그니처는 힙이 먼저 묶여 있어야 한다 (Renderer가 프레임 시작에 SetDescriptorHeaps).
    list->SetGraphicsRootSignature(m_rootSignature.Get());
    list->SetPipelineState(pipeline);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->IASetVertexBuffers(0, 1, &mesh.VertexBufferView());
    list->IASetIndexBuffer(&mesh.IndexBufferView());
    list->SetGraphicsRootConstantBufferView(kRootFrameConstants, frameConstants);

    // 패스 전체의 값은 한 번에 넣고, draw마다 바뀌는 objectBase만 다시 넣는다.
    DrawConstants constants;
    constants.objectBufferIndex = objects.descriptorIndex;
    constants.objectBufferOffset = objects.byteOffset;
    constants.previousObjectOffset = objects.previousByteOffset;
    list->SetGraphicsRoot32BitConstants(kRootDrawConstants, kDrawConstantCount, &constants, 0);

    constexpr uint32_t kObjectBaseOffset = offsetof(DrawConstants, objectBase) / 4;
    if (mode == MeshDrawMode::Instanced)
    {
        list->DrawIndexedInstanced(mesh.IndexCount(), objects.count, 0, 0, 0);
        return;
    }
    for (uint32_t i = 0; i < objects.count; ++i)
    {
        if (i != 0)
        {
            list->SetGraphicsRoot32BitConstant(kRootDrawConstants, i, kObjectBaseOffset);
        }
        list->DrawIndexedInstanced(mesh.IndexCount(), 1, 0, 0, 0);
    }
}

uint32_t MeshPass::RecordScene(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS frameConstants, const ObjectBuffer& objects,
    std::span<const uint32_t> objectSlots, const GpuScene& scene) const
{
    ID3D12PipelineState* const pipelines[GpuScene::kPipelineCount] = { m_scenePipelines[0].Get(), m_scenePipelines[1].Get(),
        m_scenePipelines[2].Get(), m_scenePipelines[3].Get() };
    return RecordScene(list, frameConstants, objects, objectSlots, scene, pipelines);
}

uint32_t MeshPass::RecordScene(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS frameConstants, const ObjectBuffer& objects,
    std::span<const uint32_t> objectSlots, const GpuScene& scene, std::span<ID3D12PipelineState* const> pipelines) const
{
    if (scene.Empty() || objects.count == 0)
    {
        return 0;
    }
    list->SetGraphicsRootSignature(m_rootSignature.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->IASetVertexBuffers(0, 1, &scene.VertexBufferView());
    list->IASetIndexBuffer(&scene.IndexBufferView());
    list->SetGraphicsRootConstantBufferView(kRootFrameConstants, frameConstants);

    DrawConstants constants;
    constants.objectBufferIndex = objects.descriptorIndex;
    constants.objectBufferOffset = objects.byteOffset;
    constants.materialBufferIndex = scene.MaterialBufferIndex();
    list->SetGraphicsRoot32BitConstants(kRootDrawConstants, kDrawConstantCount, &constants, 0);

    // draw마다 objectBase, materialBufferIndex, materialIndex 세 칸을 한 번에 넣는다 (materialBufferIndex는 그대로).
    constexpr uint32_t kObjectBaseOffset = offsetof(DrawConstants, objectBase) / 4;
    static_assert(offsetof(DrawConstants, materialIndex) / 4 == kObjectBaseOffset + 2);
    uint32_t pipeline = GpuScene::kPipelineCount;
    uint32_t recorded = 0;
    for (const GpuScene::Draw& draw : scene.Draws())
    {
        // 프록시가 없는 씬 오브젝트(게임 쪽이 파괴했거나 아직 만들지 않았다)는 그리지 않는다.
        const uint32_t slot = draw.objectIndex < objectSlots.size() ? objectSlots[draw.objectIndex] : UINT32_MAX;
        if (slot >= objects.count)
        {
            continue;
        }
        if (draw.pipeline != pipeline)
        {
            pipeline = draw.pipeline;
            list->SetPipelineState(pipelines[pipeline]);
        }
        const uint32_t perDraw[3] = { slot, constants.materialBufferIndex, draw.materialIndex };
        list->SetGraphicsRoot32BitConstants(kRootDrawConstants, 3, perDraw, kObjectBaseOffset);
        list->DrawIndexedInstanced(draw.indexCount, 1, draw.firstIndex, draw.baseVertex, 0);
        ++recorded;
    }
    return recorded;
}
