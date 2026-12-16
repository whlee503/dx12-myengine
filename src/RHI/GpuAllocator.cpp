#include "RHI/GpuAllocator.h"

#include "Core/Log.h"
#include "Core/Text.h"
#include "RHI/DebugLayer.h"

namespace
{
    constexpr double kMiB = 1024.0 * 1024.0;

    D3D12_RESOURCE_STATES InitialBufferState(D3D12_HEAP_TYPE heapType)
    {
        // 버퍼의 초기 상태는 DEFAULT 힙에서 무시되고 COMMON으로 시작한다.
        // UPLOAD 힙은 GENERIC_READ, READBACK 힙은 COPY_DEST여야 하고 다른 상태로 바꿀 수 없다.
        switch (heapType)
        {
        case D3D12_HEAP_TYPE_UPLOAD:
            return D3D12_RESOURCE_STATE_GENERIC_READ;
        case D3D12_HEAP_TYPE_READBACK:
            return D3D12_RESOURCE_STATE_COPY_DEST;
        default:
            return D3D12_RESOURCE_STATE_COMMON;
        }
    }
}

const char* RHI::AllocationModeName(AllocationMode mode)
{
    switch (mode)
    {
    case AllocationMode::Default:
        return "default";
    case AllocationMode::Committed:
        return "committed";
    case AllocationMode::Placed:
        return "placed";
    }
    return "?";
}

bool RHI::ParseAllocationMode(std::wstring_view name, AllocationMode& out)
{
    if (name == L"default") out = AllocationMode::Default;
    else if (name == L"committed") out = AllocationMode::Committed;
    else if (name == L"placed") out = AllocationMode::Placed;
    else return false;
    return true;
}

RHI::GpuAllocator::~GpuAllocator() = default;

bool RHI::GpuAllocator::Initialize(ID3D12Device* device, IDXGIAdapter* adapter, AllocationMode mode)
{
    m_mode = mode;

    D3D12MA::ALLOCATOR_DESC desc{};
    // 렌더 스레드 하나에서만 만들고 놓는다 (M3에서 스레드가 나뉘면 다시 본다).
    // DEFAULT_POOLS_NOT_ZEROED: 새 힙을 0으로 채우지 않는다. 쓰기 전에 읽는 리소스가 없다 (깊이는 clear, 버퍼는 복사로 채운다).
    desc.Flags = D3D12MA_RECOMMENDED_ALLOCATOR_FLAGS | D3D12MA::ALLOCATOR_FLAG_SINGLETHREADED;
    if (mode == AllocationMode::Committed)
    {
        desc.Flags |= D3D12MA::ALLOCATOR_FLAG_ALWAYS_COMMITTED;
    }
    else if (mode == AllocationMode::Placed)
    {
        desc.Flags |= D3D12MA::ALLOCATOR_FLAG_DONT_PREFER_SMALL_BUFFERS_COMMITTED;
    }
    desc.pDevice = device;
    desc.pAdapter = adapter;

    HRESULT hr = S_OK;
    {
        // D3D12MA가 기능 조회에 ID3D12Device::CheckFeatureSupport를 쓴다. Agility SDK 1.620의 debug layer는 이것에
        // "CheckFeatureSupport1로 옮기라"는 경고(#989 DEPRECATED_API)를 낸다 (조회 6번에 6줄, 2026-11-16 확인).
        // D3D12MA 코드는 고치지 않으므로 할당기를 만드는 동안만 이 ID를 거른다. 우리 코드의 조회(RHI::Device)는 거르지 않는다.
        const D3D12_MESSAGE_ID deny[] = { D3D12_MESSAGE_ID_DEPRECATED_API };
        const DebugLayer::ScopedMessageFilter filter(deny, static_cast<uint32_t>(std::size(deny)));
        hr = D3D12MA::CreateAllocator(&desc, &m_allocator);
    }
    if (FAILED(hr))
    {
        Log::Error("D3D12MA::CreateAllocator failed: hr={}", HResultToString(hr));
        return false;
    }
    return true;
}

