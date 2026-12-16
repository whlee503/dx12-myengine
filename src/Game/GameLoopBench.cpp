#include "Game/GameLoopBench.h"

#include "Game/CharacterBench.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Game/GameLoop.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace
{
    using namespace Game;

    // 합성 시계: 10 MHz (환경 A의 QPC와 같은 주파수).
    constexpr int64_t kFrequency = 10'000'000;

    int64_t MsToTicks(double ms)
    {
        return static_cast<int64_t>(std::llround(ms * static_cast<double>(kFrequency) / 1000.0));
    }

    struct Stats
    {
        double mean = 0.0;
        double stddev = 0.0;
        double minValue = 0.0;
        double maxValue = 0.0;
    };

    Stats Compute(const std::vector<double>& values)
    {
        Stats s;
        if (values.empty())
        {
            return s;
        }
        double sum = 0.0;
        s.minValue = values.front();
        s.maxValue = values.front();
        for (const double v : values)
        {
            sum += v;
            s.minValue = std::min(s.minValue, v);
            s.maxValue = std::max(s.maxValue, v);
        }
        s.mean = sum / static_cast<double>(values.size());
        double sq = 0.0;
        for (const double v : values)
        {
            sq += (v - s.mean) * (v - s.mean);
        }
        s.stddev = std::sqrt(sq / static_cast<double>(values.size()));
        return s;
    }

    double Median(std::vector<double> values)
    {
        if (values.empty())
        {
            return 0.0;
        }
        std::sort(values.begin(), values.end());
        const size_t n = values.size();
        return n % 2 == 1 ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
    }

    std::ofstream OpenCsv(const std::filesystem::path& dir, const char* name, const char* header)
    {
        std::ofstream csv(dir / name, std::ios::trunc);
        csv << header << "\n";
        return csv;
    }

    // ---- tick-cost ---------------------------------------------------------------------------------------------------
    void BenchTickCost(const std::filesystem::path& dir)
    {
        constexpr uint32_t kSteps = 2'000'000;
        constexpr uint32_t kRounds = 5;
        std::mt19937 rng(7);
        std::vector<TickInput> inputs(64);
        for (TickInput& input : inputs)
        {
            input.buttons = rng() & 0xffu;
            input.mouseDx = static_cast<int32_t>(rng() % 21) - 10;
        }
        const float dt = 1.0f / 60.0f;
        std::vector<double> stepNs;
        std::vector<double> hashNs;
        std::vector<double> blendNs;
        uint64_t sink = 0;
        float sinkF = 0.0f;
        for (uint32_t round = 0; round < kRounds; ++round)
        {
            WorldState state = InitialWorld();
            int64_t start = Clock::Now();
            for (uint32_t i = 0; i < kSteps; ++i)
            {
                StepWorld(state, inputs[i & 63], dt);
            }
            stepNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / kSteps);
            start = Clock::Now();
            for (uint32_t i = 0; i < kSteps; ++i)
            {
                state.tick = i;
                sink ^= HashWorld(state);
            }
            hashNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / kSteps);
            const WorldState previous = state;
            StepWorld(state, inputs[1], dt);
            start = Clock::Now();
            for (uint32_t i = 0; i < kSteps; ++i)
            {
                const BodyPose pose = BlendBody(previous.player, state.player, static_cast<double>(i & 1023) / 1024.0, dt, RenderBlend::Interpolate);
                sinkF += pose.position.x;
            }
            blendNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / kSteps);
            sink ^= HashWorld(state);
        }
        std::ofstream csv = OpenCsv(dir, "tick-cost.csv", "round,step_ns,hash_ns,blend_ns");
        for (uint32_t i = 0; i < kRounds; ++i)
        {
            csv << std::format("{},{:.3f},{:.3f},{:.3f}\n", i, stepNs[i], hashNs[i], blendNs[i]);
        }
        Log::Info("Loop bench tick cost ({} steps x {} rounds, median): StepWorld {:.2f} ns, HashWorld {:.2f} ns, BlendBody {:.2f} ns (sink {:x} {:.1f})",
            kSteps, kRounds, Median(stepNs), Median(hashNs), Median(blendNs), sink & 0xff, sinkF > 0.0f ? 1.0f : 0.0f);
    }

    // ---- max-steps ---------------------------------------------------------------------------------------------------
    struct SpiralScenario
    {
        const char* name;
        double renderMs;   // 스텝 밖 프레임 비용
        double tickMs;     // 스텝 하나 비용
        double hitchAtMs;  // 이 시각 뒤 첫 프레임에 hitchMs를 더한다 (0이면 없음)
        double hitchMs;
    };

    void BenchMaxSteps(const std::filesystem::path& dir)
    {
        const SpiralScenario scenarios[] = {
            { "light (render 2.78, tick 0.0003)", 2.78, 0.0003, 0.0, 0.0 },
            { "slow render 40 ms", 40.0, 0.0003, 0.0, 0.0 },
            { "slow render 80 ms", 80.0, 0.0003, 0.0, 0.0 },
            { "heavy tick 12 ms", 2.78, 12.0, 0.0, 0.0 },
            { "tick over budget 18 ms", 2.78, 18.0, 0.0, 0.0 },
            { "hitch 100 ms", 2.78, 0.0003, 1000.0, 100.0 },
            { "hitch 250 ms", 2.78, 0.0003, 1000.0, 250.0 },
            { "hitch 1000 ms", 2.78, 0.0003, 1000.0, 1000.0 },
        };
        const uint32_t maxStepsList[] = { 1, 2, 3, 4, 6, 8, 0 };
        constexpr double kWallLimitMs = 10'000.0;
        constexpr double kDivergeMs = 2'000.0;
        std::ofstream csv = OpenCsv(dir, "max-steps.csv",
            "scenario,max_steps,frames,mean_frame_ms,max_frame_ms,max_frame_after_hitch_ms,catch_up_frames,max_steps_in_frame,sim_over_wall_pct,dropped_steps,diverged");
        for (const SpiralScenario& sc : scenarios)
        {
            for (const uint32_t maxSteps : maxStepsList)
            {
                FixedStepClock clock(60, maxSteps, kFrequency);
                double wallMs = 0.0;
                double lastFrameMs = sc.renderMs;
                uint64_t frames = 0;
                double maxFrame = 0.0;
                double maxAfterHitch = 0.0;
                uint32_t stepsMaxInFrame = 0;
                uint64_t catchUpFrames = 0;
                bool hitched = false;
                bool catchingUp = false;
                bool diverged = false;
                while (wallMs < kWallLimitMs)
                {
                    const StepPlan plan = clock.Advance(MsToTicks(lastFrameMs));
                    double frameMs = sc.renderMs + plan.steps * sc.tickMs;
                    if (sc.hitchMs > 0.0 && !hitched && wallMs >= sc.hitchAtMs)
                    {
                        frameMs += sc.hitchMs;
                        hitched = true;
                        catchingUp = true;
                    }
                    else if (catchingUp)
                    {
                        // 히치 다음 프레임부터: 스텝이 2 이상인 동안을 따라잡기로 센다.
                        if (plan.steps >= 2)
                        {
                            ++catchUpFrames;
                            maxAfterHitch = std::max(maxAfterHitch, frameMs);
                        }
                        else
                        {
                            catchingUp = false;
                        }
                    }
                    stepsMaxInFrame = std::max(stepsMaxInFrame, plan.steps);
                    maxFrame = std::max(maxFrame, frameMs);
                    lastFrameMs = frameMs;
                    wallMs += frameMs;
                    ++frames;
                    if (frameMs > kDivergeMs)
                    {
                        diverged = true;
                        break;
                    }
                }
                const double simMs = static_cast<double>(clock.TotalSteps()) * 1000.0 / 60.0;
                csv << std::format("\"{}\",{},{},{:.3f},{:.3f},{:.3f},{},{},{:.2f},{},{}\n", sc.name, maxSteps, frames, wallMs / static_cast<double>(frames),
                    maxFrame, maxAfterHitch, catchUpFrames, stepsMaxInFrame, 100.0 * simMs / wallMs, clock.TotalDropped(), diverged ? 1 : 0);
                Log::Info("Loop bench max steps: {} | max {}: frames {}, max frame {:.2f} ms (after hitch {:.2f}, {} catch-up frames), "
                    "max steps/frame {}, sim/wall {:.1f} %, dropped {}{}",
                    sc.name, maxSteps == 0 ? std::string("unlimited") : std::to_string(maxSteps), frames, maxFrame, maxAfterHitch, catchUpFrames,
                    stepsMaxInFrame, 100.0 * simMs / wallMs, clock.TotalDropped(), diverged ? ", DIVERGED" : "");
            }
        }
    }

    // ---- 프레임 시간 패턴 ------------------------------------------------------------------------------------------------
    struct FramePattern
    {
        const char* name;
        double periodMs;
        double jitterMs; // ± 균등
    };

    std::vector<double> MakeFrameTimes(const FramePattern& p, double durationMs, uint32_t seed)
    {
        std::mt19937 rng(seed);
        std::uniform_real_distribution<double> jitter(-p.jitterMs, p.jitterMs);
        std::vector<double> times;
        double t = 0.0;
        while (t < durationMs)
        {
            t += std::max(0.05, p.periodMs + jitter(rng));
            times.push_back(t);
        }
        return times;
    }

    // ---- render-blend ------------------------------------------------------------------------------------------------
    void BenchRenderBlend(const std::filesystem::path& dir)
    {
        const FramePattern patterns[] = {
            { "vsync off 0.45 ms", 0.45, 0.15 },
            { "359 Hz", 2.780, 0.02 },
            { "144 Hz", 6.944, 0.05 },
            { "60 Hz (59.94)", 16.683, 0.1 },
            { "40 fps", 25.0, 1.0 },
        };
        const RenderBlend blends[] = { RenderBlend::Interpolate, RenderBlend::Extrapolate, RenderBlend::Current };
        constexpr double kDurationMs = 6000.0;
        constexpr double kHalfPeriodMs = 500.0; // 오른쪽 0.5 s, 왼쪽 0.5 s
        const double speed = WorldConstants::kWalkSpeed;
        const double stepMs = 1000.0 / 60.0;
        std::ofstream csv = OpenCsv(dir, "render-blend.csv",
            "pattern,blend,frames,mean_abs_error_mm,max_abs_error_mm,steady_lag_ms,steady_judder_pct,overshoot_beyond_sim_mm");
        for (const FramePattern& pattern : patterns)
        {
            const std::vector<double> times = MakeFrameTimes(pattern, kDurationMs, 11);
            for (const RenderBlend blend : blends)
            {
                GameLoopSettings settings;
                settings.stepsPerSecond = 60; // M9-2 측정 조건 그대로 (기본은 M9-3에서 120 Hz, 결정 0058)
                settings.blend = blend;
                settings.maxSteps = 0;
                GameLoop loop(settings, kFrequency);
                // M9-3: 시작 위치가 그레이박스 시작 지점이다. 그 기준으로 잰다 (가는 길 x −4.5 → −2.5에 바닥 이음매가 있고 막는 것은 없다).
                const double originX = loop.Current().player.position.x;
                double previousMs = 0.0;
                double previousX = 0.0;
                bool havePrevious = false;
                std::vector<double> absError;
                std::vector<double> lags;
                std::vector<double> judder;
                double simMin = 0.0;
                double simMax = 0.0;
                double overshoot = 0.0;
                for (const double t : times)
                {
                    // 입력: 0.5 s마다 오른쪽 ↔ 왼쪽. 플레이어는 +X를 보므로 오른쪽 = -Z가 아니라 오른손 방향이다. 여기서는 Forward/Back을 쓴다
                    // (yaw π/2에서 Forward = +X).
                    const bool forwardPhase = static_cast<int64_t>(std::floor(t / kHalfPeriodMs)) % 2 == 0;
                    loop.AddInputSample(forwardPhase ? kButtonForward : kButtonBack, 0, 0, 0);
                    const FrameResult r = loop.Advance(MsToTicks(t - previousMs));
                    const double x = r.player.position.x - originX;
                    simMin = std::min(simMin, loop.Current().player.position.x - originX);
                    simMax = std::max(simMax, loop.Current().player.position.x - originX);
                    overshoot = std::max({ overshoot, x - simMax, simMin - x });
                    // 실제 궤적: 입력이 바뀌는 순간 바로 방향을 바꾸는 삼각파 (0 → 2 m → 0 ...).
                    const double phase = std::fmod(t, 2.0 * kHalfPeriodMs);
                    const double truth = speed * (phase < kHalfPeriodMs ? phase : 2.0 * kHalfPeriodMs - phase) / 1000.0;
                    const double error = x - truth;
                    if (t > 200.0)
                    {
                        absError.push_back(std::fabs(error) * 1000.0);
                        // 등속 구간: 가까운 전환에서 스텝 셋 + 프레임 하나 넘게 떨어진 프레임.
                        const double distance = std::min(std::fmod(t, kHalfPeriodMs), kHalfPeriodMs - std::fmod(t, kHalfPeriodMs));
                        if (distance > 3.0 * stepMs + pattern.periodMs * 2.0 && havePrevious)
                        {
                            const double v = forwardPhase ? speed : -speed;
                            lags.push_back(-error / v * 1000.0);
                            const double shownV = (x - previousX) / ((t - previousMs) / 1000.0);
                            judder.push_back((shownV - v) / speed * 100.0);
                        }
                    }
                    previousX = x;
                    previousMs = t;
                    havePrevious = true;
                }
                const Stats e = Compute(absError);
                const Stats lag = Compute(lags);
                double judderRms = 0.0;
                for (const double j : judder)
                {
                    judderRms += j * j;
                }
                judderRms = judder.empty() ? 0.0 : std::sqrt(judderRms / static_cast<double>(judder.size()));
                csv << std::format("\"{}\",{},{},{:.3f},{:.3f},{:.3f},{:.2f},{:.3f}\n", pattern.name, RenderBlendName(blend), times.size(), e.mean,
                    e.maxValue, lag.mean, judderRms, overshoot * 1000.0);
                Log::Info("Loop bench render blend: {} | {}: error mean {:.1f} mm max {:.1f} mm, steady lag {:.2f} ms, judder RMS {:.1f} %, "
                    "overshoot beyond simulated {:.1f} mm",
                    pattern.name, RenderBlendName(blend), e.mean, e.maxValue, lag.mean, judderRms, overshoot * 1000.0);
            }
        }
    }

    // ---- mouse-split -------------------------------------------------------------------------------------------------
    void BenchMouseSplit(const std::filesystem::path& dir)
    {
        const FramePattern patterns[] = {
            { "144 Hz", 6.944, 0.3 },
            { "60 Hz", 16.683, 0.5 },
            { "40 fps", 25.0, 1.0 },
            { "30 fps", 33.33, 1.0 },
            { "20 fps", 50.0, 2.0 },
        };
        const MouseSplit splits[] = { MouseSplit::Even, MouseSplit::FirstStep };
        constexpr double kCountsPerMs = 2.0; // 1000 Hz 마우스, 1 ms마다 2 count
        constexpr double kDurationMs = 5000.0;
        std::ofstream csv = OpenCsv(dir, "mouse-split.csv", "pattern,split,ticks,mean_counts_per_tick,stddev,cv_pct,min,max,total_in,total_applied");
        for (const FramePattern& pattern : patterns)
        {
            const std::vector<double> times = MakeFrameTimes(pattern, kDurationMs, 23);
            for (const MouseSplit split : splits)
            {
                FixedStepClock clock(60, 0, kFrequency);
                TickInputBuilder builder(split);
                double previousMs = 0.0;
                int64_t countsIn = 0;
                int64_t countsApplied = 0;
                std::vector<double> perTick;
                for (const double t : times)
                {
                    const int64_t mouse = static_cast<int64_t>(std::floor(t)) * static_cast<int64_t>(kCountsPerMs)
                        - static_cast<int64_t>(std::floor(previousMs)) * static_cast<int64_t>(kCountsPerMs);
                    countsIn += mouse;
                    builder.AddSample(0, 0, static_cast<int32_t>(mouse), 0);
                    const StepPlan plan = clock.Advance(MsToTicks(t - previousMs));
                    for (uint32_t i = 0; i < plan.steps; ++i)
                    {
                        const TickInput input = builder.Take(i, plan.steps);
                        countsApplied += input.mouseDx;
                        if (t > 500.0)
                        {
                            perTick.push_back(input.mouseDx);
                        }
                    }
                    previousMs = t;
                }
                const Stats s = Compute(perTick);
                csv << std::format("\"{}\",{},{},{:.3f},{:.3f},{:.2f},{:.0f},{:.0f},{},{}\n", pattern.name, MouseSplitName(split), perTick.size(),
                    s.mean, s.stddev, 100.0 * s.stddev / s.mean, s.minValue, s.maxValue, countsIn, countsApplied);
                Log::Info("Loop bench mouse split: {} | {}: counts per step mean {:.2f} CV {:.1f} % (min {:.0f}, max {:.0f}), in {} applied {} (rest pending)",
                    pattern.name, MouseSplitName(split), s.mean, 100.0 * s.stddev / s.mean, s.minValue, s.maxValue, countsIn, countsApplied);
            }
        }
    }

    // ---- tap-sampling ------------------------------------------------------------------------------------------------
    void BenchTapSampling(const std::filesystem::path& dir)
    {
        const FramePattern patterns[] = {
            { "vsync off 0.45 ms", 0.45, 0.15 },
            { "359 Hz", 2.780, 0.02 },
            { "60 Hz", 16.683, 0.1 },
            { "30 fps", 33.33, 1.0 },
        };
        const double tapLengths[] = { 3.0, 8.0, 12.0, 20.0, 40.0 };
        const ButtonSampling samplings[] = { ButtonSampling::Latched, ButtonSampling::Held };
        constexpr uint32_t kTaps = 2000;
        std::ofstream csv = OpenCsv(dir, "tap-sampling.csv", "pattern,tap_ms,sampling,taps,seen_by_a_step_pct,mean_steps_with_button");
        for (const FramePattern& pattern : patterns)
        {
            for (const double tapMs : tapLengths)
            {
                // 탭: 시작 시각을 무작위로, 간격 80~200 ms.
                std::mt19937 rng(static_cast<uint32_t>(tapMs * 100.0) + 5);
                std::vector<double> starts;
                double t = 100.0;
                for (uint32_t i = 0; i < kTaps; ++i)
                {
                    t += std::uniform_real_distribution<double>(80.0, 200.0)(rng);
                    starts.push_back(t);
                }
                const std::vector<double> times = MakeFrameTimes(pattern, t + 300.0, 31);
                for (const ButtonSampling sampling : samplings)
                {
                    FixedStepClock clock(60, 0, kFrequency);
                    TickInputBuilder builder(MouseSplit::Even, sampling);
                    std::vector<uint32_t> stepsWithButton(kTaps, 0);
                    size_t tap = 0; // 다음에 시작할 탭
                    double previousMs = 0.0;
                    for (const double now : times)
                    {
                        // 이 샘플링 전에 시작한 마지막 탭.
                        while (tap < starts.size() && starts[tap] <= now)
                        {
                            ++tap;
                        }
                        uint32_t held = 0;
                        uint32_t pressed = 0;
                        if (tap > 0)
                        {
                            const double start = starts[tap - 1];
                            held = now < start + tapMs ? kButtonJump : 0;
                            pressed = start > previousMs ? kButtonJump : 0;
                        }
                        builder.AddSample(held, pressed, 0, 0);
                        const StepPlan plan = clock.Advance(MsToTicks(now - previousMs));
                        for (uint32_t i = 0; i < plan.steps; ++i)
                        {
                            const TickInput input = builder.Take(i, plan.steps);
                            if ((input.buttons & kButtonJump) != 0 && tap > 0)
                            {
                                ++stepsWithButton[tap - 1];
                            }
                        }
                        previousMs = now;
                    }
                    uint32_t seen = 0;
                    double stepSum = 0.0;
                    for (const uint32_t steps : stepsWithButton)
                    {
                        seen += steps > 0 ? 1 : 0;
                        stepSum += steps;
                    }
                    csv << std::format("\"{}\",{},{},{},{:.2f},{:.3f}\n", pattern.name, tapMs, ButtonSamplingName(sampling), kTaps,
                        100.0 * seen / kTaps, stepSum / kTaps);
                    Log::Info("Loop bench tap sampling: {} | tap {} ms | {}: seen by a step {:.1f} %, steps with the button mean {:.2f}",
                        pattern.name, tapMs, ButtonSamplingName(sampling), 100.0 * seen / kTaps, stepSum / kTaps);
                }
            }
        }
    }

    // ---- determinism -------------------------------------------------------------------------------------------------
    // 벽시계에 매인 스크립트 입력: 무작위 동작 조합과 마우스 이동이 50~400 ms마다 바뀐다.
    struct ScriptedInput
    {
        struct Segment
        {
            double endMs;
            uint32_t buttons;
            int32_t mousePerMs;
        };
        std::vector<Segment> segments;

        explicit ScriptedInput(double durationMs, uint32_t seed)
        {
            std::mt19937 rng(seed);
            double t = 0.0;
            while (t < durationMs)
            {
                t += std::uniform_real_distribution<double>(50.0, 400.0)(rng);
                segments.push_back({ t, rng() & 0xdfu, static_cast<int32_t>(rng() % 7) - 3 });
            }
        }

        const Segment& At(double t) const
        {
            for (const Segment& s : segments)
            {
                if (t < s.endMs)
                {
                    return s;
                }
            }
            return segments.back();
        }
    };

    struct DeterminismRun
    {
        std::string name;
        uint64_t frames = 0;
        uint64_t steps = 0;
        uint64_t hash = 0;
        uint64_t mismatches = 0;
        float x = 0.0f;
    };

    DeterminismRun RunScripted(const char* name, const GameLoopSettings& settings, const std::vector<double>& times, const ScriptedInput& script,
        InputRecordWriter* recorder, const InputRecording* replay)
    {
        GameLoop loop(settings, kFrequency);
        loop.SetRecorder(recorder);
        loop.SetReplay(replay);
        double previousMs = 0.0;
        uint32_t previousButtons = 0;
        uint64_t frames = 0;
        for (const double t : times)
        {
            const ScriptedInput::Segment& s = script.At(t);
            const int32_t mouse = static_cast<int32_t>((std::floor(t) - std::floor(previousMs)) * s.mousePerMs);
            loop.AddInputSample(s.buttons, s.buttons & ~previousButtons, mouse, 0);
            previousButtons = s.buttons;
            loop.Advance(MsToTicks(t - previousMs));
            previousMs = t;
            ++frames;
            if (replay != nullptr && loop.ReplayFinished())
            {
                break;
            }
        }
        return { name, frames, loop.Steps(), loop.Hash(), loop.ReplayMismatches(), loop.Current().player.position.x };
    }

    bool BenchDeterminism(const std::filesystem::path& dir)
    {
        constexpr double kDurationMs = 20'000.0;
        const ScriptedInput script(kDurationMs, 99);
        const FramePattern recordPattern{ "random 0.3~40 ms", 20.15, 19.85 };
        const std::filesystem::path recordPath = dir / "determinism-record.bin";
        GameLoopSettings fixed;
        fixed.stepsPerSecond = 60; // M9-2 측정 조건 그대로
        fixed.maxSteps = 4;
        std::vector<DeterminismRun> runs;
        {
            InputRecordWriter writer;
            std::string error;
            if (!writer.Open(recordPath, fixed.stepsPerSecond, error))
            {
                Log::Error("Loop bench determinism: cannot write {}: {}", recordPath.string(), error);
                return false;
            }
            runs.push_back(RunScripted("record: random 0.3~40 ms", fixed, MakeFrameTimes(recordPattern, kDurationMs, 1), script, &writer, nullptr));
            writer.Close();
        }
        InputRecording recording;
        std::string error;
        if (!LoadInputRecording(recordPath, recording, error))
        {
            Log::Error("Loop bench determinism: cannot read {}: {}", recordPath.string(), error);
            return false;
        }
        // 재생은 기록이 끝날 때까지 돈다 (프레임 시간이 길면 그만큼 오래).
        const double replayMs = kDurationMs * 4.0;
        const struct
        {
            const char* name;
            FramePattern pattern;
            uint32_t maxSteps;
            double hitchAtMs;
        } replays[] = {
            { "replay: 359 Hz", { "", 2.78, 0.02 }, 4, 0.0 },
            { "replay: 60 Hz", { "", 16.683, 0.1 }, 4, 0.0 },
            { "replay: vsync off 0.45 ms", { "", 0.45, 0.15 }, 4, 0.0 },
            { "replay: random 0.2~60 ms", { "", 30.1, 29.9 }, 4, 0.0 },
            { "replay: 33 ms, max steps 1", { "", 33.3, 1.0 }, 1, 0.0 },
            { "replay: 359 Hz + 500 ms hitch", { "", 2.78, 0.02 }, 4, 3000.0 },
        };
        for (const auto& r : replays)
        {
            std::vector<double> times = MakeFrameTimes(r.pattern, replayMs, 2);
            if (r.hitchAtMs > 0.0)
            {
                for (double& t : times)
                {
                    if (t > r.hitchAtMs)
                    {
                        t += 500.0;
                    }
                }
            }
            GameLoopSettings settings = fixed;
            settings.maxSteps = r.maxSteps;
            runs.push_back(RunScripted(r.name, settings, times, script, nullptr, &recording));
        }
        // 가변 스텝: 같은 벽시계 입력을 프레임 패턴만 바꿔 돌린다 (기록·재생 없이).
        GameLoopSettings variable = fixed;
        variable.mode = TimeStepMode::Variable;
        runs.push_back(RunScripted("variable: 359 Hz", variable, MakeFrameTimes({ "", 2.78, 0.02 }, kDurationMs, 2), script, nullptr, nullptr));
        runs.push_back(RunScripted("variable: 60 Hz", variable, MakeFrameTimes({ "", 16.683, 0.1 }, kDurationMs, 2), script, nullptr, nullptr));
        runs.push_back(RunScripted("variable: random 0.3~40 ms", variable, MakeFrameTimes(recordPattern, kDurationMs, 1), script, nullptr, nullptr));
        // 고정 스텝을 기록 없이 같은 벽시계 입력으로 (입력 샘플링 시각이 달라 스텝 입력이 달라진다: 기록이 필요한 이유).
        runs.push_back(RunScripted("fixed, live input: 359 Hz", fixed, MakeFrameTimes({ "", 2.78, 0.02 }, kDurationMs, 2), script, nullptr, nullptr));

        std::ofstream csv = OpenCsv(dir, "determinism.csv", "run,frames,steps,final_hash,replay_mismatches,player_x");
        bool ok = true;
        const uint64_t recordedHash = runs.front().hash;
        for (const DeterminismRun& run : runs)
        {
            csv << std::format("\"{}\",{},{},{:016x},{},{:.6f}\n", run.name, run.frames, run.steps, run.hash, run.mismatches, run.x);
            Log::Info("Loop bench determinism: {}: {} frames, {} steps, hash {:016x}, mismatches {}, player x {:.6f}", run.name, run.frames,
                run.steps, run.hash, run.mismatches, run.x);
            if (run.name.starts_with("replay") && (run.hash != recordedHash || run.mismatches != 0 || run.steps != runs.front().steps))
            {
                ok = false;
            }
        }
        Log::Info("Loop bench determinism: replays {} the record", ok ? "all match" : "DO NOT match");
        return ok;
    }
}

bool Game::RunGameLoopBench(const std::filesystem::path& dir)
{
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    Log::Info("Loop bench: writing CSV files to {}", dir.string());
    BenchTickCost(dir);
    BenchMaxSteps(dir);
    BenchRenderBlend(dir);
    BenchMouseSplit(dir);
    BenchTapSampling(dir);
    const bool deterministic = BenchDeterminism(dir);
    RunCharacterBench(dir);
    return deterministic;
}
