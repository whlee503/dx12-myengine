#include "RHI/DescriptorHeap.h"

#include "Core/Log.h"
#include "Core/Text.h"
#include "RHI/DeferredRelease.h"

#include <algorithm>
#include <climits>

namespace
{
    const char* HeapTypeName(D3D12_DESCRIPTOR_HEAP_TYPE type)
    {
        switch (type)
        {
        case D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV: return "CBV/SRV/UAV";
        case D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER: return "sampler";
        case D3D12_DESCRIPTOR_HEAP_TYPE_RTV: return "RTV";
        case D3D12_DESCRIPTOR_HEAP_TYPE_DSV: return "DSV";
        default: return "?";
        }
    }
}

RHI::DescriptorHeap::~DescriptorHeap()
{
    if (m_heap && m_allocator.GetStats().live != 0)
    {
        // 놓지 않은 인덱스가 있다. 리소스 쪽 누수(뷰를 가진 객체를 정리하지 않음)의 신호다.
        Log::Warning("Descriptor heap {} destroyed with {} live descriptors ({} still pending release)",
            m_name, m_allocator.GetStats().live, m_pendingRelease);
    }
}

bool RHI::DescriptorHeap::Initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t capacity, bool shaderVisible,
    const wchar_t* name, DeferredReleaseQueue& releaseQueue)
{
    m_owner.Bind();
    m_device = device;
    m_type = type;
    m_shaderVisible = shaderVisible;
    m_name = Text::ToUtf8(name);

    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    desc.Type = type;
    desc.NumDescriptors = capacity;
    desc.Flags = shaderVisible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    const HRESULT hr = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_heap));
    if (FAILED(hr))
    {
        Log::Error("CreateDescriptorHeap({}, {} descriptors) failed: hr={}", m_name, capacity, HResultToString(hr));
        return false;
    }
    m_heap->SetName(name);
    m_descriptorSize = device->GetDescriptorHandleIncrementSize(type);
    m_cpuStart = m_heap->GetCPUDescriptorHandleForHeapStart();
    if (shaderVisible)
    {
        m_gpuStart = m_heap->GetGPUDescriptorHandleForHeapStart();
    }
    m_allocator.Initialize(capacity);

    m_releaseQueue = &releaseQueue;
    m_releaseQueueHeap = releaseQueue.RegisterDescriptorHeap([this](uint32_t first, uint32_t count)
    {
        FreeFromQueue(first, count);
    });

    Log::Info("Descriptor heap {}: {} {}, {} descriptors x {} bytes ({:.1f} KiB), index allocator {} bytes",
        m_name, HeapTypeName(type), shaderVisible ? "shader-visible" : "CPU-only", capacity, m_descriptorSize,
        static_cast<double>(capacity) * m_descriptorSize / 1024.0, m_allocator.MemoryBytes());
    return true;
}

uint32_t RHI::DescriptorHeap::Allocate(uint32_t count)
{
    THREAD_CHECK(m_owner, "DescriptorHeap::Allocate");
    const uint32_t first = m_allocator.Allocate(count);
    if (first == kInvalidIndex)
    {
        const DescriptorIndexAllocator::Stats& stats = m_allocator.GetStats();
        Log::Fatal("Descriptor heap {} is full: {} contiguous descriptors requested, {} of {} live, {} pending release",
            m_name, count, stats.live, stats.capacity, m_pendingRelease);
    }
    return first;
}

void RHI::DescriptorHeap::Release(uint32_t first, uint32_t count)
{
    THREAD_CHECK(m_owner, "DescriptorHeap::Release");
    if (first == kInvalidIndex || count == 0)
    {
        return;
    }
    m_releaseQueue->ReleaseDescriptors(m_releaseQueueHeap, first, count);
    m_pendingRelease += count;
    m_peakPendingRelease = std::max(m_peakPendingRelease, m_pendingRelease);
}

void RHI::DescriptorHeap::FreeFromQueue(uint32_t first, uint32_t count)
{
    THREAD_CHECK(m_owner, "DescriptorHeap::FreeFromQueue");
    // 지연 삭제 큐가 펜스 완료를 확인한 뒤 부른다 (결정 0015). 이제 이 인덱스를 다시 발급해도 GPU가 옛 뷰를 읽지 않는다.
    m_allocator.Free(first, count);
    m_pendingRelease -= count;
}

void RHI::DescriptorHeap::CheckIndex(uint32_t index) const
{
    THREAD_CHECK(m_owner, "DescriptorHeap view write");
    if (index >= m_allocator.GetStats().capacity)
    {
        Log::Fatal("Descriptor heap {}: index {} is out of range ({} descriptors)", m_name, index, m_allocator.GetStats().capacity);
    }
}

D3D12_CPU_DESCRIPTOR_HANDLE RHI::DescriptorHeap::Cpu(uint32_t index) const
{
    CheckIndex(index);
    return { m_cpuStart.ptr + static_cast<SIZE_T>(index) * m_descriptorSize };
}

D3D12_GPU_DESCRIPTOR_HANDLE RHI::DescriptorHeap::Gpu(uint32_t index) const
{
    CheckIndex(index);
    if (!m_shaderVisible)
    {
        Log::Fatal("Descriptor heap {} is not shader-visible; it has no GPU handles", m_name);
    }
    return { m_gpuStart.ptr + static_cast<UINT64>(index) * m_descriptorSize };
}