void RHI::GpuAllocator::LogCapabilities() const
{
    // tight alignment가 되면 D3D12MA는 작은 버퍼도 committed로 돌리지 않고 블록 안에 촘촘히 놓는다.
    Log::Info("D3D12MA allocator: mode {}, tight alignment {}, UMA {}, GPU upload heap {}",
        AllocationModeName(m_mode),
        m_allocator->IsTightAlignmentSupported() ? "supported" : "not supported",
        m_allocator->IsUMA() ? "yes" : "no",
        m_allocator->IsGPUUploadHeapSupported() ? "supported" : "not supported");
}

RHI::GpuResource RHI::GpuAllocator::CreateBuffer(uint64_t size, D3D12_HEAP_TYPE heapType, const wchar_t* name,
    Placement placement, D3D12_RESOURCE_FLAGS flags)
{
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(size, flags);
    return Create(desc, heapType, InitialBufferState(heapType), nullptr, name, placement);
}

RHI::GpuResource RHI::GpuAllocator::CreateAccelerationStructureBuffer(uint64_t size, const wchar_t* name, Placement placement)
{
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    return Create(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr, name, placement);
}

RHI::GpuResource RHI::GpuAllocator::CreateTexture(const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES initialState,
    const D3D12_CLEAR_VALUE* clearValue, const wchar_t* name, Placement placement)
{
    return Create(desc, D3D12_HEAP_TYPE_DEFAULT, initialState, clearValue, name, placement);
}

RHI::GpuResource RHI::GpuAllocator::Create(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE heapType, D3D12_RESOURCE_STATES initialState,
    const D3D12_CLEAR_VALUE* clearValue, const wchar_t* name, Placement placement)
{
    D3D12MA::ALLOCATION_DESC allocationDesc{};
    allocationDesc.HeapType = heapType;
    if (placement == Placement::Committed)
    {
        allocationDesc.Flags = D3D12MA::ALLOCATION_FLAG_COMMITTED;
    }

    ComPtr<D3D12MA::Allocation> allocation;
    // 리소스 참조는 할당 객체가 갖고 있다 (GetResource). 여기서 따로 받지 않는다.
    const HRESULT hr = m_allocator->CreateResource(&allocationDesc, &desc, initialState, clearValue, &allocation, IID_NULL, nullptr);
    if (FAILED(hr))
    {
        Log::Error("D3D12MA CreateResource({}, {} x {}, heap type {}) failed: hr={}", name != nullptr ? Text::ToUtf8(name) : "unnamed",
            desc.Width, desc.Height, static_cast<int>(heapType), HResultToString(hr));
        return {};
    }
    if (name != nullptr)
    {
        allocation->GetResource()->SetName(name);
        allocation->SetName(name);
    }
    if (allocation->GetHeap() == nullptr)
    {
        ++m_createdCommitted;
    }
    else
    {
        ++m_createdPlaced;
    }
    return GpuResource(std::move(allocation));
}

