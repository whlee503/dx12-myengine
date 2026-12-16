#include "App/CommandBenchmark.h"

#include "App/Percentiles.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Text.h"
#include "Renderer/CommandHandoff.h"
#include "Renderer/RenderCommandQueue.h"
#include "Renderer/SceneView.h"

#include <array>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace
{
    // 실행 쪽 상태. 프록시 표(번호로 쓰기)와 최적화가 일을 지우지 못하게 하는 체크섬.
    struct BenchContext
    {
        std::vector<SceneObject> table;
        uint64_t checksum = 0;
        uint64_t frames = 0;
    };

    // FrameDesc와 비슷한 크기의 프레임 값 (SceneView + 입력 시각 + 시간 + 포인터).
    struct FrameValue
    {
        Math::Mat4 viewProjection;
        Math::Vec3 lightDirection;
        float time = 0.0f;
        uint32_t drawMode = 0;
        uint32_t psIterations = 0;
        bool drawScene = false;
        int64_t inputQpc = 0;
        int64_t enqueueTicks = 0;
        void* ui = nullptr;
    };

    struct SmallValue
    {
        uint64_t value = 0;
        uint32_t flags = 0;
    };

    void ApplyUpdate(BenchContext& context, std::span<const uint32_t> ids, std::span<const SceneObject> data)
    {
        for (size_t i = 0; i < ids.size(); ++i)
        {
            context.table[ids[i]] = data[i];
        }
        context.checksum += ids.size();
    }

    void ApplyFrame(BenchContext& context, const FrameValue& frame)
    {
        context.checksum += static_cast<uint64_t>(frame.inputQpc) + frame.psIterations;
        ++context.frames;
    }

    void ApplySmall(BenchContext& context, const SmallValue& value)
    {
        context.checksum += value.value ^ value.flags;
    }

    // 게임 쪽 원본. 프레임마다 값을 조금 바꾼다.
    struct Source
    {
        std::vector<uint32_t> ids;
        std::vector<SceneObject> objects;
        FrameValue frame;
    };

    void Touch(Source& source, uint64_t frame)
    {
        for (SceneObject& object : source.objects)
        {
            object.color.x = static_cast<float>(frame & 0xFF);
        }
        source.frame.inputQpc = static_cast<int64_t>(frame);
    }

    // ---- 표현 A: 아레나 클로저 (엔진) ----
    class ArenaVariant
    {
    public:
        void Enqueue(const Source& source)
        {
            const std::span<const uint32_t> ids = m_queue.CopyArray(std::span<const uint32_t>(source.ids));
            const std::span<const SceneObject> data = m_queue.CopyArray(std::span<const SceneObject>(source.objects));
            m_queue.Enqueue([ids, data](BenchContext& context) { ApplyUpdate(context, ids, data); });
            m_queue.Enqueue([value = SmallValue{ 1, 2 }](BenchContext& context) { ApplySmall(context, value); });
            m_queue.Enqueue([value = SmallValue{ 3, 4 }](BenchContext& context) { ApplySmall(context, value); });
            m_queue.Enqueue([frame = source.frame](BenchContext& context) { ApplyFrame(context, frame); });
        }
        void Execute(BenchContext& context) { m_queue.Execute(context); }
        uint64_t LastBytes() const { return m_queue.GetStats().peakBatchBytes; }
        const CommandArena::Stats& Stats() const { return m_queue.GetStats(); }

    private:
        CommandQueue<BenchContext> m_queue;
    };

    // ---- 표현 B: std::function + std::vector ----
    class FunctionVariant
    {
    public:
        void Enqueue(const Source& source)
        {
            m_commands.emplace_back([ids = source.ids, data = source.objects](BenchContext& context) { ApplyUpdate(context, ids, data); });
            m_commands.emplace_back([value = SmallValue{ 1, 2 }](BenchContext& context) { ApplySmall(context, value); });
            m_commands.emplace_back([value = SmallValue{ 3, 4 }](BenchContext& context) { ApplySmall(context, value); });
            m_commands.emplace_back([frame = source.frame](BenchContext& context) { ApplyFrame(context, frame); });
        }
        void Execute(BenchContext& context)
        {
            for (std::function<void(BenchContext&)>& command : m_commands)
            {
                command(context);
            }
            m_commands.clear();
        }
        uint64_t LastBytes() const { return 0; }

    private:
        std::vector<std::function<void(BenchContext&)>> m_commands;
    };

    // ---- 표현 C: 타입 있는 명령(std::variant) + 바이트 버퍼 ----
    class TypedVariant
    {
    public:
        struct UpdateCommand
        {
            size_t idsOffset = 0;
            size_t dataOffset = 0;
            size_t count = 0;
        };
        using Command = std::variant<UpdateCommand, SmallValue, FrameValue>;

        void Enqueue(const Source& source)
        {
            UpdateCommand update;
            update.count = source.ids.size();
            update.idsOffset = Append(source.ids.data(), source.ids.size() * sizeof(uint32_t), alignof(uint32_t));
            update.dataOffset = Append(source.objects.data(), source.objects.size() * sizeof(SceneObject), alignof(SceneObject));
            m_commands.emplace_back(update);
            m_commands.emplace_back(SmallValue{ 1, 2 });
            m_commands.emplace_back(SmallValue{ 3, 4 });
            m_commands.emplace_back(source.frame);
        }
        void Execute(BenchContext& context)
        {
            for (const Command& command : m_commands)
            {
                std::visit([&](const auto& value)
                {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, UpdateCommand>)
                    {
                        const auto* ids = reinterpret_cast<const uint32_t*>(m_bytes.data() + value.idsOffset);
                        const auto* data = reinterpret_cast<const SceneObject*>(m_bytes.data() + value.dataOffset);
                        ApplyUpdate(context, { ids, value.count }, { data, value.count });
                    }
                    else if constexpr (std::is_same_v<T, SmallValue>)
                    {
                        ApplySmall(context, value);
                    }
                    else
                    {
                        ApplyFrame(context, value);
                    }
                }, command);
            }
            m_lastBytes = m_bytes.size() + m_commands.size() * sizeof(Command);
            m_commands.clear();
            m_bytes.clear();
        }
        uint64_t LastBytes() const { return m_lastBytes; }

    private:
        size_t Append(const void* data, size_t size, size_t alignment)
        {
            // std::vector<std::byte>의 메모리는 new로 잡아 16바이트 정렬이다. 오프셋만 맞추면 된다.
            const size_t offset = (m_bytes.size() + alignment - 1) & ~(alignment - 1);
            m_bytes.resize(offset + size);
            if (size != 0)
            {
                std::memcpy(m_bytes.data() + offset, data, size);
            }
            return offset;
        }

        std::vector<Command> m_commands;
        std::vector<std::byte> m_bytes;
        uint64_t m_lastBytes = 0;
    };

    struct Samples
    {
        std::vector<double> enqueueUs;
        std::vector<double> executeUs;
        std::vector<double> totalUs;
        uint64_t bytes = 0;
    };

    template <class Variant>
    void RunFrames(Variant& variant, Source& source, BenchContext& context, uint32_t warmup, uint32_t frames, Samples& samples, uint64_t& frameCounter)
    {
        for (uint32_t i = 0; i < warmup + frames; ++i)
        {
            Touch(source, ++frameCounter);
            const int64_t start = Clock::Now();
            variant.Enqueue(source);
            const int64_t enqueued = Clock::Now();
            variant.Execute(context);
            const int64_t executed = Clock::Now();
            if (i >= warmup)
            {
                samples.enqueueUs.push_back(Clock::ToMilliseconds(enqueued - start) * 1000.0);
                samples.executeUs.push_back(Clock::ToMilliseconds(executed - enqueued) * 1000.0);
                samples.totalUs.push_back(Clock::ToMilliseconds(executed - start) * 1000.0);
            }
        }
        samples.bytes = variant.LastBytes();
    }
}

