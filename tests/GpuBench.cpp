// GPU가 필요한 측정과 검사 (M5-2). CTest에 등록하지 않는다 (GPU와 Graphics Tools가 있어야 한다).
//
//   myengine_gpu_bench [--frames N]   GPU timer 구간 하나의 비용과 timestamp 분해능 (결정 0035)
//   myengine_gpu_bench --split-check  render graph split barrier를 debug layer 아래에서 실제로 기록·제출해 본다 (결정 0036)
//
// 구간 비용: 패스 64개(각각 256x256 RT clear 하나, 또는 빈 패스) 중 K개를 GpuTimer 구간으로 감싸고 "Frame" 구간의 GPU 시간을
// K = 0, 8, 32, 63으로 비교한다. 설정을 프레임마다 돌아가며 바꿔(라운드 로빈) 시계·전력 상태의 흐름을 설정 사이에 고르게 나눈다.
#include "Core/Log.h"
#include "RenderGraph/RenderGraph.h"
#include "RHI/GpuTimer.h"
#include "RHI/RHICommon.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <numeric>
#include <string>
#include <vector>

// 앱과 같은 Agility SDK 런타임 (실행 파일 옆 D3D12/).
extern "C"
{
    __declspec(dllexport) extern const UINT D3D12SDKVersion = D3D12_SDK_VERSION;
    __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

namespace
{
    using RHI::ComPtr;

    struct Gpu
    {
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> fence;
        HANDLE event = nullptr;
        uint64_t fenceValue = 0;
        ComPtr<ID3D12InfoQueue> infoQueue;

        bool Create(bool debugLayer)
        {
            if (debugLayer)
            {
                ComPtr<ID3D12Debug> debug;
                if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
                {
                    std::printf("debug layer not available\n");
                    return false;
                }
                debug->EnableDebugLayer();
            }
            if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))))
            {
                std::printf("D3D12CreateDevice failed\n");
                return false;
            }
            if (debugLayer)
            {
                RHI_CHECK(device.As(&infoQueue));
                infoQueue->SetMessageCountLimit(4096);
            }
            D3D12_COMMAND_QUEUE_DESC queueDesc{};
            queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            RHI_CHECK(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
            RHI_CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
            RHI_CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
            RHI_CHECK(list->Close());
            RHI_CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
            event = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
            return true;
        }

        ID3D12GraphicsCommandList* Begin()
        {
            RHI_CHECK(allocator->Reset());
            RHI_CHECK(list->Reset(allocator.Get(), nullptr));
            return list.Get();
        }

        void SubmitAndWait()
        {
            RHI_CHECK(list->Close());
            ID3D12CommandList* lists[] = { list.Get() };
            queue->ExecuteCommandLists(1, lists);
            RHI_CHECK(queue->Signal(fence.Get(), ++fenceValue));
            RHI_CHECK(fence->SetEventOnCompletion(fenceValue, event));
            ::WaitForSingleObject(event, INFINITE);
        }

        // debug layer 메시지를 출력하고 (오류, 경고) 수를 돌려준 뒤 비운다.
        std::pair<uint32_t, uint32_t> DrainMessages(const char* label)
        {
            uint32_t errors = 0;
            uint32_t warnings = 0;
            if (!infoQueue)
            {
                return { 0, 0 };
            }
            const UINT64 count = infoQueue->GetNumStoredMessages();
            for (UINT64 i = 0; i < count; ++i)
            {
                SIZE_T size = 0;
                infoQueue->GetMessage(i, nullptr, &size);
                std::vector<uint8_t> storage(size);
                auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
                infoQueue->GetMessage(i, message, &size);
                if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
                {
                    ++errors;
                }
                else if (message->Severity == D3D12_MESSAGE_SEVERITY_WARNING)
                {
                    ++warnings;
                }
                else
                {
                    continue;
                }
                std::printf("  [%s] severity %d id %d: %.*s\n", label, static_cast<int>(message->Severity), static_cast<int>(message->ID),
                    static_cast<int>(message->DescriptionByteLength), message->pDescription);
            }
            infoQueue->ClearStoredMessages();
            return { errors, warnings };
        }
    };

    ComPtr<ID3D12Resource> CreateTexture(ID3D12Device* device, uint32_t size, uint16_t mips, D3D12_RESOURCE_STATES state, const wchar_t* name)
    {
        const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
        const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8B8A8_UNORM, size, size, 1, mips, 1, 0,
            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        D3D12_CLEAR_VALUE clear{};
        clear.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        ComPtr<ID3D12Resource> resource;
        RHI_CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, &clear, IID_PPV_ARGS(&resource)));
        resource->SetName(name);
        return resource;
    }

    double Median(std::vector<double> values)
    {
        std::sort(values.begin(), values.end());
        const size_t n = values.size();
        return n % 2 == 1 ? values[n / 2] : (values[n / 2 - 1] + values[n / 2]) * 0.5;
    }

    double Mean(const std::vector<double>& values)
    {
        return std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
    }

    int RunScopeBench(uint32_t frames)
    {
        Gpu gpu;
        if (!gpu.Create(false))
        {
            return 1;
        }
        RHI::GpuTimer timer;
        if (!timer.Initialize(gpu.device.Get(), gpu.queue.Get()))
        {
            return 1;
        }
        const ComPtr<ID3D12Resource> target = CreateTexture(gpu.device.Get(), 256, 1, D3D12_RESOURCE_STATE_RENDER_TARGET, L"BenchTarget");
        ComPtr<ID3D12DescriptorHeap> rtvHeap;
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heapDesc.NumDescriptors = 1;
        RHI_CHECK(gpu.device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&rtvHeap)));
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        gpu.device->CreateRenderTargetView(target.Get(), nullptr, rtv);

        constexpr uint32_t kPasses = 64;
        static std::array<std::string, kPasses> names;
        for (uint32_t i = 0; i < kPasses; ++i)
        {
            names[i] = "Pass" + std::to_string(i);
        }
        struct Config
        {
            uint32_t scopes;
            bool work;
            std::vector<double> frameMs;
        };
        std::vector<Config> configs;
        for (const bool work : { true, false })
        {
            for (const uint32_t scopes : { 0u, 8u, 32u, 63u })
            {
                configs.push_back({ scopes, work, {} });
            }
        }
        std::map<uint64_t, uint64_t> deltaHistogram; // 구간 길이(tick) → 횟수 (K = 63, 일 있음)
        std::map<uint64_t, uint64_t> emptyHistogram; // 빈 구간 길이(tick) → 횟수 (K = 63, 일 없음)
        const float color[4] = { 0.0f, 0.0f, 0.0f, 0.0f }; // 만들 때의 clear 값과 같게 (빠른 clear 경로)
        constexpr uint32_t kWarmup = 100;
        uint64_t frameIndex = 0;
        for (uint32_t round = 0; round < kWarmup + frames; ++round)
        {
            for (Config& config : configs)
            {
                ID3D12GraphicsCommandList* list = gpu.Begin();
                timer.BeginFrame(0, frameIndex);
                const uint32_t frameScope = timer.BeginScope(list, "Frame");
                for (uint32_t pass = 0; pass < kPasses; ++pass)
                {
                    const uint32_t scope = pass < config.scopes ? timer.BeginScope(list, names[pass].c_str()) : RHI::GpuTimer::kInvalidScope;
                    if (config.work)
                    {
                        list->ClearRenderTargetView(rtv, color, 0, nullptr);
                    }
                    timer.EndScope(list, scope);
                }
                timer.EndScope(list, frameScope);
                timer.EndFrame(list);
                gpu.SubmitAndWait();
                RHI::GpuTimer::FrameResult result;
                timer.Collect(0, result);
                ++frameIndex;
                if (round < kWarmup)
                {
                    continue;
                }
                config.frameMs.push_back(result.scopes[0].milliseconds);
                if (config.scopes == 63)
                {
                    for (uint32_t i = 1; i < result.scopeCount; ++i)
                    {
                        auto& histogram = config.work ? deltaHistogram : emptyHistogram;
                        ++histogram[result.scopes[i].gpuEnd - result.scopes[i].gpuBegin];
                    }
                }
            }
        }

        std::printf("GPU timestamp frequency %llu Hz, %u frames per config after %u warmup rounds\n",
            static_cast<unsigned long long>(timer.Frequency()), frames, kWarmup);
        std::printf("config,work,scopes,frame_median_ms,frame_mean_ms,frame_min_ms,per_scope_median_us,per_scope_mean_us\n");
        for (const bool work : { true, false })
        {
            const Config* base = nullptr;
            for (const Config& config : configs)
            {
                if (config.work == work && config.scopes == 0)
                {
                    base = &config;
                }
            }
            for (const Config& config : configs)
            {
                if (config.work != work)
                {
                    continue;
                }
                const double median = Median(config.frameMs);
                const double mean = Mean(config.frameMs);
                const double minimum = *std::min_element(config.frameMs.begin(), config.frameMs.end());
                const double perMedian = config.scopes > 0 ? (median - Median(base->frameMs)) * 1000.0 / config.scopes : 0.0;
                const double perMean = config.scopes > 0 ? (mean - Mean(base->frameMs)) * 1000.0 / config.scopes : 0.0;
                std::printf("%s,%d,%u,%.4f,%.4f,%.4f,%.3f,%.3f\n", work ? "clear256" : "empty", work ? 1 : 0, config.scopes, median, mean, minimum,
                    perMedian, perMean);
            }
        }
        const auto printHistogram = [](const char* label, const std::map<uint64_t, uint64_t>& histogram)
        {
            uint64_t total = 0;
            uint64_t divisor = 0;
            for (const auto& [ticks, count] : histogram)
            {
                total += count;
                divisor = std::gcd(divisor, ticks);
            }
            std::printf("%s scope lengths (ticks: count), %llu samples, gcd %llu ticks:", label, static_cast<unsigned long long>(total),
                static_cast<unsigned long long>(divisor));
            std::vector<std::pair<uint64_t, uint64_t>> sorted(histogram.begin(), histogram.end());
            std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            for (size_t i = 0; i < std::min<size_t>(sorted.size(), 8); ++i)
            {
                std::printf(" %llu: %llu", static_cast<unsigned long long>(sorted[i].first), static_cast<unsigned long long>(sorted[i].second));
            }
            std::printf(" (%zu distinct)\n", histogram.size());
        };
        printHistogram("clear256", deltaHistogram);
        printHistogram("empty", emptyHistogram);

        // 상한을 넘긴 프레임: Frame + 70 = 71개를 열면 64개만 남고 7개를 센다.
        {
            ID3D12GraphicsCommandList* list = gpu.Begin();
            timer.BeginFrame(0, frameIndex);
            const uint32_t frameScope = timer.BeginScope(list, "Frame");
            for (uint32_t i = 0; i < 70; ++i)
            {
                timer.EndScope(list, timer.BeginScope(list, names[i % kPasses].c_str()));
            }
            timer.EndScope(list, frameScope);
            timer.EndFrame(list);
            gpu.SubmitAndWait();
            RHI::GpuTimer::FrameResult result;
            timer.Collect(0, result);
            std::printf("overflow frame: scopes %u, dropped %u (expected 64, 7), run total dropped %llu\n", result.scopeCount, result.droppedScopes,
                static_cast<unsigned long long>(timer.DroppedScopesTotal()));
            if (result.scopeCount != 64 || result.droppedScopes != 7)
            {
                return 1;
            }
        }
        return 0;
    }

    // split barrier를 켠 그래프를 debug layer 아래에서 기록·제출한다. 틈 있는 RT → SRV, 밉마다 다른 시작 위치(UAV → SRV),
    // import의 시작 전이와 그래프 끝 복귀를 덮는다. 마지막으로 BEGIN과 END 사이에 리소스를 쓰는 잘못된 패스를 넣어 debug layer가
    // 그것을 잡는지(대조군) 본다.
    int RunSplitCheck()
    {
        Gpu gpu;
        if (!gpu.Create(true))
        {
            return 1;
        }
        ID3D12Device* device = gpu.device.Get();
        const ComPtr<ID3D12Resource> gbuffer = CreateTexture(device, 256, 1, D3D12_RESOURCE_STATE_COMMON, L"GBuffer");
        const ComPtr<ID3D12Resource> shadow = CreateTexture(device, 256, 1, D3D12_RESOURCE_STATE_COMMON, L"Shadow");
        const ComPtr<ID3D12Resource> output = CreateTexture(device, 256, 1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"Output");
        const ComPtr<ID3D12Resource> history = CreateTexture(device, 256, 1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"History");
        const ComPtr<ID3D12Resource> chain = CreateTexture(device, 256, 2, D3D12_RESOURCE_STATE_COMMON, L"Chain");
        ComPtr<ID3D12DescriptorHeap> rtvHeap;
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heapDesc.NumDescriptors = 4;
        RHI_CHECK(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&rtvHeap)));
        const UINT stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 4> rtvs{};
        ID3D12Resource* rtResources[] = { gbuffer.Get(), shadow.Get(), output.Get(), history.Get() };
        for (uint32_t i = 0; i < 4; ++i)
        {
            rtvs[i] = { rtvHeap->GetCPUDescriptorHandleForHeapStart().ptr + static_cast<SIZE_T>(i) * stride };
            device->CreateRenderTargetView(rtResources[i], nullptr, rtvs[i]);
        }
        const float color[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

        RG::TextureDesc desc;
        desc.width = 256;
        desc.height = 256;
        desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        RG::TextureDesc chainDesc = desc;
        chainDesc.mipLevels = 2;

        RG::RenderGraph graph;
        graph.SetSplitBarriers(true);
        uint32_t totalErrors = 0;
        uint32_t totalWarnings = 0;
        for (int frame = 0; frame < 4; ++frame)
        {
            const bool misuse = frame == 3;
            using RG::Access;
            using RG::PassType;
            const auto g = graph.ImportTexture("GBuffer", gbuffer.Get(), desc);
            const auto s = graph.ImportTexture("Shadow", shadow.Get(), desc);
            const auto o = graph.ImportTexture("Output", output.Get(), desc, RG::ImportState::Keep(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
            const auto h = graph.ImportTexture("History", history.Get(), desc, RG::ImportState::Keep(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
            const auto c = graph.ImportTexture("Chain", chain.Get(), chainDesc);
            graph.AddPass("GBuffer", PassType::Raster).Write(g, Access::RenderTarget).Write(c, Access::Uav, RG::SubresourceRange::Mip(0))
                .Execute([&](ID3D12GraphicsCommandList* list) { list->ClearRenderTargetView(rtvs[0], color, 0, nullptr); });
            graph.AddPass("Shadow", PassType::Raster).Write(s, Access::RenderTarget).Write(h, Access::RenderTarget)
                .Write(c, Access::Uav, RG::SubresourceRange::Mip(1))
                .Execute([&](ID3D12GraphicsCommandList* list)
                {
                    list->ClearRenderTargetView(rtvs[1], color, 0, nullptr);
                    list->ClearRenderTargetView(rtvs[3], color, 0, nullptr);
                    if (misuse)
                    {
                        // 잘못된 사용: GBuffer의 RT → SRV BEGIN_ONLY가 이 패스 배치에 있는데, 선언 없이 RT로 다시 쓴다.
                        list->ClearRenderTargetView(rtvs[0], color, 0, nullptr);
                    }
                });
            graph.AddPass("Lighting", PassType::Raster).Read(g, Access::SrvPixel).Read(s, Access::SrvPixel).Read(c, Access::SrvNonPixel)
                .Write(o, Access::RenderTarget)
                .Execute([&](ID3D12GraphicsCommandList* list) { list->ClearRenderTargetView(rtvs[2], color, 0, nullptr); });
            graph.AddPass("Post", PassType::Raster).Read(o, Access::SrvPixel).Write(s, Access::RenderTarget)
                .Execute([&](ID3D12GraphicsCommandList* list) { list->ClearRenderTargetView(rtvs[1], color, 0, nullptr); });
            if (!graph.Compile())
            {
                std::printf("compile failed\n");
                return 1;
            }
            const RG::CompileStats& stats = graph.Stats();
            ID3D12GraphicsCommandList* list = gpu.Begin();
            graph.Execute(list);
            gpu.SubmitAndWait();
            const auto [errors, warnings] = gpu.DrainMessages(misuse ? "misuse" : "split");
            std::printf("frame %d%s: barriers %u in %u calls, split %u -> debug layer errors %u, warnings %u\n", frame,
                misuse ? " (misuse control)" : "", stats.barriers, stats.barrierBatches, stats.splitBarriers, errors, warnings);
            if (!misuse)
            {
                totalErrors += errors;
                totalWarnings += warnings;
            }
            else if (errors == 0)
            {
                std::printf("misuse control was NOT caught by the debug layer\n");
            }
            graph.Reset();
        }
        std::printf("split check: errors %u, warnings %u over 3 frames\n", totalErrors, totalWarnings);
        return totalErrors == 0 && totalWarnings == 0 ? 0 : 1;
    }
}

int main(int argc, char** argv)
{
    uint32_t frames = 1000;
    bool splitCheck = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
        {
            frames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        }
        else if (std::strcmp(argv[i], "--split-check") == 0)
        {
            splitCheck = true;
        }
    }
    return splitCheck ? RunSplitCheck() : RunScopeBench(frames);
}
