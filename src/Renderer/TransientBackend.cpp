#include "Renderer/TransientBackend.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Text.h"
#include "RHI/DeferredRelease.h"
#include "RHI/DescriptorHeap.h"

#include <string>

void TransientBackend::Initialize(ID3D12Device* device, RHI::GpuAllocator& allocator, RHI::DeferredReleaseQueue& releaseQueue,
    RHI::DescriptorHeap& bindlessHeap, RHI::DescriptorHeap& rtvHeap, RHI::DescriptorHeap& dsvHeap)
{
    m_device = device;
    m_allocator = &allocator;
    m_releaseQueue = &releaseQueue;
    m_bindlessHeap = &bindlessHeap;
    m_rtvHeap = &rtvHeap;
    m_dsvHeap = &dsvHeap;
}

D3D12_RESOURCE_ALLOCATION_INFO TransientBackend::GetAllocationInfo(const D3D12_RESOURCE_DESC& desc)
{
    return m_device->GetResourceAllocationInfo(0, 1, &desc);
}

bool TransientBackend::CreateHeap(uint64_t size)
{
    const int64_t start = Clock::Now();
    m_heap = m_allocator->AllocateMemory(size, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT, L"RenderGraphTransientHeap");
    m_stats.heapCreateTicks += Clock::Now() - start;
    ++m_stats.heapCreates;
    return static_cast<bool>(m_heap);
}

void TransientBackend::ReleaseHeap()
{
    m_releaseQueue->Release(std::move(m_heap));
}

