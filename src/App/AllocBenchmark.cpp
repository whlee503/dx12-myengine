#include "App/AllocBenchmark.h"

#include "App/Percentiles.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Text.h"
#include "RHI/Device.h"
#include "RHI/GpuAllocator.h"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace
{
    enum class Method : uint32_t
    {
        RawCommitted,
        MaCommitted,
        MaDefault,
        MaPlaced,
        Count,
    };
    constexpr uint32_t kMethodCount = static_cast<uint32_t>(Method::Count);

    const char* MethodName(Method method)
    {
        switch (method)
        {
        case Method::RawCommitted: return "raw-committed";
        case Method::MaCommitted: return "d3d12ma-committed";
        case Method::MaDefault: return "d3d12ma-default";
        case Method::MaPlaced: return "d3d12ma-placed";
        default: return "?";
        }
    }

    enum class Workload : uint32_t
    {
        Buffer4K,
        Buffer64K,
        DepthResize,
        Count,
    };
    constexpr uint32_t kWorkloadCount = static_cast<uint32_t>(Workload::Count);

    const char* WorkloadName(Workload workload)
    {
        switch (workload)
        {
        case Workload::Buffer4K: return "buffer-4k";
        case Workload::Buffer64K: return "buffer-64k";
        case Workload::DepthResize: return "depth-resize";
        default: return "?";
        }
    }

    uint64_t WorkloadBytes(Workload workload)
    {
        switch (workload)
        {
        case Workload::Buffer4K: return 4 * 1024;
        case Workload::Buffer64K: return 64 * 1024;
        default: return 0;
        }
    }

    constexpr uint32_t kDepthResizes = 36;
    constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;
    constexpr double kMiB = 1024.0 * 1024.0;

    // 리소스 하나. 방식에 따라 둘 중 하나만 채운다.
    struct Object
    {
        RHI::ComPtr<ID3D12Resource> raw;
        RHI::GpuResource allocation;
        explicit operator bool() const { return raw || allocation; }
    };

    class Creator
    {
    public:
        Creator(Method method, ID3D12Device* device, IDXGIAdapter* adapter) : m_method(method), m_device(device)
        {
            if (method == Method::RawCommitted)
            {
                return;
            }
            const RHI::AllocationMode mode = method == Method::MaCommitted ? RHI::AllocationMode::Committed
                : method == Method::MaPlaced ? RHI::AllocationMode::Placed : RHI::AllocationMode::Default;
            m_allocator = std::make_unique<RHI::GpuAllocator>();
            if (!m_allocator->Initialize(device, adapter, mode))
            {
                Log::Fatal("Alloc benchmark: failed to create a D3D12MA allocator");
            }
        }

        Object Create(const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear)
        {
            Object object;
            if (m_allocator)
            {
                object.allocation = m_allocator->CreateTexture(desc, state, clear, nullptr);
            }
            else
            {
                const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
                const HRESULT hr = m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, clear, IID_PPV_ARGS(&object.raw));
                if (FAILED(hr))
                {
                    Log::Error("Alloc benchmark: CreateCommittedResource failed: hr={}", RHI::HResultToString(hr));
                }
            }
            if (!object)
            {
                Log::Fatal("Alloc benchmark: resource creation failed ({})", MethodName(m_method));
            }
            if (m_allocator)
            {
                (object.allocation.IsCommitted() ? m_committed : m_placed) += 1;
            }
            else
            {
                ++m_committed;
            }
            return object;
        }

        uint64_t BlockBytes() const { return m_allocator ? m_allocator->GetMemoryStats().blockBytes : 0; }
        uint64_t Committed() const { return m_committed; }
        uint64_t Placed() const { return m_placed; }

    private:
        Method m_method;
        ID3D12Device* m_device;
        std::unique_ptr<RHI::GpuAllocator> m_allocator;
        uint64_t m_committed = 0;
        uint64_t m_placed = 0;
    };

    // 방식 × 작업 하나의 결과. 라운드를 모두 합친다.
    struct Result
    {
        std::vector<double> createUs;
        std::vector<double> destroyUs;
        // depth-resize의 첫 생성 (새 할당기의 첫 리소스. 블록을 만드는 비용이 들어간다).
        std::vector<double> firstCreateUs;
        // 라운드마다 다 만든 직후의 값.
        std::vector<double> localDeltaMiB;
        std::vector<double> blockMiB;
        uint64_t committed = 0;
        uint64_t placed = 0;
    };

    double ToUs(int64_t ticks)
    {
        return Clock::ToMilliseconds(ticks) * 1000.0;
    }

    uint64_t LocalUsage(IDXGIAdapter4* adapter)
    {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (FAILED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
        {
            return 0;
        }
        return info.CurrentUsage;
    }

    void RunBuffers(Creator& creator, IDXGIAdapter4* adapter, uint64_t size, uint32_t count, Result& result)
    {
        const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(size);
        std::vector<Object> objects(count);
        const uint64_t usageBefore = LocalUsage(adapter);
        for (uint32_t i = 0; i < count; ++i)
        {
            const int64_t start = Clock::Now();
            objects[i] = creator.Create(desc, D3D12_RESOURCE_STATE_COMMON, nullptr);
            result.createUs.push_back(ToUs(Clock::Now() - start));
        }
        const uint64_t usageAfter = LocalUsage(adapter);
        result.localDeltaMiB.push_back((static_cast<double>(usageAfter) - static_cast<double>(usageBefore)) / kMiB);
        result.blockMiB.push_back(static_cast<double>(creator.BlockBytes()) / kMiB);
        for (Object& object : objects)
        {
            const int64_t start = Clock::Now();
            object = {};
            result.destroyUs.push_back(ToUs(Clock::Now() - start));
        }
    }

    void RunDepthResize(Creator& creator, IDXGIAdapter4* adapter, Result& result)
    {
        const auto depthDesc = [](uint32_t index)
        {
            const bool large = index % 2 == 0;
            return CD3DX12_RESOURCE_DESC::Tex2D(kDepthFormat, large ? 1920 : 1600, large ? 1080 : 900, 1, 1, 1, 0,
                D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
        };
        const CD3DX12_CLEAR_VALUE clear(kDepthFormat, 1.0f, 0);
        const uint64_t usageBefore = LocalUsage(adapter);
        int64_t start = Clock::Now();
        Object depth = creator.Create(depthDesc(0), D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear);
        result.firstCreateUs.push_back(ToUs(Clock::Now() - start));
        result.localDeltaMiB.push_back((static_cast<double>(LocalUsage(adapter)) - static_cast<double>(usageBefore)) / kMiB);
        result.blockMiB.push_back(static_cast<double>(creator.BlockBytes()) / kMiB);
        for (uint32_t i = 1; i <= kDepthResizes; ++i)
        {
            // Renderer::Resize와 같은 순서: 옛 것을 놓고 새 것을 만든다. 둘을 합친 시간이다.
            start = Clock::Now();
            depth = {};
            depth = creator.Create(depthDesc(i), D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear);
            result.createUs.push_back(ToUs(Clock::Now() - start));
        }
        start = Clock::Now();
        depth = {};
        result.destroyUs.push_back(ToUs(Clock::Now() - start));
    }

    struct Summary
    {
        size_t count = 0;
        Percentiles percentiles;
        double max = 0.0;
        double mean = 0.0;
    };

    Summary Summarize(std::vector<double> values)
    {
        Summary summary;
        summary.count = values.size();
        if (values.empty())
        {
            return summary;
        }
        double sum = 0.0;
        for (const double value : values)
        {
            sum += value;
        }
        summary.mean = sum / static_cast<double>(values.size());
        summary.percentiles = ComputePercentiles(values);
        summary.max = values.back();
        return summary;
    }

    double Median(std::vector<double> values)
    {
        return ComputePercentiles(values).median;
    }
}

bool RunAllocBenchmark(RHI::Device& device, const AllocBenchmarkDesc& desc)
{
    ID3D12Device* d3dDevice = device.Native();
    IDXGIAdapter4* adapter = device.Adapter();
    const uint32_t count = std::max(desc.bufferCount, 1u);
    const uint32_t rounds = std::max(desc.rounds, 1u);
    Log::Info("Alloc benchmark: {} buffers per workload, {} rounds (+1 warm-up round discarded), {} depth resizes per round",
        count, rounds, kDepthResizes);

    std::array<std::array<Result, kWorkloadCount>, kMethodCount> results;
    const int64_t benchStart = Clock::Now();
    for (uint32_t round = 0; round <= rounds; ++round)
    {
        for (uint32_t m = 0; m < kMethodCount; ++m)
        {
            // 라운드마다 방식 순서를 돌린다 (순서에 따른 치우침을 줄인다).
            const Method method = static_cast<Method>((m + round) % kMethodCount);
            for (uint32_t w = 0; w < kWorkloadCount; ++w)
            {
                const Workload workload = static_cast<Workload>(w);
                Result scratch;
                Result& result = round == 0 ? scratch : results[static_cast<uint32_t>(method)][w];
                // 작업마다 새 할당기 (빈 상태에서 시작한다).
                Creator creator(method, d3dDevice, adapter);
                if (workload == Workload::DepthResize)
                {
                    RunDepthResize(creator, adapter, result);
                }
                else
                {
                    RunBuffers(creator, adapter, WorkloadBytes(workload), count, result);
                }
                result.committed += creator.Committed();
                result.placed += creator.Placed();
            }
        }
    }
    Log::Info("Alloc benchmark finished in {:.1f} ms", Clock::ToMilliseconds(Clock::Now() - benchStart));

    std::ofstream csv;
    if (!desc.csvPath.empty())
    {
        std::error_code error;
        if (desc.csvPath.has_parent_path())
        {
            std::filesystem::create_directories(desc.csvPath.parent_path(), error);
        }
        csv.open(desc.csvPath, std::ios::trunc);
        if (!csv)
        {
            Log::Error("Alloc benchmark: cannot open {}", Text::ToUtf8(desc.csvPath.wstring()));
            return false;
        }
        csv << "method,workload,size_bytes,op,count,median_us,p95_us,max_us,mean_us,created_committed,created_placed,"
               "local_usage_delta_mib_median,d3d12ma_block_mib_median,rounds\n";
    }

    for (uint32_t m = 0; m < kMethodCount; ++m)
    {
        for (uint32_t w = 0; w < kWorkloadCount; ++w)
        {
            const Result& result = results[m][w];
            const char* method = MethodName(static_cast<Method>(m));
            const char* workload = WorkloadName(static_cast<Workload>(w));
            const double localDelta = Median(result.localDeltaMiB);
            const double blocks = Median(result.blockMiB);
            const struct
            {
                const char* name;
                const std::vector<double>* values;
            } ops[] = {
                { "first-create", &result.firstCreateUs },
                { w == static_cast<uint32_t>(Workload::DepthResize) ? "release+create" : "create", &result.createUs },
                { "destroy", &result.destroyUs },
            };
            for (const auto& op : ops)
            {
                if (op.values->empty())
                {
                    continue;
                }
                const Summary summary = Summarize(*op.values);
                Log::Info("Alloc benchmark {} {} {}: n {}, median {:.2f} us, p95 {:.2f} us, max {:.2f} us, mean {:.2f} us "
                    "(created committed {} placed {}; after creating: local usage +{:.2f} MiB, D3D12MA blocks {:.2f} MiB)",
                    method, workload, op.name, summary.count, summary.percentiles.median, summary.percentiles.p95, summary.max, summary.mean,
                    result.committed, result.placed, localDelta, blocks);
                if (csv)
                {
                    csv << std::format("{},{},{},{},{},{:.3f},{:.3f},{:.3f},{:.3f},{},{},{:.3f},{:.3f},{}\n",
                        method, workload, WorkloadBytes(static_cast<Workload>(w)), op.name, summary.count,
                        summary.percentiles.median, summary.percentiles.p95, summary.max, summary.mean,
                        result.committed, result.placed, localDelta, blocks, rounds);
                }
            }
        }
    }
    return true;
}