uint32_t RHI::DescriptorHeap::IndexOf(D3D12_CPU_DESCRIPTOR_HANDLE handle) const
{
    if (handle.ptr < m_cpuStart.ptr || (handle.ptr - m_cpuStart.ptr) % m_descriptorSize != 0)
    {
        Log::Fatal("Descriptor heap {}: handle is not in this heap", m_name);
    }
    const uint32_t index = static_cast<uint32_t>((handle.ptr - m_cpuStart.ptr) / m_descriptorSize);
    CheckIndex(index);
    return index;
}

uint32_t RHI::DescriptorHeap::CreateTexture2DSrv(ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipLevels, uint32_t mostDetailedMip)
{
    const uint32_t index = Allocate();
    WriteTexture2DSrv(index, resource, format, mipLevels, mostDetailedMip);
    return index;
}

void RHI::DescriptorHeap::WriteTexture2DSrv(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipLevels, uint32_t mostDetailedMip)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = format;
    desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Texture2D.MostDetailedMip = mostDetailedMip;
    desc.Texture2D.MipLevels = mipLevels == 0 ? UINT_MAX : mipLevels;
    m_device->CreateShaderResourceView(resource, &desc, Cpu(index));
}

void RHI::DescriptorHeap::WriteTexture2DArraySrv(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipLevels,
    uint32_t mostDetailedMip, uint32_t firstSlice, uint32_t sliceCount)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = format;
    desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Texture2DArray.MostDetailedMip = mostDetailedMip;
    desc.Texture2DArray.MipLevels = mipLevels == 0 ? UINT_MAX : mipLevels;
    desc.Texture2DArray.FirstArraySlice = firstSlice;
    desc.Texture2DArray.ArraySize = sliceCount;
    m_device->CreateShaderResourceView(resource, &desc, Cpu(index));
}

uint32_t RHI::DescriptorHeap::CreateTexture2DUav(ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipSlice)
{
    const uint32_t index = Allocate();
    WriteTexture2DUav(index, resource, format, mipSlice);
    return index;
}

void RHI::DescriptorHeap::WriteTexture2DUav(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipSlice)
{
    D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
    desc.Format = format;
    desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    desc.Texture2D.MipSlice = mipSlice;
    m_device->CreateUnorderedAccessView(resource, nullptr, &desc, Cpu(index));
}

uint32_t RHI::DescriptorHeap::CreateAccelerationStructureSrv(D3D12_GPU_VIRTUAL_ADDRESS location)
{
    const uint32_t index = Allocate();
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.RaytracingAccelerationStructure.Location = location;
    m_device->CreateShaderResourceView(nullptr, &desc, Cpu(index));
    return index;
}

uint32_t RHI::DescriptorHeap::CreateRawBufferSrv(ID3D12Resource* resource, uint64_t offsetBytes, uint64_t sizeBytes)
{
    const uint32_t index = Allocate();
    WriteRawBufferSrv(index, resource, offsetBytes, sizeBytes);
    return index;
}

void RHI::DescriptorHeap::WriteRawBufferSrv(uint32_t index, ID3D12Resource* resource, uint64_t offsetBytes, uint64_t sizeBytes)
{
    if (offsetBytes % 4 != 0 || sizeBytes % 4 != 0)
    {
        Log::Fatal("Raw buffer SRV offset {} and size {} must be multiples of 4", offsetBytes, sizeBytes);
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Buffer.FirstElement = offsetBytes / 4;
    desc.Buffer.NumElements = static_cast<UINT>(sizeBytes / 4);
    desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    m_device->CreateShaderResourceView(resource, &desc, Cpu(index));
}

uint32_t RHI::DescriptorHeap::CreateStructuredBufferSrv(ID3D12Resource* resource, uint32_t firstElement, uint32_t elementCount, uint32_t stride)
{
    const uint32_t index = Allocate();
    WriteStructuredBufferSrv(index, resource, firstElement, elementCount, stride);
    return index;
}

void RHI::DescriptorHeap::WriteStructuredBufferSrv(uint32_t index, ID3D12Resource* resource, uint32_t firstElement, uint32_t elementCount, uint32_t stride)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Buffer.FirstElement = firstElement;
    desc.Buffer.NumElements = elementCount;
    desc.Buffer.StructureByteStride = stride;
    m_device->CreateShaderResourceView(resource, &desc, Cpu(index));
}

RHI::DescriptorHeap::Stats RHI::DescriptorHeap::GetStats() const
{
    THREAD_CHECK(m_owner, "DescriptorHeap::GetStats");
    Stats stats;
    stats.allocator = m_allocator.GetStats();
    stats.pendingRelease = m_pendingRelease;
    stats.peakPendingRelease = m_peakPendingRelease;
    return stats;
}

void RHI::DescriptorHeap::LogStats(const char* label) const
{
    const DescriptorIndexAllocator::Stats& stats = m_allocator.GetStats();
    Log::Info("Descriptor heap {} ({}): live {}, peak live {}, high water {} of {}, allocations {}, frees {}, "
        "pending release {} (peak {}), failures {}",
        m_name, label, stats.live, stats.peakLive, stats.highWater, stats.capacity, stats.allocations, stats.frees,
        m_pendingRelease, m_peakPendingRelease, stats.failures);
}