ID3D12Resource* TransientBackend::CreateResource(uint64_t offset, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES initialState,
    const D3D12_CLEAR_VALUE* clearValue, RG::Access usedAccess, std::string_view name, RG::TransientViews& views)
{
    const int64_t start = Clock::Now();
    const std::wstring wideName = Text::ToWide(name);
    RHI::ComPtr<ID3D12Resource> resource = m_allocator->CreateAliasingResource(m_heap, offset, desc, initialState, clearValue,
        wideName.c_str());
    if (!resource)
    {
        return nullptr;
    }

    const int64_t viewStart = Clock::Now();
    views = {};
    const uint32_t mips = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? 1u : desc.MipLevels;
    const bool texture = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    // 텍스처 배열 (M5-3, 캐스케이드 섀도우맵): RTV/DSV는 (밉, 슬라이스)마다 하나, SRV는 모든 슬라이스를 덮는 배열 뷰.
    const uint32_t slices = texture ? desc.DepthOrArraySize : 1u;
    const bool array = slices > 1;
    const bool msaa = desc.SampleDesc.Count > 1;
    views.mipLevels = mips;
    views.arraySize = slices;
    const uint32_t targetViews = mips * slices; // 서브리소스 번호 순서: mip + slice × mips
    if (array && msaa)
    {
        Log::Fatal("Render graph transient '{}': MSAA texture arrays have no views yet", name);
    }

    if (texture && RG::Any(usedAccess & RG::Access::RenderTarget))
    {
        views.rtvFirst = m_rtvHeap->Allocate(targetViews);
        views.rtv = m_rtvHeap->Cpu(views.rtvFirst);
        views.rtvStride = m_rtvHeap->DescriptorSize();
        for (uint32_t slice = 0; slice < slices; ++slice)
        {
            for (uint32_t mip = 0; mip < mips; ++mip)
            {
                D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
                rtvDesc.Format = desc.Format;
                if (array)
                {
                    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
                    rtvDesc.Texture2DArray.MipSlice = mip;
                    rtvDesc.Texture2DArray.FirstArraySlice = slice;
                    rtvDesc.Texture2DArray.ArraySize = 1;
                }
                else
                {
                    rtvDesc.ViewDimension = msaa ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
                    rtvDesc.Texture2D.MipSlice = mip;
                }
                m_device->CreateRenderTargetView(resource.Get(), &rtvDesc, m_rtvHeap->Cpu(views.rtvFirst + mip + slice * mips));
            }
        }
    }
    if (texture && RG::Any(usedAccess & (RG::Access::DepthWrite | RG::Access::DepthRead)))
    {
        // 깊이를 읽기만 하는 패스(DepthRead, M9-1 오브젝트 모션)가 있으면 READ_ONLY_DEPTH DSV를 같은 개수만큼 뒤에 더 만든다.
        // 리소스가 DEPTH_READ 상태일 때는 쓰기 가능한 DSV를 묶을 수 없다.
        const bool readOnly = RG::Any(usedAccess & RG::Access::DepthRead);
        views.dsvCount = targetViews * (readOnly ? 2u : 1u);
        views.dsvFirst = m_dsvHeap->Allocate(views.dsvCount);
        views.dsv = m_dsvHeap->Cpu(views.dsvFirst);
        views.dsvStride = m_dsvHeap->DescriptorSize();
        if (readOnly)
        {
            views.dsvReadOnly = m_dsvHeap->Cpu(views.dsvFirst + targetViews);
        }
        for (uint32_t view = 0; view < views.dsvCount; ++view)
        {
            const uint32_t subresource = view % targetViews;
            const uint32_t mip = subresource % mips;
            const uint32_t slice = subresource / mips;
            D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
            dsvDesc.Format = desc.Format;
            dsvDesc.Flags = view >= targetViews ? D3D12_DSV_FLAG_READ_ONLY_DEPTH : D3D12_DSV_FLAG_NONE;
            if (array)
            {
                dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
                dsvDesc.Texture2DArray.MipSlice = mip;
                dsvDesc.Texture2DArray.FirstArraySlice = slice;
                dsvDesc.Texture2DArray.ArraySize = 1;
            }
            else
            {
                dsvDesc.ViewDimension = msaa ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
                dsvDesc.Texture2D.MipSlice = mip;
            }
            m_device->CreateDepthStencilView(resource.Get(), &dsvDesc, m_dsvHeap->Cpu(views.dsvFirst + view));
        }
    }

    // bindless: [전체 SRV][밉마다 SRV (밉이 2개 이상일 때)][밉마다 UAV]
    const bool srv = RG::Any(usedAccess & (RG::Access::SrvPixel | RG::Access::SrvNonPixel));
    const bool uav = RG::Any(usedAccess & RG::Access::Uav);
    const uint32_t srvCount = srv ? (mips > 1 ? 1 + mips : 1) : 0;
    const uint32_t uavCount = uav ? mips : 0;
    if (srvCount + uavCount > 0)
    {
        if (!texture && uav)
        {
            Log::Fatal("Render graph transient '{}': buffer UAVs have no views yet", name);
        }
        if (array && uav)
        {
            Log::Fatal("Render graph transient '{}': texture array UAVs have no views yet ({} slices)", name, slices);
        }
        views.bindlessCount = srvCount + uavCount;
        views.bindlessFirst = m_bindlessHeap->Allocate(views.bindlessCount);
        if (srv)
        {
            views.srv = views.bindlessFirst;
            views.srvMip = mips > 1 ? views.bindlessFirst + 1 : views.bindlessFirst;
            if (texture)
            {
                const DXGI_FORMAT format = RG::ShaderResourceFormat(desc.Format);
                const auto writeSrv = [&](uint32_t index, uint32_t mipLevels, uint32_t mostDetailedMip)
                {
                    if (array)
                    {
                        m_bindlessHeap->WriteTexture2DArraySrv(index, resource.Get(), format, mipLevels, mostDetailedMip, 0, slices);
                    }
                    else
                    {
                        m_bindlessHeap->WriteTexture2DSrv(index, resource.Get(), format, mipLevels, mostDetailedMip);
                    }
                };
                writeSrv(views.srv, mips, 0);
                if (mips > 1)
                {
                    for (uint32_t mip = 0; mip < mips; ++mip)
                    {
                        writeSrv(views.srvMip + mip, 1, mip);
                    }
                }
            }
            else
            {
                m_bindlessHeap->WriteRawBufferSrv(views.srv, resource.Get(), 0, desc.Width);
            }
        }
        if (uav)
        {
            views.uav = views.bindlessFirst + srvCount;
            for (uint32_t mip = 0; mip < mips; ++mip)
            {
                m_bindlessHeap->WriteTexture2DUav(views.uav + mip, resource.Get(), desc.Format, mip);
            }
        }
    }

    ++m_stats.resourceCreates;
    const int64_t end = Clock::Now();
    m_stats.viewCreateTicks += end - viewStart;
    m_stats.resourceCreateTicks += end - start;
    return resource.Detach(); // 참조 하나는 ReleaseResource까지 여기서 쥔다
}

void TransientBackend::ReleaseResource(ID3D12Resource* resource, const RG::TransientViews& views)
{
    if (views.rtvFirst != RG::kInvalidIndex)
    {
        m_rtvHeap->Release(views.rtvFirst, views.mipLevels * views.arraySize);
    }
    if (views.dsvFirst != RG::kInvalidIndex)
    {
        m_dsvHeap->Release(views.dsvFirst, views.dsvCount);
    }
    if (views.bindlessFirst != RG::kInvalidIndex)
    {
        m_bindlessHeap->Release(views.bindlessFirst, views.bindlessCount);
    }
    RHI::ComPtr<ID3D12Resource> owned;
    owned.Attach(resource);
    m_releaseQueue->Release(RHI::ComPtr<IUnknown>(std::move(owned)));
    ++m_stats.resourceReleases;
}
