#pragma once

#include "Core/ThreadCheck.h"
#include "RHI/DescriptorIndexAllocator.h"
#include "RHI/RHICommon.h"

#include <cstdint>
#include <string>

namespace RHI
{
    class DeferredReleaseQueue;

    // 디스크립터 힙 하나와 그 인덱스 할당기 (결정 0017).
    //
    // - bindless 힙: Renderer가 shader-visible CBV/SRV/UAV 힙 하나를 만들고, 셰이더는 SM 6.6 ResourceDescriptorHeap[index]로
    //   읽는다 (결정 0018). 인덱스 = 이 힙 안의 번호다.
    // - 발급은 Allocate 또는 Create*View(발급 + 뷰 쓰기). 뷰는 shader-visible 힙에 바로 쓴다 (CPU 쪽 사본 힙을 두지 않는다).
    // - 해제는 Release다. 바로 할당기로 돌려주지 않고 지연 삭제 큐(결정 0015)에 넘긴다. 그 프레임 제출의 펜스 값에 묶이고,
    //   GPU가 끝낸 뒤의 BeginFrame에서 할당기로 돌아간다. 그래서 같은 인덱스가 다시 발급되어 뷰를 덮어써도 GPU가 옛 뷰를
    //   읽고 있을 수 없다.
    // - 힙이 가득 차면 Log::Fatal이다. 용량은 Initialize에서 정하고 늘리지 않는다 (힙을 바꾸면 모든 인덱스가 바뀐다).
    //
    // 스레드 안전하지 않다. 렌더 쪽 소유 스레드 하나에서만 쓴다 (결정 0023). debug와 profile에서 발급, 해제, 뷰 쓰기, 통계가
    // 소유 스레드에서 불리는지 검사한다 (Core/ThreadCheck.h).
    class DescriptorHeap
    {
    public:
        static constexpr uint32_t kInvalidIndex = DescriptorIndexAllocator::kInvalid;

        struct Stats
        {
            DescriptorIndexAllocator::Stats allocator;
            // Release했지만 아직 할당기로 돌아오지 않은(GPU 완료를 기다리는) 인덱스 수와 그 최대치.
            uint32_t pendingRelease = 0;
            uint32_t peakPendingRelease = 0;
        };

        DescriptorHeap() = default;
        ~DescriptorHeap();

        DescriptorHeap(const DescriptorHeap&) = delete;
        DescriptorHeap& operator=(const DescriptorHeap&) = delete;

        // releaseQueue에 해제 함수를 등록한다. 이 힙은 그 큐가 비워질 때까지 살아 있어야 한다. 부른 스레드가 소유자가 된다.
        bool Initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t capacity, bool shaderVisible,
            const wchar_t* name, DeferredReleaseQueue& releaseQueue);

        // 지금 스레드를 소유자로 정한다 (렌더 스레드 시작, Renderer::BindOwnerThread).
        void BindOwnerThread() { m_owner.Bind(); }

        // count개(1~64) 연속 인덱스의 첫 번호. 자리가 없으면 Log::Fatal.
        uint32_t Allocate(uint32_t count = 1);
        // GPU가 다 쓴 뒤 할당기로 돌려준다 (지연 삭제 큐). kInvalidIndex는 무시한다.
        void Release(uint32_t first, uint32_t count = 1);

        D3D12_CPU_DESCRIPTOR_HANDLE Cpu(uint32_t index) const;
        // shader-visible 힙에서만 쓴다.
        D3D12_GPU_DESCRIPTOR_HANDLE Gpu(uint32_t index) const;
        // Cpu()가 돌려준 핸들의 인덱스.
        uint32_t IndexOf(D3D12_CPU_DESCRIPTOR_HANDLE handle) const;

        // CBV/SRV/UAV 힙의 뷰. Create*는 인덱스 하나를 발급해 뷰를 쓰고 그 인덱스를 돌려준다. Write*는 이미 발급한 자리에 쓴다.
        // 놓을 때는 Release(index). 리소스는 그 인덱스를 Release한 프레임까지 살아 있어야 한다 (같이 지연 삭제 큐로 넘긴다).
        //
        // Texture2D SRV. format은 뷰 포맷이다 (sRGB 텍스처는 _SRGB 포맷을 넘긴다). mipLevels가 0이면 mostDetailedMip부터 끝까지.
        uint32_t CreateTexture2DSrv(ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipLevels = 0, uint32_t mostDetailedMip = 0);
        void WriteTexture2DSrv(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipLevels = 0, uint32_t mostDetailedMip = 0);
        // Texture2DArray SRV (슬라이스 firstSlice부터 sliceCount개). 섀도우맵 캐스케이드(M5-3) 같은 배열 텍스처용.
        void WriteTexture2DArraySrv(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipLevels, uint32_t mostDetailedMip,
            uint32_t firstSlice, uint32_t sliceCount);
        // RWTexture2D UAV (밉 하나). 밉 생성 같은 compute 패스용.
        uint32_t CreateTexture2DUav(ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipSlice);
        void WriteTexture2DUav(uint32_t index, ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mipSlice);
        // ByteAddressBuffer SRV. offset과 size는 4바이트 배수.
        uint32_t CreateRawBufferSrv(ID3D12Resource* resource, uint64_t offsetBytes, uint64_t sizeBytes);
        void WriteRawBufferSrv(uint32_t index, ID3D12Resource* resource, uint64_t offsetBytes, uint64_t sizeBytes);
        // StructuredBuffer<T> SRV.
        uint32_t CreateStructuredBufferSrv(ID3D12Resource* resource, uint32_t firstElement, uint32_t elementCount, uint32_t stride);
        void WriteStructuredBufferSrv(uint32_t index, ID3D12Resource* resource, uint32_t firstElement, uint32_t elementCount, uint32_t stride);
        // RaytracingAccelerationStructure SRV (TLAS, M6-2). 리소스 없이 GPU 주소로 만든다 (D3D12 규칙).
        uint32_t CreateAccelerationStructureSrv(D3D12_GPU_VIRTUAL_ADDRESS location);

        Stats GetStats() const;
        // "Descriptor heap <name> (<label>): ..." 한 줄.
        void LogStats(const char* label) const;

        ID3D12DescriptorHeap* Native() const { return m_heap.Get(); }
        D3D12_DESCRIPTOR_HEAP_TYPE Type() const { return m_type; }
        uint32_t Capacity() const { return m_allocator.GetStats().capacity; }
        uint32_t DescriptorSize() const { return m_descriptorSize; }

    private:
        void CheckIndex(uint32_t index) const;
        void FreeFromQueue(uint32_t first, uint32_t count);

        ID3D12Device* m_device = nullptr;
        ComPtr<ID3D12DescriptorHeap> m_heap;
        D3D12_DESCRIPTOR_HEAP_TYPE m_type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        D3D12_CPU_DESCRIPTOR_HANDLE m_cpuStart{};
        D3D12_GPU_DESCRIPTOR_HANDLE m_gpuStart{};
        uint32_t m_descriptorSize = 0;
        bool m_shaderVisible = false;
        std::string m_name;
        DescriptorIndexAllocator m_allocator;
        DeferredReleaseQueue* m_releaseQueue = nullptr;
        uint32_t m_releaseQueueHeap = 0;
        uint32_t m_pendingRelease = 0;
        uint32_t m_peakPendingRelease = 0;
        ThreadCheck::Owner m_owner;
    };
}
