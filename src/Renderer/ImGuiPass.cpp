#include "Renderer/ImGuiPass.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "RHI/DescriptorHeap.h"

#include <imgui.h>
#include <imgui_impl_dx12.h>

ImGuiPass::~ImGuiPass()
{
    Shutdown();
}

bool ImGuiPass::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, DXGI_FORMAT rtvFormat, uint32_t framesInFlight,
    RHI::DescriptorHeap* sharedHeap)
{
    const int64_t start = Clock::Now();

    m_sharedHeap = sharedHeap;
    if (!m_sharedHeap)
    {
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.NumDescriptors = kSrvCount;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        const HRESULT hr = device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_srvHeap));
        if (FAILED(hr))
        {
            Log::Error("CreateDescriptorHeap(ImGui SRV) failed: hr={}", RHI::HResultToString(hr));
            return false;
        }
        m_srvHeap->SetName(L"ImGuiSrvHeap");
        m_srvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        m_srvUsed.fill(false);
    }

    ImGui_ImplDX12_InitInfo info;
    info.Device = device;
    info.CommandQueue = queue;
    info.NumFramesInFlight = static_cast<int>(framesInFlight);
    info.RTVFormat = rtvFormat;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.UserData = this;
    info.SrvDescriptorHeap = m_sharedHeap ? m_sharedHeap->Native() : m_srvHeap.Get();
    info.SrvDescriptorAllocFn = &ImGuiPass::AllocateSrv;
    info.SrvDescriptorFreeFn = &ImGuiPass::FreeSrv;
    if (!ImGui_ImplDX12_Init(&info))
    {
        Log::Error("ImGui_ImplDX12_Init failed");
        return false;
    }
    m_initialized = true;

    // 백엔드는 첫 NewFrame에서 루트 시그니처, PSO(셰이더 D3DCompile)를 만든다. 첫 프레임이 튀지 않게 여기서 만든다.
    const int64_t objectsStart = Clock::Now();
    if (!ImGui_ImplDX12_CreateDeviceObjects())
    {
        Log::Error("ImGui_ImplDX12_CreateDeviceObjects failed");
        return false;
    }
    Log::Info("ImGui DX12 backend initialized ({:.2f} ms, device objects and shader compile {:.2f} ms, SRVs in {})",
        Clock::ToMilliseconds(Clock::Now() - start), Clock::ToMilliseconds(Clock::Now() - objectsStart),
        m_sharedHeap ? "the bindless heap" : "a dedicated heap");
    return true;
}

void ImGuiPass::NewFrame()
{
    ImGui_ImplDX12_NewFrame();
}

uint32_t ImGuiPass::UpdateTextures(ImVector<ImTextureData*>& textures)
{
    uint32_t updated = 0;
    for (ImTextureData* texture : textures)
    {
        if (texture->Status != ImTextureStatus_OK)
        {
            ImGui_ImplDX12_UpdateTexture(texture);
            ++updated;
        }
    }
    return updated;
}

void ImGuiPass::Record(ID3D12GraphicsCommandList* list, ImDrawData* drawData)
{
    if (!m_sharedHeap)
    {
        // 전용 힙으로 바꾼다. 이 뒤에 bindless 힙을 쓰는 패스가 오면 다시 묶어야 한다 (UI는 프레임의 마지막 패스다).
        ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
        list->SetDescriptorHeaps(1, heaps);
    }
    ImGui_ImplDX12_RenderDrawData(drawData, list);
}

void ImGuiPass::Shutdown()
{
    if (m_initialized)
    {
        ImGui_ImplDX12_Shutdown();
        m_initialized = false;
    }
    m_srvHeap.Reset();
}

void ImGuiPass::AllocateSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu)
{
    auto* self = static_cast<ImGuiPass*>(info->UserData);
    if (self->m_sharedHeap)
    {
        const uint32_t index = self->m_sharedHeap->Allocate();
        *cpu = self->m_sharedHeap->Cpu(index);
        *gpu = self->m_sharedHeap->Gpu(index);
        return;
    }
    for (uint32_t i = 0; i < kSrvCount; ++i)
    {
        if (!self->m_srvUsed[i])
        {
            self->m_srvUsed[i] = true;
            cpu->ptr = self->m_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(i) * self->m_srvDescriptorSize;
            gpu->ptr = self->m_srvHeap->GetGPUDescriptorHandleForHeapStart().ptr + static_cast<UINT64>(i) * self->m_srvDescriptorSize;
            return;
        }
    }
    Log::Fatal("ImGui SRV heap is full ({} descriptors)", kSrvCount);
}

void ImGuiPass::FreeSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
{
    auto* self = static_cast<ImGuiPass*>(info->UserData);
    if (self->m_sharedHeap)
    {
        // 백엔드는 텍스처를 쓰지 않은 지 fif 프레임이 지난 뒤에 버리지만, 인덱스는 지연 삭제 큐를 한 번 더 거친다.
        self->m_sharedHeap->Release(self->m_sharedHeap->IndexOf(cpu));
        return;
    }
    const SIZE_T base = self->m_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr;
    const uint32_t index = static_cast<uint32_t>((cpu.ptr - base) / self->m_srvDescriptorSize);
    if (index < kSrvCount)
    {
        self->m_srvUsed[index] = false;
    }
}
