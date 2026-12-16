#pragma once

#include "RHI/RHICommon.h"

#include <cstdint>

// D3D12 debug layer, GPU-based validation, DXGI debug 메시지를 Log로 보낸다.
// 오류(ERROR, CORRUPTION)는 Log::Fatal로 즉시 중단하고, 경고는 세어 두었다가 종료할 때 요약한다.
// device가 하나뿐이라는 전제로 상태를 모듈 안에 둔다.
namespace RHI::DebugLayer
{
    struct Summary
    {
        uint32_t warnings = 0;
        // 종료 시 ReportLiveDeviceObjects / ReportLiveObjects가 보고한 객체 수 (device 자신 제외).
        uint32_t liveObjects = 0;
        bool liveObjectsChecked = false;

        bool IsClean() const { return warnings == 0 && liveObjects == 0; }
    };

    // device를 만들기 전에 부른다. debug layer를 켜지 못하면 false.
    bool Enable(bool gpuBasedValidation);

    // device를 만든 직후 부른다. ID3D12InfoQueue1 콜백을 등록하고 DXGI 메시지 큐를 연다.
    void AttachToDevice(ID3D12Device* device);

    // 외부 라이브러리 호출 하나를 감싸 그 안에서 나오는 특정 메시지를 거른다 (ID3D12InfoQueue 저장 필터 push/pop).
    // 고칠 수 없는 코드의 알려진 메시지만 대상으로 하고, 거른 ID와 이유를 호출하는 쪽에 주석으로 남긴다.
    // debug layer가 꺼져 있으면 아무것도 하지 않는다.
    class ScopedMessageFilter
    {
    public:
        ScopedMessageFilter(const D3D12_MESSAGE_ID* deny, uint32_t count);
        ~ScopedMessageFilter();

        ScopedMessageFilter(const ScopedMessageFilter&) = delete;
        ScopedMessageFilter& operator=(const ScopedMessageFilter&) = delete;

    private:
        bool m_pushed = false;
    };

    // DXGI 메시지 큐에 쌓인 메시지를 Log로 옮긴다. DXGI는 콜백이 없으므로 프레임마다 부른다.
    void PollDxgiMessages();

    // device의 마지막 참조를 놓고 ReportLiveDeviceObjects로 남은 객체를 보고한다.
    // 다른 RHI 객체(queue, swapchain 등)를 모두 해제한 뒤에 부른다.
    void ReleaseDeviceAndReportLiveObjects(ComPtr<ID3D12Device>& device);

    // device와 factory까지 모두 해제한 뒤 DXGI 쪽(factory, swapchain, adapter)에 남은 객체를 보고한다.
    void ReportDxgiLiveObjects();

    Summary GetSummary();
}
