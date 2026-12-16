#include "RHI/CommandContext.h"

#include "Core/Log.h"

#include <string>

bool RHI::CommandContext::Initialize(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, const wchar_t* name, uint32_t slotCount)
{
    m_allocators.assign(slotCount, nullptr);
    for (uint32_t i = 0; i < slotCount; ++i)
    {
        const HRESULT hr = device->CreateCommandAllocator(type, IID_PPV_ARGS(&m_allocators[i]));
        if (FAILED(hr))
        {
            Log::Error("CreateCommandAllocator failed: hr={}", HResultToString(hr));
            return false;
        }
        m_allocators[i]->SetName((std::wstring(name) + L"Allocator[" + std::to_wstring(i) + L"]").c_str());
    }

    const HRESULT hr = device->CreateCommandList(0, type, m_allocators[0].Get(), nullptr, IID_PPV_ARGS(&m_list));
    if (FAILED(hr))
    {
        Log::Error("CreateCommandList failed: hr={}", HResultToString(hr));
        return false;
    }
    m_list->SetName(name);
    // 열린 상태로 만들어지므로 닫아 두고, Begin()에서 리셋해 쓴다.
    RHI_CHECK(m_list->Close());
    return true;
}

ID3D12GraphicsCommandList* RHI::CommandContext::Begin(uint32_t slot)
{
    ID3D12CommandAllocator* allocator = m_allocators[slot].Get();
    RHI_CHECK(allocator->Reset());
    RHI_CHECK(m_list->Reset(allocator, nullptr));
    return m_list.Get();
}

ID3D12GraphicsCommandList* RHI::CommandContext::End()
{
    RHI_CHECK(m_list->Close());
    return m_list.Get();
}