bool RunCommandBenchmark(const CommandBenchmarkDesc& desc)
{
    static constexpr std::array<uint32_t, 3> kObjectCounts = { 1, 1000, 10000 };
    static constexpr std::array<const char*, 3> kVariantNames = { "arena", "function", "variant" };
    Log::Info("Command benchmark: {} frames x {} rounds per variant (warmup {} per round), objects 1 / 1000 / 10000",
        desc.frames, desc.rounds, desc.warmupFrames);

    std::string csv = "variant,objects,samples,enqueue_median_us,enqueue_p95_us,execute_median_us,execute_p95_us,total_median_us,total_p95_us,batch_bytes\n";
    uint64_t checksum = 0;
    for (const uint32_t objects : kObjectCounts)
    {
        Source source;
        source.ids.resize(objects);
        source.objects.resize(objects);
        for (uint32_t i = 0; i < objects; ++i)
        {
            // 번호를 섞어 둔다 (실제 프록시 번호는 생성·파괴로 흩어진다).
            source.ids[i] = (i * 7919u) % objects;
            source.objects[i].world = Math::Mat4::Identity();
        }
        BenchContext context;
        context.table.resize(objects);

        ArenaVariant arena;
        FunctionVariant function;
        TypedVariant typed;
        std::array<Samples, 3> samples;
        uint64_t frameCounter = 0;
        for (uint32_t round = 0; round < desc.rounds; ++round)
        {
            for (uint32_t k = 0; k < 3; ++k)
            {
                const uint32_t variant = (round + k) % 3;
                switch (variant)
                {
                case 0: RunFrames(arena, source, context, desc.warmupFrames, desc.frames, samples[0], frameCounter); break;
                case 1: RunFrames(function, source, context, desc.warmupFrames, desc.frames, samples[1], frameCounter); break;
                default: RunFrames(typed, source, context, desc.warmupFrames, desc.frames, samples[2], frameCounter); break;
                }
            }
        }
        checksum += context.checksum;
        for (uint32_t v = 0; v < 3; ++v)
        {
            Samples& s = samples[v];
            const size_t count = s.totalUs.size();
            const Percentiles enqueue = ComputePercentiles(s.enqueueUs);
            const Percentiles execute = ComputePercentiles(s.executeUs);
            const Percentiles total = ComputePercentiles(s.totalUs);
            Log::Info("Command benchmark {} objects {}: median / p95 us | enqueue {:.3f} / {:.3f} | execute {:.3f} / {:.3f} | "
                "total {:.3f} / {:.3f} | batch bytes {} ({} samples)",
                kVariantNames[v], objects, enqueue.median, enqueue.p95, execute.median, execute.p95, total.median, total.p95, s.bytes, count);
            csv += std::format("{},{},{},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{}\n", kVariantNames[v], objects, count,
                enqueue.median, enqueue.p95, execute.median, execute.p95, total.median, total.p95, s.bytes);
        }
        const CommandArena::Stats& arenaStats = arena.Stats();
        Log::Info("Command benchmark arena objects {}: block allocations {} ({:.1f} KiB reserved), peak batch {} bytes",
            objects, arenaStats.blockAllocations, static_cast<double>(arenaStats.reservedBytes) / 1024.0, arenaStats.peakBatchBytes);
    }
    Log::Info("Command benchmark checksum {}", checksum);

    if (!desc.csvPath.empty())
    {
        std::ofstream file(desc.csvPath, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!file)
        {
            Log::Error("Cannot open command benchmark CSV {}", Text::ToUtf8(desc.csvPath.wstring()));
            return false;
        }
        file << csv;
        Log::Info("Command benchmark written to {}", Text::ToUtf8(desc.csvPath.wstring()));
    }
    return true;
}

