// 씬 재로드 누수 확인 (M2-5, 결정 0020): 상태를 찍고(TakeReloadSnapshot) 같은 단계끼리 비교한다(CheckReloadSnapshots)
// (결정 0048). 타입 ReloadSnapshot과 SceneReloadState는 MainInternal.h.

#include "App/MainInternal.h"

#include "Core/Log.h"

#include <Windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace
{
    uint64_t ProcessPrivateBytes()
    {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
        {
            return counters.PrivateUsage;
        }
        return 0;
    }
}

namespace MainInternal
{
    // 렌더 쪽 상태는 명령으로 돌려받는다 (M3-2): 지연 삭제 통계를 reason으로 남기고 상태를 찍는 명령을 넣고 flush한다.
    // 지금까지 넣은 프레임을 렌더 쪽이 다 실행한 뒤(단일 스레드에서 RenderFrame 직후와 같은 자리)의 상태다.
    ReloadSnapshot TakeReloadSnapshot(RenderThread& renderThread, const std::string& reason, uint32_t cycle, const char* label)
    {
        ReloadSnapshot snapshot{ cycle, renderThread.NextFrameIndex() };
        renderThread.Commands().CaptureResourceState(reason, &snapshot.gpu);
        renderThread.Flush();
        snapshot.privateBytes = ProcessPrivateBytes();
        const uint64_t frame = snapshot.frame;
        constexpr double kMiB = 1024.0 * 1024.0;
        const RHI::GpuAllocator::MemoryStats& m = snapshot.gpu.memory;
        Log::Info("Scene reload snapshot ({}, cycle {}, frame {}): D3D12MA blocks {} ({:.2f} MiB), allocations {} ({:.2f} MiB), "
            "DXGI local {:.2f} MiB, non-local {:.2f} MiB, bindless live {} high water {}, deferred release pending {} ({:.1f} KiB), "
            "process private {:.1f} MiB",
            label, cycle, frame, m.blockCount, static_cast<double>(m.blockBytes) / kMiB, m.allocationCount,
            static_cast<double>(m.allocationBytes) / kMiB, static_cast<double>(m.localUsageBytes) / kMiB,
            static_cast<double>(m.nonLocalUsageBytes) / kMiB, snapshot.gpu.descriptors.allocator.live,
            snapshot.gpu.descriptors.allocator.highWater, snapshot.gpu.releasePending,
            static_cast<double>(snapshot.gpu.releasePendingBytes) / 1024.0, static_cast<double>(snapshot.privateBytes) / kMiB);
        return snapshot;
    }

    // 같아야 하는 것: D3D12MA 할당 수와 바이트, bindless live, 지연 삭제 대기 0. 다르면 누수(또는 덜 회수)로 보고 false.
    // D3D12MA 블록 수와 바이트는 blockReference번째 상태부터 같아야 한다. D3D12MA는 빈 블록을 하나 남기므로
    // (BlockVector::Free의 m_HasEmptyBlock) 첫 언로드 뒤 블록이 하나 늘 수 있다. 그 뒤로 늘면 블록이 흩어져 메모리가
    // 돌아오지 않는 것이므로 실패로 본다. DXGI 사용량(드라이버 몫 포함), high water, 프로세스 메모리는 범위만 남긴다.
    bool CheckReloadSnapshots(const char* label, const std::vector<ReloadSnapshot>& snapshots, size_t blockReference)
    {
        if (snapshots.empty())
        {
            return true;
        }
        const ReloadSnapshot& first = snapshots.front();
        bool same = true;
        uint32_t blocksMin = UINT32_MAX, blocksMax = 0, highWaterMin = UINT32_MAX, highWaterMax = 0;
        uint64_t localMin = UINT64_MAX, localMax = 0, privateMin = UINT64_MAX, privateMax = 0, pendingMax = 0;
        for (size_t i = 0; i < snapshots.size(); ++i)
        {
            const ReloadSnapshot& s = snapshots[i];
            const bool match = s.gpu.memory.allocationCount == first.gpu.memory.allocationCount
                && s.gpu.memory.allocationBytes == first.gpu.memory.allocationBytes
                && s.gpu.descriptors.allocator.live == first.gpu.descriptors.allocator.live
                && s.gpu.releasePending == 0;
            if (!match)
            {
                Log::Error("Scene reload check ({}): cycle {} differs from cycle {}: allocations {} ({} bytes) vs {} ({} bytes), "
                    "bindless live {} vs {}, deferred release pending {}", label, s.cycle, first.cycle,
                    s.gpu.memory.allocationCount, s.gpu.memory.allocationBytes, first.gpu.memory.allocationCount, first.gpu.memory.allocationBytes,
                    s.gpu.descriptors.allocator.live, first.gpu.descriptors.allocator.live, s.gpu.releasePending);
                same = false;
            }
            if (blockReference < snapshots.size() && i >= blockReference)
            {
                const RHI::GpuAllocator::MemoryStats& reference = snapshots[blockReference].gpu.memory;
                if (s.gpu.memory.blockCount != reference.blockCount || s.gpu.memory.blockBytes != reference.blockBytes)
                {
                    Log::Error("Scene reload check ({}): cycle {} has D3D12MA blocks {} ({} bytes), cycle {} had {} ({} bytes)", label, s.cycle,
                        s.gpu.memory.blockCount, s.gpu.memory.blockBytes, snapshots[blockReference].cycle, reference.blockCount, reference.blockBytes);
                    same = false;
                }
            }
            blocksMin = std::min(blocksMin, s.gpu.memory.blockCount);
            blocksMax = std::max(blocksMax, s.gpu.memory.blockCount);
            highWaterMin = std::min(highWaterMin, s.gpu.descriptors.allocator.highWater);
            highWaterMax = std::max(highWaterMax, s.gpu.descriptors.allocator.highWater);
            localMin = std::min(localMin, s.gpu.memory.localUsageBytes);
            localMax = std::max(localMax, s.gpu.memory.localUsageBytes);
            privateMin = std::min(privateMin, s.privateBytes);
            privateMax = std::max(privateMax, s.privateBytes);
            pendingMax = std::max<uint64_t>(pendingMax, s.gpu.releasePending);
        }
        constexpr double kMiB = 1024.0 * 1024.0;
        Log::Info("Scene reload check ({}, {} snapshots): {}; D3D12MA allocations {} ({:.2f} MiB), bindless live {}, deferred release pending max {}; "
            "D3D12MA blocks {}~{}, bindless high water {}~{}, DXGI local {:.2f}~{:.2f} MiB, process private {:.1f}~{:.1f} MiB",
            label, snapshots.size(), same ? "same" : "DIFFERENT", first.gpu.memory.allocationCount,
            static_cast<double>(first.gpu.memory.allocationBytes) / kMiB, first.gpu.descriptors.allocator.live, pendingMax,
            blocksMin, blocksMax, highWaterMin, highWaterMax, static_cast<double>(localMin) / kMiB, static_cast<double>(localMax) / kMiB,
            static_cast<double>(privateMin) / kMiB, static_cast<double>(privateMax) / kMiB);
        return same;
    }
}
