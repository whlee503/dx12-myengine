#include "Renderer/DenoisePasses.h"

#include "Core/Log.h"
#include "Core/Paths.h"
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
        kRootConstants = 0, // b0 루트 CBV
        kRootResources = 1, // b1 루트 상수
        kRootParamCount,
    };

    std::vector<uint8_t> LoadShader(const std::wstring& name)
    {
        return RHI::LoadShaderBytecode(Paths::ExecutableDir() / L"shaders" / (name + L".cso"));
    }

    // history 슬롯의 상태: temporal(compute)과 라이팅(PS 또는 CS)이 모두 읽는다.
    constexpr D3D12_RESOURCE_STATES kHistoryState =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
}

bool DenoisePasses::Initialize(ID3D12Device* device)
{
    if (!CreateRootSignature(device))
    {
        return false;
    }
    const std::vector<uint8_t> temporal = LoadShader(L"ReflectionDenoise.CSReflectionTemporal");
    const std::vector<uint8_t> spatial = LoadShader(L"ReflectionDenoise.CSReflectionSpatial");
    if (temporal.empty() || spatial.empty())
    {
        return false;
    }
    const auto create = [&](const std::vector<uint8_t>& cs, const wchar_t* name, RHI::ComPtr<ID3D12PipelineState>& out)
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = m_rootSignature.Get();
        desc.CS = { cs.data(), cs.size() };
        const HRESULT hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&out));
        if (FAILED(hr))
        {
            Log::Error("CreateComputePipelineState(denoise) failed: hr={}", RHI::HResultToString(hr));
            return false;
        }
        out->SetName(name);
        return true;
    };
    return create(temporal, L"ReflectionTemporalPSO", m_temporalPipeline) && create(spatial, L"ReflectionSpatialPSO", m_spatialPipeline);
}

bool DenoisePasses::CreateRootSignature(ID3D12Device* device)
{
    CD3DX12_ROOT_PARAMETER1 params[kRootParamCount];
    params[kRootConstants].InitAsConstantBufferView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_ALL);
    params[kRootResources].InitAsConstants(kResourceConstantCount, 1, 0, D3D12_SHADER_VISIBILITY_ALL);
    const D3D12_ROOT_SIGNATURE_FLAGS flags =
        D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_VERTEX_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_AMPLIFICATION_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_MESH_SHADER_ROOT_ACCESS;
    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC desc;
    desc.Init_1_1(static_cast<UINT>(std::size(params)), params, 0, nullptr, flags);

    RHI::ComPtr<ID3DBlob> blob;
    RHI::ComPtr<ID3DBlob> error;
    HRESULT hr = D3DX12SerializeVersionedRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_1, &blob, &error);
    if (FAILED(hr))
    {
        Log::Error("Root signature serialization (Denoise) failed: hr={} {}", RHI::HResultToString(hr),
            error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : std::string());
        return false;
    }
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature));
    if (FAILED(hr))
    {
        Log::Error("CreateRootSignature(Denoise) failed: hr={}", RHI::HResultToString(hr));
        return false;
    }
    m_rootSignature->SetName(L"DenoiseRootSignature");
    return true;
}

void DenoisePasses::Dispatch(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline, D3D12_GPU_VIRTUAL_ADDRESS constants,
    const Resources& resources, uint32_t width, uint32_t height) const
{
    list->SetComputeRootSignature(m_rootSignature.Get());
    list->SetComputeRootConstantBufferView(kRootConstants, constants);
    list->SetComputeRoot32BitConstants(kRootResources, kResourceConstantCount, &resources, 0);
    list->SetPipelineState(pipeline);
    list->Dispatch((width + kGroupSize - 1) / kGroupSize, (height + kGroupSize - 1) / kGroupSize, 1);
}

void DenoisePasses::RecordTemporal(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
    uint32_t textureWidth, uint32_t textureHeight) const
{
    Dispatch(list, m_temporalPipeline.Get(), constants, resources, textureWidth, textureHeight);
}

void DenoisePasses::RecordSpatial(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS constants, const Resources& resources,
    uint32_t textureWidth, uint32_t textureHeight) const
{
    Dispatch(list, m_spatialPipeline.Get(), constants, resources, textureWidth, textureHeight);
}