RHI::GpuResource RHI::GpuAllocator::AllocateMemory(uint64_t size, uint64_t alignment, const wchar_t* name)
{
    D3D12MA::ALLOCATION_DESC allocationDesc{};
    allocationDesc.HeapType = D3D12_HEAP_TYPE_DEFAULT;
    // tier 2는 한 힙에 버퍼와 모든 텍스처를 둘 수 있다 (0이면 ALLOW_ALL). tier 1은 렌더 타깃·깊이 전용 힙만 만든다.
    allocationDesc.ExtraHeapFlags = ResourceHeapTier() == D3D12_RESOURCE_HEAP_TIER_1 ? D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES
                                                                                     : D3D12_HEAP_FLAG_NONE;
    D3D12_RESOURCE_ALLOCATION_INFO info{};
    info.SizeInBytes = size;
    info.Alignment = alignment;
    ComPtr<D3D12MA::Allocation> allocation;
    const HRESULT hr = m_allocator->AllocateMemory(&allocationDesc, &info, &allocation);
    if (FAILED(hr))
    {
        Log::Error("D3D12MA AllocateMemory({}, {} bytes) failed: hr={}", name != nullptr ? Text::ToUtf8(name) : "unnamed", size,
            HResultToString(hr));
        return {};
    }
    if (name != nullptr)
    {
        allocation->SetName(name);
    }
    // 블록 절반(32MiB)보다 큰 메모리는 D3D12MA가 전용 힙(CreateHeap)으로 만든다. 어느 쪽이든 리소스는 그 위의 placed다.
    ++m_createdPlaced;
    return GpuResource(std::move(allocation));
}

RHI::ComPtr<ID3D12Resource> RHI::GpuAllocator::CreateAliasingResource(const GpuResource& memory, uint64_t offset,
    const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES initialState, const D3D12_CLEAR_VALUE* clearValue, const wchar_t* name)
{
    ComPtr<ID3D12Resource> resource;
    const HRESULT hr = m_allocator->CreateAliasingResource(memory.Allocation(), offset, &desc, initialState, clearValue,
        IID_PPV_ARGS(&resource));
    if (FAILED(hr))
    {
        Log::Error("D3D12MA CreateAliasingResource({}, {} x {}, offset {}) failed: hr={}", name != nullptr ? Text::ToUtf8(name) : "unnamed",
            desc.Width, desc.Height, offset, HResultToString(hr));
        return nullptr;
    }
    if (name != nullptr)
    {
        resource->SetName(name);
    }
    return resource;
}

D3D12_RESOURCE_HEAP_TIER RHI::GpuAllocator::ResourceHeapTier() const
{
    return m_allocator->GetD3D12Options().ResourceHeapTier;
}

RHI::GpuAllocator::MemoryStats RHI::GpuAllocator::GetMemoryStats() const
{
    MemoryStats stats;
    if (!m_allocator)
    {
        return stats;
    }
    D3D12MA::TotalStatistics total{};
    m_allocator->CalculateStatistics(&total);
    stats.blockCount = total.Total.Stats.BlockCount;
    stats.allocationCount = total.Total.Stats.AllocationCount;
    stats.blockBytes = total.Total.Stats.BlockBytes;
    stats.allocationBytes = total.Total.Stats.AllocationBytes;
    stats.createdCommitted = m_createdCommitted;
    stats.createdPlaced = m_createdPlaced;

    D3D12MA::Budget local{};
    D3D12MA::Budget nonLocal{};
    m_allocator->GetBudget(&local, &nonLocal);
    stats.localUsageBytes = local.UsageBytes;
    stats.localBudgetBytes = local.BudgetBytes;
    stats.nonLocalUsageBytes = nonLocal.UsageBytes;
    return stats;
}

void RHI::GpuAllocator::LogMemoryStats(const char* label) const
{
    const MemoryStats stats = GetMemoryStats();
    Log::Info("GPU memory ({}, allocator {}): D3D12MA blocks {} ({:.2f} MiB), allocations {} ({:.2f} MiB), "
        "created committed {} placed {}, DXGI local usage {:.2f} MiB of budget {:.0f} MiB, non-local usage {:.2f} MiB",
        label, AllocationModeName(m_mode),
        stats.blockCount, static_cast<double>(stats.blockBytes) / kMiB,
        stats.allocationCount, static_cast<double>(stats.allocationBytes) / kMiB,
        stats.createdCommitted, stats.createdPlaced,
        static_cast<double>(stats.localUsageBytes) / kMiB, static_cast<double>(stats.localBudgetBytes) / kMiB,
        static_cast<double>(stats.nonLocalUsageBytes) / kMiB);
}