bool RunHandoffBenchmark(const HandoffBenchmarkDesc& desc)
{
    const uint32_t iterations = std::max(desc.iterations, 100u);
    Log::Info("Handoff benchmark: {} iterations x {} rounds", iterations, desc.rounds);
    struct Item
    {
        void* object = nullptr;
        uint64_t fence = 0;
    };
    std::vector<Item> items;
    items.reserve(iterations);
    std::mutex mutex;
    std::vector<double> plainNs, lockedNs, flushUs, inlineUs;
    uint64_t checksum = 0;

    // 렌더 스레드 흉내: 빈 묶음을 실행한다 (명령 큐 하나를 비운다).
    struct Empty {};
    CommandQueue<Empty> queue;
    Empty context;
    BatchHandoff handoff;
    BatchHandoff::Callbacks callbacks;
    callbacks.execute = [&](uint64_t, int64_t) { queue.Execute(context); };
    handoff.Start(std::move(callbacks));

    for (uint32_t round = 0; round < desc.rounds; ++round)
    {
        // 잠금 없는 push_back (지금의 지연 삭제 큐 Release).
        items.clear();
        int64_t start = Clock::Now();
        for (uint32_t i = 0; i < iterations; ++i)
        {
            items.push_back({ &items, i });
        }
        plainNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1.0e6 / iterations);
        checksum += items.size();

        // std::mutex로 감싼 push_back (스레드 안전한 큐를 만들었을 때의 Release, 경합 없음).
        items.clear();
        start = Clock::Now();
        for (uint32_t i = 0; i < iterations; ++i)
        {
            std::scoped_lock lock(mutex);
            items.push_back({ &items, i });
        }
        lockedNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1.0e6 / iterations);
        checksum += items.size();

        // flush 왕복: 넘기고 끝날 때까지 기다린다. 하나씩 잰다.
        for (uint32_t i = 0; i < iterations / 10; ++i)
        {
            const int64_t t0 = Clock::Now();
            handoff.Submit();
            handoff.WaitUntilCompleted(handoff.Submitted());
            flushUs.push_back(Clock::ToMilliseconds(Clock::Now() - t0) * 1000.0);
        }
        // 같은 일을 이 스레드에서 바로 (단일 스레드 모드의 flush).
        for (uint32_t i = 0; i < iterations / 10; ++i)
        {
            const int64_t t0 = Clock::Now();
            queue.Execute(context);
            inlineUs.push_back(Clock::ToMilliseconds(Clock::Now() - t0) * 1000.0);
        }
    }
    handoff.Stop();

    const Percentiles plain = ComputePercentiles(plainNs);
    const Percentiles locked = ComputePercentiles(lockedNs);
    const Percentiles flush = ComputePercentiles(flushUs);
    const Percentiles inlined = ComputePercentiles(inlineUs);
    Log::Info("Handoff benchmark: release push_back without lock {:.2f} ns, with std::mutex {:.2f} ns (median of {} rounds, per call)",
        plain.median, locked.median, desc.rounds);
    Log::Info("Handoff benchmark: flush round trip to the render thread median {:.2f} us p95 {:.2f} us, same on one thread median {:.3f} us "
        "p95 {:.3f} us ({} samples, checksum {})", flush.median, flush.p95, inlined.median, inlined.p95, flushUs.size(), checksum);
    if (!desc.csvPath.empty())
    {
        std::ofstream file(desc.csvPath, std::ios::out | std::ios::trunc);
        if (!file)
        {
            Log::Error("Cannot open handoff benchmark CSV {}", Text::ToUtf8(desc.csvPath.wstring()));
            return false;
        }
        file << "item,unit,median,p95,samples\n";
        file << std::format("release_push_back_plain,ns_per_call,{:.3f},{:.3f},{}\n", plain.median, plain.p95, desc.rounds);
        file << std::format("release_push_back_mutex,ns_per_call,{:.3f},{:.3f},{}\n", locked.median, locked.p95, desc.rounds);
        file << std::format("flush_round_trip_render_thread,us,{:.3f},{:.3f},{}\n", flush.median, flush.p95, flushUs.size());
        file << std::format("flush_same_thread,us,{:.4f},{:.4f},{}\n", inlined.median, inlined.p95, inlineUs.size());
    }
    return true;
}