void DenoisePasses::ReleaseTo(RHI::DeferredReleaseQueue& releaseQueue)
{
    releaseQueue.Release(std::move(m_temporalPipeline));
    releaseQueue.Release(std::move(m_spatialPipeline));
    releaseQueue.Release(std::move(m_rootSignature));
}

void DenoiseHistory::Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::DeferredReleaseQueue& releaseQueue,
    RHI::DescriptorHeap& bindlessHeap)
{
    m_device = device;
    m_allocator = &allocator;
    m_releaseQueue = &releaseQueue;
    m_bindlessHeap = &bindlessHeap;
}

bool DenoiseHistory::Prepare(uint32_t width, uint32_t height, uint32_t slotCount)
{
    if (Exists() && width == m_width && height == m_height && slotCount == m_slotCount)
    {
        return true;
    }
    Release();
    const D3D12_RESOURCE_DESC colorDesc = CD3DX12_RESOURCE_DESC::Tex2D(DenoisePasses::kColorFormat, width, height, 1, 1, 1, 0,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    const D3D12_RESOURCE_DESC auxDesc = CD3DX12_RESOURCE_DESC::Tex2D(DenoisePasses::kAuxFormat, width, height, 1, 1, 1, 0,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    static const wchar_t* const kColorNames[] = { L"ReflectionHistoryColor0", L"ReflectionHistoryColor1" };
    static const wchar_t* const kAuxNames[] = { L"ReflectionHistoryAux0", L"ReflectionHistoryAux1" };
    for (uint32_t i = 0; i < slotCount; ++i)
    {
        Slot& slot = m_slots[i];
        slot.color = m_allocator->CreateTexture(colorDesc, kHistoryState, nullptr, kColorNames[i], RHI::Placement::Committed);
        slot.aux = m_allocator->CreateTexture(auxDesc, kHistoryState, nullptr, kAuxNames[i], RHI::Placement::Committed);
        if (!slot.color || !slot.aux)
        {
            Log::Fatal("Failed to create the reflection denoise history ({}x{})", width, height);
        }
        slot.colorSrv = m_bindlessHeap->CreateTexture2DSrv(slot.color.Get(), DenoisePasses::kColorFormat);
        slot.colorUav = m_bindlessHeap->CreateTexture2DUav(slot.color.Get(), DenoisePasses::kColorFormat, 0);
        slot.auxSrv = m_bindlessHeap->CreateTexture2DSrv(slot.aux.Get(), DenoisePasses::kAuxFormat);
        slot.auxUav = m_bindlessHeap->CreateTexture2DUav(slot.aux.Get(), DenoisePasses::kAuxFormat, 0);
    }
    const D3D12_RESOURCE_ALLOCATION_INFO colorInfo = m_device->GetResourceAllocationInfo(0, 1, &colorDesc);
    const D3D12_RESOURCE_ALLOCATION_INFO auxInfo = m_device->GetResourceAllocationInfo(0, 1, &auxDesc);
    m_bytes = (colorInfo.SizeInBytes + auxInfo.SizeInBytes) * slotCount;
    m_slotCount = slotCount;
    m_width = width;
    m_height = height;
    m_current = 0;
    m_written = false;
    Log::Info("Reflection denoise history: {} x ({}x{} color + aux) ({:.2f} MiB, committed)", slotCount, width, height,
        static_cast<double>(m_bytes) / (1024.0 * 1024.0));
    return false;
}

void DenoiseHistory::MarkWritten(uint64_t frameIndex)
{
    m_written = true;
    m_lastWrite = frameIndex;
    if (m_slotCount > 1)
    {
        m_current ^= 1u;
    }
}

void DenoiseHistory::Release()
{
    for (Slot& slot : m_slots)
    {
        if (!slot.color)
        {
            continue;
        }
        m_bindlessHeap->Release(slot.colorSrv);
        m_bindlessHeap->Release(slot.colorUav);
        m_bindlessHeap->Release(slot.auxSrv);
        m_bindlessHeap->Release(slot.auxUav);
        m_releaseQueue->Release(std::move(slot.color));
        m_releaseQueue->Release(std::move(slot.aux));
        slot = {};
    }
    m_written = false;
    m_bytes = 0;
    m_slotCount = 0;
    m_width = 0;
    m_height = 0;
}
