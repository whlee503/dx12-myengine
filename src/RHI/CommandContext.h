#pragma once

#include "RHI/RHICommon.h"

#include <cstdint>
#include <vector>

namespace RHI
{
    // 프레임 슬롯마다 커맨드 할당기 하나, 그리고 그것들이 번갈아 쓰는 커맨드 리스트 하나.
    //
    // 슬롯 i의 할당기를 Begin(i)로 다시 쓰기 전에, 그 할당기로 기록해 제출한 GPU 작업이 끝나 있어야 한다.
    // 이 조건은 호출하는 쪽(Renderer)이 슬롯마다 펜스 값을 두고 기다려서 지킨다.
    // 리스트는 하나다. 리스트는 Close() 후 제출하면 바로 Reset할 수 있으므로(할당기와 달리 GPU 완료를 기다릴 필요가 없다)
    // 슬롯마다 둘 이유가 없다.
    // 구조의 근거: docs/decisions/0004-frames-in-flight-and-frame-pacing.md
    class CommandContext
    {
    public:
        bool Initialize(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, const wchar_t* name, uint32_t slotCount);

        // 슬롯의 할당기와 리스트를 리셋하고 기록을 시작한다.
        ID3D12GraphicsCommandList* Begin(uint32_t slot);

        // 기록을 끝낸다. 돌려받은 리스트를 큐에 제출한다.
        ID3D12GraphicsCommandList* End();

        uint32_t SlotCount() const { return static_cast<uint32_t>(m_allocators.size()); }

    private:
        std::vector<ComPtr<ID3D12CommandAllocator>> m_allocators;
        ComPtr<ID3D12GraphicsCommandList> m_list;
    };
}
