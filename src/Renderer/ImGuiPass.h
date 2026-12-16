#pragma once

#include "RHI/RHICommon.h"

#include <array>
#include <cstdint>

namespace RHI
{
    class DescriptorHeap;
}

struct ImDrawData;
struct ImTextureData;
template <class T> struct ImVector;
struct ImGui_ImplDX12_InitInfo;

// Dear ImGui DX12 백엔드를 감싸 back buffer 위에 UI를 그린다. 결정 0011.
//
// - ImGui 컨텍스트와 Win32 백엔드는 App이 만든다. 이 클래스는 컨텍스트가 있는 동안에만 만들고 부순다.
// - 텍스처(폰트 아틀라스) SRV를 두는 곳은 둘 중 하나다 (결정 0011, 0018).
//   공유(기본): bindless 힙(RHI::DescriptorHeap)에서 발급한다. 프레임 시작에 묶은 힙을 그대로 쓰므로 SetDescriptorHeaps가 없다.
//     백엔드가 텍스처를 버릴 때 놓는 인덱스는 지연 삭제 큐를 거친다.
//   전용(--imgui-heap separate, 비교용): 이 패스 전용의 작은 shader-visible 힙(kSrvCount개)과 자유 목록. UI 패스 앞에서 힙을 바꾼다.
// - 정점/인덱스 버퍼는 백엔드가 프레임마다 돌려 쓴다. 개수를 fif 상한으로 두어, 버퍼를 다시 쓸 때는 그 버퍼를 쓴
//   프레임의 GPU 작업이 이미 끝나 있다 (Renderer::BeginFrame의 슬롯 펜스 대기).
// - 백엔드는 텍스처를 올릴 때 자기 펜스로 큐를 기다린다 (첫 프레임, 새 글리프). 그 프레임은 시간이 튄다.
class ImGuiPass
{
public:
    // 슬롯 하나를 쓰는 텍스처 수의 상한. 폰트 아틀라스 하나에 아틀라스를 새로 만드는 동안의 겹침을 더한 여유다.
    static constexpr uint32_t kSrvCount = 8;

    ImGuiPass() = default;
    ~ImGuiPass();

    ImGuiPass(const ImGuiPass&) = delete;
    ImGuiPass& operator=(const ImGuiPass&) = delete;

    // rtvFormat은 ImGui가 그릴 RTV의 포맷. ImGui 색은 감마 공간 값이므로 _SRGB가 아닌 포맷을 넘긴다.
    // framesInFlight는 정점/인덱스 버퍼 수 (fif 상한).
    // sharedHeap이 있으면 SRV를 그 힙에서 발급하고, Record는 그 힙이 이미 묶여 있다고 본다. nullptr이면 전용 힙을 만든다.
    bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, DXGI_FORMAT rtvFormat, uint32_t framesInFlight,
        RHI::DescriptorHeap* sharedHeap);

    // 백엔드의 NewFrame (장치 객체가 없으면 만든다). 렌더 쪽에서 UI를 기록하기 전에 부른다 (M3-2).
    void NewFrame();

    // ImGui 텍스처 요청(생성, 갱신, 파괴)을 처리한다. 백엔드는 텍스처를 올릴 때 자기 펜스로 GPU를 기다린다.
    // 게임 쪽 ImGui가 이 목록을 건드리지 않는 동안(flush 대기 중) 렌더 쪽에서 부른다. 처리한 텍스처 수를 돌려준다.
    uint32_t UpdateTextures(ImVector<ImTextureData*>& textures);

    // 렌더 타깃은 호출한 쪽이 설정한다. 뷰포트, 시저, 루트 시그니처, 디스크립터 힙은 이 함수가 바꾼다.
    void Record(ID3D12GraphicsCommandList* list, ImDrawData* drawData);

    // GPU가 이 패스의 리소스를 다 쓴 뒤(Flush 뒤)에 부른다. 소멸자도 부른다.
    void Shutdown();

private:
    static void AllocateSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu);
    static void FreeSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE gpu);

    RHI::DescriptorHeap* m_sharedHeap = nullptr;
    RHI::ComPtr<ID3D12DescriptorHeap> m_srvHeap;
    uint32_t m_srvDescriptorSize = 0;
    std::array<bool, kSrvCount> m_srvUsed{};
    bool m_initialized = false;
};
