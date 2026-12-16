#include "App/DescriptorBenchmark.h"

#include "App/Percentiles.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Text.h"
#include "RHI/DescriptorIndexAllocator.h"
#include "RHI/Device.h"

#include <algorithm>
#include <array>
#include <climits>
#include <format>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace
{
    constexpr uint32_t kCapacity = 65536;
    constexpr uint32_t kInvalid = UINT32_MAX;
    constexpr uint32_t kSponzaDescriptors = 128;
    constexpr uint32_t kSponzaRepeats = 1000;
    constexpr uint32_t kMaxMixedRange = 12;

    // ----- 비교할 할당기 세 가지. 같은 인터페이스: Initialize, Allocate(count), Free(first, count), HighWater, MemoryBytes -----

    // 빈 인덱스 스택. 처음에는 낮은 번호부터 나오도록 거꾸로 쌓는다. 해제한 것을 가장 먼저 다시 준다 (LIFO).
    class FreeListAllocator
    {
    public:
        static constexpr bool kSupportsRanges = false;
        static constexpr const char* kName = "free-list";

        void Initialize(uint32_t capacity)
        {
            m_free.resize(capacity);
            for (uint32_t i = 0; i < capacity; ++i)
            {
                m_free[i] = capacity - 1 - i;
            }
            m_highWater = 0;
        }
        uint32_t Allocate(uint32_t count)
        {
            if (count != 1 || m_free.empty())
            {
                return kInvalid;
            }
            const uint32_t index = m_free.back();
            m_free.pop_back();
            m_highWater = std::max(m_highWater, index + 1);
            return index;
        }
        void Free(uint32_t first, uint32_t)
        {
            m_free.push_back(first);
        }
        uint32_t HighWater() const { return m_highWater; }
        uint64_t MemoryBytes() const { return m_free.capacity() * sizeof(uint32_t); }

    private:
        std::vector<uint32_t> m_free;
        uint32_t m_highWater = 0;
    };

    // 64개 블록 비트맵. 엔진의 RHI::DescriptorIndexAllocator 그대로다.
    class BitmapAllocator
    {
    public:
        static constexpr bool kSupportsRanges = true;
        static constexpr const char* kName = "block-bitmap";

        void Initialize(uint32_t capacity) { m_allocator.Initialize(capacity); }
        uint32_t Allocate(uint32_t count) { return m_allocator.Allocate(count); }
        void Free(uint32_t first, uint32_t count) { m_allocator.Free(first, count); }
        uint32_t HighWater() const { return m_allocator.GetStats().highWater; }
        uint64_t MemoryBytes() const { return m_allocator.MemoryBytes(); }

    private:
        RHI::DescriptorIndexAllocator m_allocator;
    };

    // 정렬된 빈 구간 목록, first-fit, 해제 때 이웃과 합친다.
    // UE RHI의 디스크립터 할당기(FRHIDescriptorAllocator)를 기억으로 옮긴 것이다. 소스로 확인하지 않았다.
    class RangeListAllocator
    {
    public:
        static constexpr bool kSupportsRanges = true;
        static constexpr const char* kName = "range-list";

        void Initialize(uint32_t capacity)
        {
            m_ranges.clear();
            m_ranges.push_back({ 0, capacity });
            m_highWater = 0;
        }
        uint32_t Allocate(uint32_t count)
        {
            for (size_t i = 0; i < m_ranges.size(); ++i)
            {
                Range& range = m_ranges[i];
                if (range.count < count)
                {
                    continue;
                }
                const uint32_t first = range.first;
                range.first += count;
                range.count -= count;
                if (range.count == 0)
                {
                    m_ranges.erase(m_ranges.begin() + static_cast<ptrdiff_t>(i));
                }
                m_highWater = std::max(m_highWater, first + count);
                return first;
            }
            return kInvalid;
        }
        void Free(uint32_t first, uint32_t count)
        {
            auto next = std::lower_bound(m_ranges.begin(), m_ranges.end(), first, [](const Range& range, uint32_t value)
            {
                return range.first < value;
            });
            const bool mergePrevious = next != m_ranges.begin() && (next - 1)->first + (next - 1)->count == first;
            const bool mergeNext = next != m_ranges.end() && first + count == next->first;
            if (mergePrevious && mergeNext)
            {
                (next - 1)->count += count + next->count;
                m_ranges.erase(next);
            }
            else if (mergePrevious)
            {
                (next - 1)->count += count;
            }
            else if (mergeNext)
            {
                next->first = first;
                next->count += count;
            }
            else
            {
                m_ranges.insert(next, { first, count });
            }
        }
        uint32_t HighWater() const { return m_highWater; }
        uint64_t MemoryBytes() const { return m_ranges.capacity() * sizeof(Range); }

    private:
        struct Range
        {
            uint32_t first;
            uint32_t count;
        };
        std::vector<Range> m_ranges;
        uint32_t m_highWater = 0;
    };

    // ----- 작업 -----

    enum class Workload : uint32_t
    {
        SponzaLoad,
        ChurnSingle,
        ChurnMixed,
        Count,
    };
    constexpr uint32_t kWorkloadCount = static_cast<uint32_t>(Workload::Count);

    const char* WorkloadName(Workload workload)
    {
        switch (workload)
        {
        case Workload::SponzaLoad: return "sponza-load";
        case Workload::ChurnSingle: return "churn-single";
        case Workload::ChurnMixed: return "churn-mixed";
        default: return "?";
        }
    }

    // 미리 만든 연산 순서. 세 할당기가 같은 것을 받는다.
    struct Sequence
    {
        std::vector<uint8_t> prefillSizes;
        std::vector<uint32_t> freePicks;
        std::vector<uint8_t> sizes;
    };

    Sequence MakeChurnSequence(uint32_t operations, bool mixed)
    {
        std::mt19937 random(mixed ? 20261116u : 1116u);
        std::uniform_int_distribution<uint32_t> percent(0, 99);
        std::uniform_int_distribution<uint32_t> rangeSize(2, kMaxMixedRange);
        const auto nextSize = [&]() -> uint8_t
        {
            return static_cast<uint8_t>(mixed && percent(random) < 10 ? rangeSize(random) : 1);
        };
        Sequence sequence;
        uint32_t filled = 0;
        while (filled < kCapacity / 2)
        {
            const uint8_t size = nextSize();
            sequence.prefillSizes.push_back(size);
            filled += size;
        }
        sequence.freePicks.resize(operations);
        sequence.sizes.resize(operations);
        for (uint32_t i = 0; i < operations; ++i)
        {
            sequence.freePicks[i] = random();
            sequence.sizes[i] = nextSize();
        }
        return sequence;
    }

    struct Allocation
    {
        uint32_t first;
        uint32_t count;
    };

    // 시간 없이 같은 순서를 돌리며 겹침과 해제를 검사한다 (validate가 있으면).
    class Occupancy
    {
    public:
        explicit Occupancy(bool enabled) : m_enabled(enabled)
        {
            if (enabled)
            {
                m_used.assign(kCapacity, 0);
            }
        }
        void OnAllocate(uint32_t first, uint32_t count)
        {
            if (!m_enabled)
            {
                return;
            }
            if (first + count > kCapacity)
            {
                Log::Fatal("Descriptor benchmark: allocation [{}, {}) is out of range", first, first + count);
            }
            for (uint32_t i = first; i < first + count; ++i)
            {
                if (m_used[i])
                {
                    Log::Fatal("Descriptor benchmark: index {} handed out twice", i);
                }
                m_used[i] = 1;
            }
        }
        void OnFree(uint32_t first, uint32_t count)
        {
            if (!m_enabled)
            {
                return;
            }
            for (uint32_t i = first; i < first + count; ++i)
            {
                m_used[i] = 0;
            }
        }
        void FreeRuns(uint32_t& largest, uint32_t& runs) const
        {
            largest = 0;
            runs = 0;
            uint32_t current = 0;
            for (const uint8_t used : m_used)
            {
                if (used)
                {
                    current = 0;
                    continue;
                }
                runs += current == 0 ? 1 : 0;
                largest = std::max(largest, ++current);
            }
        }

    private:
        bool m_enabled;
        std::vector<uint8_t> m_used;
    };

    struct RunResult
    {
        double allocNs = 0.0;
        double freeNs = 0.0;
        double pairNs = 0.0;
        uint64_t failures = 0;
        uint32_t highWater = 0;
        uint32_t largestFreeRun = 0;
        uint32_t freeRuns = 0;
        uint32_t live = 0;
        uint64_t memoryBytes = 0;
    };

    double TicksToNs(int64_t ticks, uint64_t count)
    {
        return count > 0 ? Clock::ToMilliseconds(ticks) * 1.0e6 / static_cast<double>(count) : 0.0;
    }

    template <typename Allocator>
    RunResult RunSponzaLoad(bool validate)
    {
        Allocator allocator;
        allocator.Initialize(kCapacity);
        Occupancy occupancy(validate);
        std::array<uint32_t, kSponzaDescriptors> indices{};
        int64_t allocTicks = 0;
        int64_t freeTicks = 0;
        RunResult result;
        for (uint32_t repeat = 0; repeat < kSponzaRepeats; ++repeat)
        {
            int64_t start = Clock::Now();
            for (uint32_t i = 0; i < kSponzaDescriptors; ++i)
            {
                indices[i] = allocator.Allocate(1);
            }
            allocTicks += Clock::Now() - start;
            for (uint32_t i = 0; i < kSponzaDescriptors; ++i)
            {
                occupancy.OnAllocate(indices[i], 1);
            }
            start = Clock::Now();
            for (uint32_t i = 0; i < kSponzaDescriptors; ++i)
            {
                allocator.Free(indices[i], 1);
            }
            freeTicks += Clock::Now() - start;
            for (uint32_t i = 0; i < kSponzaDescriptors; ++i)
            {
                occupancy.OnFree(indices[i], 1);
            }
        }
        const uint64_t ops = static_cast<uint64_t>(kSponzaDescriptors) * kSponzaRepeats;
        result.allocNs = TicksToNs(allocTicks, ops);
        result.freeNs = TicksToNs(freeTicks, ops);
        result.highWater = allocator.HighWater();
        result.memoryBytes = allocator.MemoryBytes();
        occupancy.FreeRuns(result.largestFreeRun, result.freeRuns);
        return result;
    }

    template <typename Allocator>
    RunResult RunChurn(const Sequence& sequence, bool validate)
    {
        Allocator allocator;
        allocator.Initialize(kCapacity);
        Occupancy occupancy(validate);
        std::vector<Allocation> live;
        live.reserve(kCapacity);
        RunResult result;
        for (const uint8_t size : sequence.prefillSizes)
        {
            const uint32_t first = allocator.Allocate(size);
            if (first == kInvalid)
            {
                ++result.failures;
                continue;
            }
            occupancy.OnAllocate(first, size);
            live.push_back({ first, size });
        }
        const size_t operations = sequence.freePicks.size();
        const int64_t start = Clock::Now();
        for (size_t i = 0; i < operations; ++i)
        {
            if (!live.empty())
            {
                const size_t pick = sequence.freePicks[i] % live.size();
                const Allocation victim = live[pick];
                live[pick] = live.back();
                live.pop_back();
                allocator.Free(victim.first, victim.count);
                occupancy.OnFree(victim.first, victim.count);
            }
            const uint32_t size = sequence.sizes[i];
            const uint32_t first = allocator.Allocate(size);
            if (first == kInvalid)
            {
                ++result.failures;
                continue;
            }
            occupancy.OnAllocate(first, size);
            live.push_back({ first, size });
        }
        result.pairNs = TicksToNs(Clock::Now() - start, operations);
        result.highWater = allocator.HighWater();
        result.memoryBytes = allocator.MemoryBytes();
        for (const Allocation& allocation : live)
        {
            result.live += allocation.count;
        }
        occupancy.FreeRuns(result.largestFreeRun, result.freeRuns);
        return result;
    }

    template <typename Allocator>
    bool Supports(Workload workload)
    {
        return workload != Workload::ChurnMixed || Allocator::kSupportsRanges;
    }

    template <typename Allocator>
    RunResult Run(Workload workload, const Sequence& single, const Sequence& mixed, bool validate)
    {
        switch (workload)
        {
        case Workload::SponzaLoad: return RunSponzaLoad<Allocator>(validate);
        case Workload::ChurnSingle: return RunChurn<Allocator>(single, validate);
        default: return RunChurn<Allocator>(mixed, validate);
        }
    }

    constexpr uint32_t kAllocatorCount = 3;
    const char* AllocatorName(uint32_t allocator)
    {
        switch (allocator)
        {
        case 0: return FreeListAllocator::kName;
        case 1: return BitmapAllocator::kName;
        default: return RangeListAllocator::kName;
        }
    }

    bool Supports(uint32_t allocator, Workload workload)
    {
        switch (allocator)
        {
        case 0: return Supports<FreeListAllocator>(workload);
        case 1: return Supports<BitmapAllocator>(workload);
        default: return Supports<RangeListAllocator>(workload);
        }
    }

    RunResult Run(uint32_t allocator, Workload workload, const Sequence& single, const Sequence& mixed, bool validate)
    {
        switch (allocator)
        {
        case 0: return Run<FreeListAllocator>(workload, single, mixed, validate);
        case 1: return Run<BitmapAllocator>(workload, single, mixed, validate);
        default: return Run<RangeListAllocator>(workload, single, mixed, validate);
        }
    }

    // ----- 디바이스 측정 -----

    struct MemoryUsage
    {
        uint64_t local = 0;
        uint64_t nonLocal = 0;
    };

    MemoryUsage QueryUsage(IDXGIAdapter4* adapter)
    {
        MemoryUsage usage;
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
        {
            usage.local = info.CurrentUsage;
        }
        if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &info)))
        {
            usage.nonLocal = info.CurrentUsage;
        }
        return usage;
    }

    constexpr uint32_t kHeapCapacities[] = { 1024, 16384, 65536, 262144, 1000000 };
    constexpr uint32_t kViewCalls = 20000;
    constexpr uint32_t kViewHeapSize = 4096;

    struct DeviceSamples
    {
        std::array<std::vector<double>, std::size(kHeapCapacities)> heapCreateUs;
        std::array<std::vector<double>, std::size(kHeapCapacities)> heapLocalKiB;
        std::array<std::vector<double>, std::size(kHeapCapacities)> heapNonLocalKiB;
        std::vector<double> srvTextureNs;
        std::vector<double> srvRawBufferNs;
        std::vector<double> copyNs;
    };

    RHI::ComPtr<ID3D12DescriptorHeap> CreateHeap(ID3D12Device* device, uint32_t capacity, bool shaderVisible)
    {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = capacity;
        desc.Flags = shaderVisible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        RHI::ComPtr<ID3D12DescriptorHeap> heap;
        RHI_CHECK(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)));
        return heap;
    }

    void RunDeviceRound(RHI::Device& device, ID3D12Resource* texture, ID3D12Resource* buffer, DeviceSamples& samples, bool keep)
    {
        ID3D12Device* d3d = device.Native();
        for (size_t i = 0; i < std::size(kHeapCapacities); ++i)
        {
            const MemoryUsage before = QueryUsage(device.Adapter());
            const int64_t start = Clock::Now();
            RHI::ComPtr<ID3D12DescriptorHeap> heap = CreateHeap(d3d, kHeapCapacities[i], true);
            const int64_t ticks = Clock::Now() - start;
            const MemoryUsage after = QueryUsage(device.Adapter());
            if (keep)
            {
                samples.heapCreateUs[i].push_back(Clock::ToMilliseconds(ticks) * 1000.0);
                samples.heapLocalKiB[i].push_back((static_cast<double>(after.local) - static_cast<double>(before.local)) / 1024.0);
                samples.heapNonLocalKiB[i].push_back((static_cast<double>(after.nonLocal) - static_cast<double>(before.nonLocal)) / 1024.0);
            }
        }

        const RHI::ComPtr<ID3D12DescriptorHeap> visible = CreateHeap(d3d, kViewHeapSize, true);
        const RHI::ComPtr<ID3D12DescriptorHeap> cpuOnly = CreateHeap(d3d, kViewHeapSize, false);
        const uint32_t increment = d3d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        const D3D12_CPU_DESCRIPTOR_HANDLE visibleStart = visible->GetCPUDescriptorHandleForHeapStart();
        const D3D12_CPU_DESCRIPTOR_HANDLE cpuStart = cpuOnly->GetCPUDescriptorHandleForHeapStart();
        const auto at = [increment](D3D12_CPU_DESCRIPTOR_HANDLE base, uint32_t index)
        {
            return D3D12_CPU_DESCRIPTOR_HANDLE{ base.ptr + static_cast<SIZE_T>(index % kViewHeapSize) * increment };
        };

        D3D12_SHADER_RESOURCE_VIEW_DESC textureSrv{};
        textureSrv.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        textureSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        textureSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        textureSrv.Texture2D.MipLevels = UINT_MAX;
        int64_t start = Clock::Now();
        for (uint32_t i = 0; i < kViewCalls; ++i)
        {
            d3d->CreateShaderResourceView(texture, &textureSrv, at(visibleStart, i));
        }
        const int64_t textureTicks = Clock::Now() - start;

        D3D12_SHADER_RESOURCE_VIEW_DESC bufferSrv{};
        bufferSrv.Format = DXGI_FORMAT_R32_TYPELESS;
        bufferSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        bufferSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        bufferSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        start = Clock::Now();
        for (uint32_t i = 0; i < kViewCalls; ++i)
        {
            // 업로드 링 안의 다른 위치를 가리키는 것처럼 오프셋을 바꾼다 (프레임마다 SRV를 만드는 방식).
            bufferSrv.Buffer.FirstElement = (i % 1024) * 64;
            bufferSrv.Buffer.NumElements = 20 * 64;
            d3d->CreateShaderResourceView(buffer, &bufferSrv, at(visibleStart, i));
        }
        const int64_t bufferTicks = Clock::Now() - start;

        for (uint32_t i = 0; i < kViewHeapSize; ++i)
        {
            d3d->CreateShaderResourceView(texture, &textureSrv, at(cpuStart, i));
        }
        start = Clock::Now();
        for (uint32_t i = 0; i < kViewCalls; ++i)
        {
            d3d->CopyDescriptorsSimple(1, at(visibleStart, i), at(cpuStart, i), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
        const int64_t copyTicks = Clock::Now() - start;

        if (keep)
        {
            samples.srvTextureNs.push_back(TicksToNs(textureTicks, kViewCalls));
            samples.srvRawBufferNs.push_back(TicksToNs(bufferTicks, kViewCalls));
            samples.copyNs.push_back(TicksToNs(copyTicks, kViewCalls));
        }
    }

    struct Spread
    {
        double median = 0.0;
        double min = 0.0;
        double max = 0.0;
    };

    Spread Summarize(std::vector<double> values)
    {
        Spread spread;
        if (values.empty())
        {
            return spread;
        }
        std::sort(values.begin(), values.end());
        spread.min = values.front();
        spread.max = values.back();
        spread.median = ComputePercentiles(values).median;
        return spread;
    }

    bool OpenCsv(const std::filesystem::path& path, std::ofstream& csv)
    {
        std::error_code error;
        if (path.has_parent_path())
        {
            std::filesystem::create_directories(path.parent_path(), error);
        }
        csv.open(path, std::ios::trunc);
        if (!csv)
        {
            Log::Error("Descriptor benchmark: cannot open {}", Text::ToUtf8(path.wstring()));
            return false;
        }
        return true;
    }
}

bool RunDescriptorBenchmark(RHI::Device& device, const DescriptorBenchmarkDesc& desc)
{
    const uint32_t operations = std::max(desc.operations, 1u);
    const uint32_t rounds = std::max(desc.rounds, 1u);
    Log::Info("Descriptor benchmark: heap {} descriptors, churn {} operations, sponza-load {} x {}, {} rounds (+1 warm-up round discarded)",
        kCapacity, operations, kSponzaDescriptors, kSponzaRepeats, rounds);
    const int64_t benchStart = Clock::Now();

    const Sequence single = MakeChurnSequence(operations, false);
    const Sequence mixed = MakeChurnSequence(operations, true);

    // 시간 측정. 라운드마다 할당기 순서를 돌린다.
    struct Samples
    {
        std::vector<double> allocNs;
        std::vector<double> freeNs;
        std::vector<double> pairNs;
    };
    std::array<std::array<Samples, kWorkloadCount>, kAllocatorCount> timings;
    for (uint32_t round = 0; round <= rounds; ++round)
    {
        for (uint32_t a = 0; a < kAllocatorCount; ++a)
        {
            const uint32_t allocator = (a + round) % kAllocatorCount;
            for (uint32_t w = 0; w < kWorkloadCount; ++w)
            {
                const Workload workload = static_cast<Workload>(w);
                if (!Supports(allocator, workload))
                {
                    continue;
                }
                const RunResult result = Run(allocator, workload, single, mixed, false);
                if (round == 0)
                {
                    continue;
                }
                Samples& samples = timings[allocator][w];
                samples.allocNs.push_back(result.allocNs);
                samples.freeNs.push_back(result.freeNs);
                samples.pairNs.push_back(result.pairNs);
            }
        }
    }

    std::ofstream csv;
    if (!desc.csvPath.empty() && !OpenCsv(desc.csvPath, csv))
    {
        return false;
    }
    if (csv)
    {
        csv << "allocator,workload,operations,alloc_ns_median,free_ns_median,free_alloc_pair_ns_median,free_alloc_pair_ns_min,"
               "free_alloc_pair_ns_max,failures,high_water,live_after,free_runs,largest_free_run,structure_bytes,rounds\n";
    }
    // 검사와 단편화: 같은 순서를 시간 없이 다시 돌린다 (결정적이라 한 번이면 된다).
    for (uint32_t allocator = 0; allocator < kAllocatorCount; ++allocator)
    {
        for (uint32_t w = 0; w < kWorkloadCount; ++w)
        {
            const Workload workload = static_cast<Workload>(w);
            if (!Supports(allocator, workload))
            {
                continue;
            }
            const RunResult check = Run(allocator, workload, single, mixed, true);
            const Samples& samples = timings[allocator][w];
            const Spread alloc = Summarize(samples.allocNs);
            const Spread free = Summarize(samples.freeNs);
            const Spread pair = Summarize(samples.pairNs);
            const uint64_t ops = workload == Workload::SponzaLoad ? static_cast<uint64_t>(kSponzaDescriptors) * kSponzaRepeats : operations;
            Log::Info("Descriptor benchmark {} {}: alloc {:.1f} ns, free {:.1f} ns, free+alloc {:.1f} ns (min {:.1f}, max {:.1f}); "
                "failures {}, high water {}, live {}, free runs {}, largest free run {}, structure {} bytes",
                AllocatorName(allocator), WorkloadName(workload), alloc.median, free.median, pair.median, pair.min, pair.max,
                check.failures, check.highWater, check.live, check.freeRuns, check.largestFreeRun, check.memoryBytes);
            if (csv)
            {
                csv << std::format("{},{},{},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{},{},{},{},{},{},{}\n",
                    AllocatorName(allocator), WorkloadName(workload), ops, alloc.median, free.median, pair.median, pair.min, pair.max,
                    check.failures, check.highWater, check.live, check.freeRuns, check.largestFreeRun, check.memoryBytes, rounds);
            }
        }
    }

    // 디바이스 측정. 뷰 대상 리소스는 committed로 만든다 (내용은 쓰지 않는다).
    ID3D12Device* d3d = device.Native();
    const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC textureDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 1024, 1024, 1, 11);
    const CD3DX12_RESOURCE_DESC bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(8ull * 1024 * 1024);
    RHI::ComPtr<ID3D12Resource> texture;
    RHI::ComPtr<ID3D12Resource> buffer;
    RHI_CHECK(d3d->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDesc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture)));
    RHI_CHECK(d3d->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &bufferDesc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&buffer)));
    DeviceSamples deviceSamples;
    for (uint32_t round = 0; round <= rounds; ++round)
    {
        RunDeviceRound(device, texture.Get(), buffer.Get(), deviceSamples, round != 0);
    }

    std::ofstream deviceCsv;
    if (!desc.csvPath.empty())
    {
        std::filesystem::path devicePath = desc.csvPath;
        devicePath.replace_filename(desc.csvPath.stem().wstring() + L"_device" + desc.csvPath.extension().wstring());
        if (!OpenCsv(devicePath, deviceCsv))
        {
            return false;
        }
        deviceCsv << "item,descriptors,median,min,max,unit,local_delta_kib_median,non_local_delta_kib_median,rounds\n";
    }
    const uint32_t increment = d3d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (size_t i = 0; i < std::size(kHeapCapacities); ++i)
    {
        const Spread create = Summarize(deviceSamples.heapCreateUs[i]);
        const Spread local = Summarize(deviceSamples.heapLocalKiB[i]);
        const Spread nonLocal = Summarize(deviceSamples.heapNonLocalKiB[i]);
        Log::Info("Descriptor benchmark create-heap-{}: {:.1f} us (min {:.1f}, max {:.1f}), descriptors {:.1f} KiB, "
            "DXGI local +{:.1f} KiB, non-local +{:.1f} KiB",
            kHeapCapacities[i], create.median, create.min, create.max, static_cast<double>(kHeapCapacities[i]) * increment / 1024.0,
            local.median, nonLocal.median);
        if (deviceCsv)
        {
            deviceCsv << std::format("create-heap,{},{:.2f},{:.2f},{:.2f},us,{:.1f},{:.1f},{}\n",
                kHeapCapacities[i], create.median, create.min, create.max, local.median, nonLocal.median, rounds);
        }
    }
    const struct
    {
        const char* name;
        const std::vector<double>* values;
    } views[] = {
        { "srv-texture2d", &deviceSamples.srvTextureNs },
        { "srv-raw-buffer", &deviceSamples.srvRawBufferNs },
        { "copy-descriptors-simple", &deviceSamples.copyNs },
    };
    for (const auto& view : views)
    {
        const Spread spread = Summarize(*view.values);
        Log::Info("Descriptor benchmark {}: {:.1f} ns per call (min {:.1f}, max {:.1f}, {} calls per round)",
            view.name, spread.median, spread.min, spread.max, kViewCalls);
        if (deviceCsv)
        {
            deviceCsv << std::format("{},1,{:.2f},{:.2f},{:.2f},ns,,,{}\n", view.name, spread.median, spread.min, spread.max, rounds);
        }
    }
    Log::Info("Descriptor benchmark finished in {:.1f} ms (descriptor size {} bytes)",
        Clock::ToMilliseconds(Clock::Now() - benchStart), increment);
    return true;
}
