#include "Game/CharacterBench.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Game/Character.h"
#include "Game/Collision.h"
#include "Game/FixedStepClock.h"
#include "Game/GameScene.h"
#include "Game/GameWorld.h"
#include "Game/Level.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace
{
    using namespace Game;
    using Math::Vec3;

    constexpr Vec3 kHalf = CharacterConstants::kHalfExtents;
    constexpr MoveMethod kMethods[] = { MoveMethod::Sweep, MoveMethod::AxisSeparated, MoveMethod::DiscreteMtv };
    constexpr uint32_t kRates[] = { 60, 120 };
    // 레벨별로 잰다 (M11-1, 결정 0082): 그레이박스(충돌 상자 12개)와 Sponza 1층(59개).
    constexpr LevelId kLevels[] = { LevelId::Greybox, LevelId::Sponza };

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

    // 무작위 플레이 입력: 0.25 s(120 Hz 30스텝)마다 이동 키 조합을 바꾸고, 스텝마다 2.5 % 확률로 점프, 마우스는 매 스텝 조금.
    std::vector<TickInput> MakeScript(uint32_t seed, size_t count)
    {
        std::mt19937 rng(seed);
        std::vector<TickInput> inputs(count);
        uint32_t held = 0;
        for (size_t i = 0; i < count; ++i)
        {
            if (i % 30 == 0)
            {
                held = rng() & (kButtonForward | kButtonBack | kButtonLeft | kButtonRight | kButtonSprint);
            }
            inputs[i].buttons = held;
            inputs[i].pressed = (rng() % 40 == 0) ? kButtonJump : 0u;
            inputs[i].mouseDx = static_cast<int32_t>(rng() % 41) - 20;
            inputs[i].mouseDy = static_cast<int32_t>(rng() % 9) - 4;
        }
        return inputs;
    }

    // StepWorld 없이 캐릭터만 돌리는 한 스텝 (방식 비교용). 카메라 yaw를 입력처럼 돌리고 그 기준으로 움직인다.
    struct BareCharacter
    {
        const LevelData* level = nullptr;
        CharacterBody body;
        float viewYaw = 0.0f;
        uint32_t teleports = 0;

        explicit BareCharacter(const LevelData& data) : level(&data)
        {
            body.position = data.spawn + Vec3(0.0f, kHalf.y + CollisionConstants::kSkin, 0.0f);
            body.yaw = data.spawnYaw;
            viewYaw = data.spawnYaw;
        }

        CharacterStepInfo Step(const TickInput& input, float dt, const CharacterSettings& settings)
        {
            viewYaw = WrapAngle(viewYaw + static_cast<float>(input.mouseDx) * WorldConstants::kMouseYawPerCount);
            const float f = ((input.buttons & kButtonForward) ? 1.0f : 0.0f) - ((input.buttons & kButtonBack) ? 1.0f : 0.0f);
            const float r = ((input.buttons & kButtonRight) ? 1.0f : 0.0f) - ((input.buttons & kButtonLeft) ? 1.0f : 0.0f);
            float mx = f * std::sin(viewYaw) + r * std::cos(viewYaw);
            float mz = f * std::cos(viewYaw) - r * std::sin(viewYaw);
            const float length = std::sqrt(mx * mx + mz * mz);
            if (length > 0.0f)
            {
                mx /= length;
                mz /= length;
            }
            const CharacterStepInfo info = StepCharacter(body, { mx, mz, (input.buttons & kButtonSprint) != 0, (input.pressed & kButtonJump) != 0 },
                dt, level->solids, settings);
            if (body.position.y < level->killY)
            {
                const uint32_t count = teleports + 1;
                *this = BareCharacter(*level);
                teleports = count;
            }
            return info;
        }
    };

    // ---- tick cost ---------------------------------------------------------------------------------------------------
    void BenchTickCost(const std::filesystem::path& dir)
    {
        constexpr uint32_t kSteps = 1'000'000;
        constexpr uint32_t kRounds = 5;
        const std::vector<TickInput> script = MakeScript(7, 1 << 16);
        std::ofstream csv = OpenCsv(dir, "character-tick-cost.csv", "level,rate,item,round,ns_per_step");
        uint64_t sink = 0;
        for (const LevelId levelId : kLevels)
        for (const uint32_t rate : kRates)
        {
            const LevelData& level = GetLevel(levelId);
            const float dt = 1.0f / static_cast<float>(rate);
            std::vector<double> worldNs;
            std::vector<double> hashNs;
            std::vector<double> methodNs[3];
            // 규칙이 든 월드 (M9-6): Playing으로 시작하고 끝나면(클리어·실패) R로 다시 시작한다.
            std::vector<double> rulesWorldNs;
            std::vector<double> rulesHashNs;
            uint32_t rulesRestarts = 0;
            uint32_t teleports = 0;
            for (uint32_t round = 0; round < kRounds; ++round)
            {
                WorldState state = InitialWorld(GamePhase::Free, 0.0f, 0.0f, levelId);
                int64_t start = Clock::Now();
                for (uint32_t i = 0; i < kSteps; ++i)
                {
                    StepWorld(state, script[i & 0xffff], dt);
                }
                worldNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / kSteps);
                teleports = state.player.teleports;
                start = Clock::Now();
                for (uint32_t i = 0; i < kSteps; ++i)
                {
                    state.tick = i;
                    sink ^= HashWorld(state);
                }
                hashNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / kSteps);
                {
                    WorldState rules = InitialWorld(GamePhase::Playing, 0.0f, dt, levelId);
                    start = Clock::Now();
                    for (uint32_t i = 0; i < kSteps; ++i)
                    {
                        TickInput input = script[i & 0xffff];
                        if (rules.phase != GamePhase::Playing)
                        {
                            input.pressed |= kButtonRestart;
                        }
                        StepWorld(rules, input, dt);
                    }
                    rulesWorldNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / kSteps);
                    rulesRestarts = rules.restarts;
                    start = Clock::Now();
                    for (uint32_t i = 0; i < kSteps; ++i)
                    {
                        rules.tick = i;
                        sink ^= HashWorld(rules);
                    }
                    rulesHashNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / kSteps);
                }
                for (uint32_t m = 0; m < 3; ++m)
                {
                    CharacterSettings settings;
                    settings.moveMethod = kMethods[m];
                    BareCharacter bare(level);
                    start = Clock::Now();
                    for (uint32_t i = 0; i < kSteps; ++i)
                    {
                        bare.Step(script[i & 0xffff], dt, settings);
                    }
                    methodNs[m].push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / kSteps);
                    sink ^= std::bit_cast<uint32_t>(bare.body.position.x);
                }
            }
            for (uint32_t round = 0; round < kRounds; ++round)
            {
                const char* name = LevelName(levelId);
                csv << std::format("{},{},StepWorld,{},{:.3f}\n", name, rate, round, worldNs[round]);
                csv << std::format("{},{},HashWorld,{},{:.3f}\n", name, rate, round, hashNs[round]);
                csv << std::format("{},{},StepWorld rules,{},{:.3f}\n", name, rate, round, rulesWorldNs[round]);
                csv << std::format("{},{},HashWorld rules,{},{:.3f}\n", name, rate, round, rulesHashNs[round]);
                for (uint32_t m = 0; m < 3; ++m)
                {
                    csv << std::format("{},{},StepCharacter {},{},{:.3f}\n", name, rate, MoveMethodName(kMethods[m]), round, methodNs[m][round]);
                }
            }
            Log::Info("Character bench tick cost with rules, level {} {} Hz (Playing, restart on end, {} restarts in {} steps): StepWorld {:.1f} ns, "
                "HashWorld {:.1f} ns", LevelName(levelId), rate, rulesRestarts, kSteps, Median(rulesWorldNs), Median(rulesHashNs));
            Log::Info("Character bench tick cost, level {} {} Hz ({} steps x {} rounds, median, {} solids): StepWorld {:.1f} ns ({:.2f} us per simulated "
                "second), HashWorld {:.1f} ns, StepCharacter sweep {:.1f} / axis {:.1f} / mtv {:.1f} ns, teleports {} (sink {:x})",
                LevelName(levelId), rate, kSteps, kRounds, level.solids.size(), Median(worldNs), Median(worldNs) * rate / 1000.0, Median(hashNs),
                Median(methodNs[0]), Median(methodNs[1]), Median(methodNs[2]), teleports, sink & 0xff);
        }
    }

    // ---- 방식 비교: 겹침, 터널링, 이음매 걸림 -------------------------------------------------------------------------------
    // 시작과 끝 중심을 잇는 선분이 (반크기만큼 키운) 상자 안을 지나면 터널링이다. 미끄러진 경로는 면 바깥쪽에 있으므로 선분도 바깥이다.
    bool Tunneled(const Vec3& from, const Vec3& to, std::span<const Aabb> expanded)
    {
        return RayCast(from, to - from, expanded) < 1.0f;
    }

    void BenchMethods(const std::filesystem::path& dir)
    {
        constexpr uint32_t kSteps = 200'000;
        const std::vector<TickInput> script = MakeScript(11, kSteps);
        std::ofstream csv = OpenCsv(dir, "character-methods.csv",
            "level,rate,method,steps,overlap_steps,tunnel_steps,hits,max_iterations,depenetrations,teleports,seam_runs,seam_stalled_steps");
        for (const LevelId levelId : kLevels)
        for (const uint32_t rate : kRates)
        {
            const LevelData& level = GetLevel(levelId);
            std::vector<Aabb> expanded;
            for (const Aabb& box : level.solids)
            {
                // 닿음(틈 kSkin)은 세지 않게 반크기에서 0.1 mm 줄인다.
                const Vec3 grow = kHalf - Vec3(1.0e-4f);
                expanded.push_back({ box.min - grow, box.max + grow });
            }
            const float dt = 1.0f / static_cast<float>(rate);
            for (const MoveMethod method : kMethods)
            {
                CharacterSettings settings;
                settings.moveMethod = method;
                BareCharacter bare(level);
                uint64_t overlapSteps = 0;
                uint64_t tunnelSteps = 0;
                uint64_t hits = 0;
                uint64_t depenetrations = 0;
                uint32_t maxIterations = 0;
                for (uint32_t i = 0; i < kSteps; ++i)
                {
                    const Vec3 before = bare.body.position;
                    const uint32_t teleportsBefore = bare.teleports;
                    const CharacterStepInfo info = bare.Step(script[i], dt, settings);
                    hits += info.move.hits;
                    depenetrations += info.move.depenetrations;
                    maxIterations = std::max(maxIterations, info.move.iterations);
                    bool overlap = false;
                    for (const Aabb& box : level.solids)
                    {
                        overlap = overlap || Overlaps(bare.body.position, kHalf, box);
                    }
                    overlapSteps += overlap ? 1 : 0;
                    if (bare.teleports == teleportsBefore && Tunneled(before, bare.body.position, expanded))
                    {
                        ++tunnelSteps;
                    }
                }
                // 이음매: 두 상자로 된 벽을 대각으로 누르며 미끄러지기 (테스트와 같은 장면, 상자 순서 둘 × 시작 위치 500).
                const Aabb before = { { 1.0f, -1.0f, -3.0f }, { 1.2f, 1.0f, 0.0f } };
                const Aabb after = { { 1.0f, -1.0f, 0.0f }, { 1.2f, 1.0f, 3.0f } };
                const std::vector<Aabb> orders[2] = { { before, after }, { after, before } };
                const float step = CharacterConstants::kWalkSpeed * 0.70710678f * dt;
                uint64_t stalled = 0;
                constexpr uint32_t kSeamRuns = 1000;
                for (uint32_t run = 0; run < kSeamRuns; ++run)
                {
                    Vec3 position{ 1.0f - kHalf.x - CollisionConstants::kSkin, 0.0f, -0.6f + step * static_cast<float>(run / 2) / 500.0f };
                    for (int s = 0; s < 40; ++s)
                    {
                        Vec3 velocity{ 1.0f, 0.0f, 1.0f };
                        const float zBefore = position.z;
                        MoveBody(method, position, velocity, kHalf, { step, 0.0f, step }, orders[run % 2]);
                        stalled += (position.z - zBefore) < 0.5f * step ? 1 : 0;
                    }
                }
                csv << std::format("{},{},{},{},{},{},{},{},{},{},{},{}\n", LevelName(levelId), rate, MoveMethodName(method), kSteps, overlapSteps,
                    tunnelSteps, hits, maxIterations, depenetrations, bare.teleports, kSeamRuns, stalled);
                Log::Info("Character bench methods, level {} {} Hz {}: overlap steps {}, tunnel steps {}, hits {}, max iterations {}, depenetrations {}, "
                    "teleports {}, seam stalled steps {} / {} runs (seam scene is the same synthetic wall for every level)", LevelName(levelId), rate,
                    MoveMethodName(method), overlapSteps, tunnelSteps, hits, maxIterations, depenetrations, bare.teleports, stalled, kSeamRuns);
            }
        }
    }

    // ---- 터널링 문턱: 0.1 m 울타리를 몇 m/s부터 뚫나 ---------------------------------------------------------------------
    void BenchTunnel(const std::filesystem::path& dir)
    {
        const std::vector<Aabb> fence = { { { 1.0f, -1.0f, -1.0f }, { 1.1f, 1.0f, 1.0f } } };
        std::ofstream csv = OpenCsv(dir, "character-tunnel.csv", "rate,method,first_tunnel_speed_mps,first_tunnel_step_m");
        for (const uint32_t rate : { 30u, 60u, 120u })
        {
            const float dt = 1.0f / static_cast<float>(rate);
            for (const MoveMethod method : kMethods)
            {
                float first = 0.0f;
                for (int speed = 1; speed <= 400 && first == 0.0f; ++speed)
                {
                    // 출발 위치를 스텝 길이 안에서 16가지로 바꿔 하나라도 뚫으면 뚫는 속도다.
                    const float step = static_cast<float>(speed) * dt;
                    for (int phase = 0; phase < 16 && first == 0.0f; ++phase)
                    {
                        Vec3 position{ -step * static_cast<float>(phase) / 16.0f, 0.0f, 0.0f };
                        for (int i = 0; i < 4000 && position.x < 3.0f; ++i)
                        {
                            Vec3 velocity{ static_cast<float>(speed), 0.0f, 0.0f };
                            const float xBefore = position.x;
                            MoveBody(method, position, velocity, kHalf, { step, 0.0f, 0.0f }, fence);
                            if (position.x > 1.1f + kHalf.x)
                            {
                                first = static_cast<float>(speed);
                                break;
                            }
                            if (position.x <= xBefore && i > 0)
                            {
                                break; // 막혔다
                            }
                        }
                    }
                }
                csv << std::format("{},{},{},{:.3f}\n", rate, MoveMethodName(method), first, first * dt);
                Log::Info("Character bench tunnel {} Hz {}: first tunnel at {} m/s ({:.3f} m per step){}", rate, MoveMethodName(method), first,
                    first * dt, first == 0.0f ? " (none up to 400 m/s)" : "");
            }
        }
    }

    // ---- 접지 판정 ----------------------------------------------------------------------------------------------------
    void BenchGround(const std::filesystem::path& dir)
    {
        constexpr uint32_t kSteps = 200'000;
        const std::vector<TickInput> script = MakeScript(23, kSteps);
        std::ofstream csv = OpenCsv(dir, "character-ground.csv",
            "rate,ground,stand_steps,stand_y_changes,stand_grounded_pct,run_steps,run_grounded_pct,flicker,landings");
        for (const uint32_t rate : kRates)
        {
            const float dt = 1.0f / static_cast<float>(rate);
            for (const GroundMethod ground : { GroundMethod::Probe, GroundMethod::HitNormal })
            {
                CharacterSettings settings;
                settings.groundMethod = ground;
                // 서 있기 10 s: 위치가 바뀐 스텝 수 (바뀌면 프록시를 다시 보내고 probe 지연 측정의 "움직임"이 된다).
                BareCharacter stand(GetLevel(LevelId::Greybox)); // 접지 비교는 그레이박스 레벨 (M9-3과 같은 조건)
                const uint32_t standSteps = rate * 10;
                uint32_t yChanges = 0;
                uint32_t standGrounded = 0;
                stand.Step({}, dt, settings);
                for (uint32_t i = 0; i < standSteps; ++i)
                {
                    const Vec3 before = stand.body.position;
                    stand.Step({}, dt, settings);
                    yChanges += (stand.body.position.y != before.y) ? 1 : 0;
                    standGrounded += stand.body.grounded ? 1 : 0;
                }
                // 무작위 플레이: 접지 깜박임 (접지 → 공중 → 접지가 점프 없이 한 스텝 안에).
                BareCharacter run(GetLevel(LevelId::Greybox));
                std::vector<uint8_t> grounded(kSteps);
                std::vector<uint8_t> jumped(kSteps);
                uint32_t landings = 0;
                uint32_t groundedSteps = 0;
                for (uint32_t i = 0; i < kSteps; ++i)
                {
                    const CharacterStepInfo info = run.Step(script[i], dt, settings);
                    grounded[i] = run.body.grounded ? 1 : 0;
                    jumped[i] = info.jumped ? 1 : 0;
                    landings += info.landed ? 1 : 0;
                    groundedSteps += grounded[i];
                }
                uint32_t flicker = 0;
                for (uint32_t i = 1; i + 1 < kSteps; ++i)
                {
                    flicker += (grounded[i - 1] && !grounded[i] && grounded[i + 1] && !jumped[i]) ? 1 : 0;
                }
                csv << std::format("{},{},{},{},{:.2f},{},{:.2f},{},{}\n", rate, GroundMethodName(ground), standSteps, yChanges,
                    100.0 * standGrounded / standSteps, kSteps, 100.0 * groundedSteps / kSteps, flicker, landings);
                Log::Info("Character bench ground {} Hz {}: standing y changes {} / {} steps (grounded {:.1f} %), run grounded {:.1f} %, flicker {}, "
                    "landings {}", rate, GroundMethodName(ground), yChanges, standSteps, 100.0 * standGrounded / standSteps,
                    100.0 * groundedSteps / kSteps, flicker, landings);
            }
        }
    }

    // ---- 점프: 꼭대기 오차, 체공 시간, 수평 거리 ------------------------------------------------------------------------
    void BenchJump(const std::filesystem::path& dir)
    {
        const std::vector<Aabb> floor = { { { -50.0f, -1.0f, -2.0f }, { 50.0f, 0.0f, 2.0f } } };
        std::ofstream csv = OpenCsv(dir, "character-jump.csv", "integrator,rate,apex_m,apex_error_mm,airtime_ms,reach_walk_m,reach_sprint_m");
        for (const Integrator integrator : { Integrator::Exact, Integrator::SemiImplicitEuler })
        {
            for (const uint32_t rate : { 30u, 60u, 120u, 144u })
            {
                const float dt = 1.0f / static_cast<float>(rate);
                CharacterSettings settings;
                settings.integrator = integrator;
                float reach[2] = {};
                float apexHeight = 0.0f;
                uint32_t airSteps = 0;
                for (int sprint = 0; sprint < 2; ++sprint)
                {
                    CharacterBody body;
                    body.position = { 0.0f, kHalf.y + CollisionConstants::kSkin, 0.0f };
                    body.grounded = true;
                    const float startY = body.position.y;
                    float apex = startY;
                    StepCharacter(body, { 1.0f, 0.0f, sprint != 0, true }, dt, floor, settings);
                    uint32_t steps = 1;
                    while (!body.grounded && steps < rate * 4)
                    {
                        apex = std::max(apex, body.position.y);
                        StepCharacter(body, { 1.0f, 0.0f, sprint != 0, false }, dt, floor, settings);
                        ++steps;
                    }
                    reach[sprint] = body.position.x;
                    apexHeight = apex - startY;
                    airSteps = steps;
                }
                const double airMs = 1000.0 * airSteps / rate;
                csv << std::format("{},{},{:.4f},{:.2f},{:.1f},{:.3f},{:.3f}\n", IntegratorName(integrator), rate, apexHeight,
                    1000.0 * (1.1 - apexHeight), airMs, reach[0], reach[1]);
                Log::Info("Character bench jump {} {} Hz: apex {:.4f} m (error {:.2f} mm), airtime {:.1f} ms, reach walk {:.3f} m sprint {:.3f} m",
                    IntegratorName(integrator), rate, apexHeight, 1000.0 * (1.1 - apexHeight), airMs, reach[0], reach[1]);
            }
        }
    }

    // ---- 최대 스텝 수와 스텝 길이 (결정 0053의 표를 120 Hz로) -----------------------------------------------------------------
    void BenchMaxSteps(const std::filesystem::path& dir)
    {
        struct Scenario
        {
            const char* name;
            double renderMs;
            double tickStepFraction; // 스텝 하나 비용 = 스텝 길이 × 이 값 (0이면 tickMs)
            double tickMs;
            double hitchMs;
        };
        const Scenario scenarios[] = {
            { "render 16.7 ms", 16.7, 0.0, 0.0003, 0.0 },
            { "render 33.3 ms", 33.3, 0.0, 0.0003, 0.0 },
            { "render 40 ms", 40.0, 0.0, 0.0003, 0.0 },
            { "render 66.7 ms", 66.7, 0.0, 0.0003, 0.0 },
            { "render 80 ms", 80.0, 0.0, 0.0003, 0.0 },
            { "tick 1.1 x step", 2.78, 1.1, 0.0, 0.0 },
            { "hitch 250 ms", 2.78, 0.0, 0.0003, 250.0 },
        };
        struct Config
        {
            uint32_t rate;
            uint32_t maxSteps;
        };
        const Config configs[] = { { 60, 4 }, { 120, 4 }, { 120, 8 } };
        constexpr int64_t kFrequency = 10'000'000;
        std::ofstream csv = OpenCsv(dir, "character-max-steps.csv", "scenario,rate,max_steps,frames,max_frame_ms,sim_over_wall_pct,dropped_steps");
        for (const Scenario& sc : scenarios)
        {
            for (const Config& config : configs)
            {
                const double tickMs = sc.tickStepFraction > 0.0 ? sc.tickStepFraction * 1000.0 / config.rate : sc.tickMs;
                FixedStepClock clock(config.rate, config.maxSteps, kFrequency);
                double wallMs = 0.0;
                double lastFrameMs = sc.renderMs;
                double maxFrame = 0.0;
                uint64_t frames = 0;
                bool hitched = false;
                while (wallMs < 10'000.0)
                {
                    const StepPlan plan = clock.Advance(static_cast<int64_t>(std::llround(lastFrameMs * kFrequency / 1000.0)));
                    double frameMs = sc.renderMs + plan.steps * tickMs;
                    if (sc.hitchMs > 0.0 && !hitched && wallMs >= 1000.0)
                    {
                        frameMs += sc.hitchMs;
                        hitched = true;
                    }
                    maxFrame = std::max(maxFrame, frameMs);
                    lastFrameMs = frameMs;
                    wallMs += frameMs;
                    ++frames;
                }
                const double simPct = 100.0 * (static_cast<double>(clock.TotalSteps()) * 1000.0 / config.rate) / wallMs;
                csv << std::format("\"{}\",{},{},{},{:.2f},{:.2f},{}\n", sc.name, config.rate, config.maxSteps, frames, maxFrame, simPct,
                    clock.TotalDropped());
                Log::Info("Character bench max steps: {} | {} Hz max {}: max frame {:.2f} ms, sim/wall {:.1f} %, dropped {}", sc.name, config.rate,
                    config.maxSteps, maxFrame, simPct, clock.TotalDropped());
            }
        }
    }

    // ---- 카메라 팔 --------------------------------------------------------------------------------------------------
    void BenchCamera(const std::filesystem::path& dir)
    {
        // 무작위 플레이에서 카메라 팔 (결정 0057, 0082). 막이 세 벌을 같은 상태열에 견준다:
        //   blockers = 레벨의 카메라 막이 전체 (게임이 쓰는 것), solids = 충돌 상자만,
        //   no_low = 막이 전체에서 높이 2 m 아래의 장애물(Block: 기둥·화분·장식·받침, 그레이박스의 단·울타리)을 뺀 것.
        // 튐 = 한 스텝(1/120 s)에 팔 길이가 0.5 m 넘게 바뀐 횟수 (팔은 부드럽게 따라가지 않고 바로 줄고 바로 늘어난다).
        // 가림 = 그 벌의 팔 끝과 캐릭터 사이에 막이 전체의 상자가 있는 스텝 (기둥이 캐릭터를 가리거나 카메라가 상자 속·벽 뒤에 있음). blockers는 0이다.
        // M11-2: 막이 전체로 팔 길이(2.8, 3.6, 4.0 m)도 견준다. 가까움 = 팔이 1.5 m 아래로 당겨진 스텝 (캐릭터가 화면을 크게 가림).
        constexpr uint32_t kSteps = 200'000;
        constexpr float kPop = 0.5f;
        const std::vector<TickInput> script = MakeScript(31, kSteps);
        std::ofstream csv = OpenCsv(dir, "character-camera.csv",
            "level,camera_set,arm_m,steps,shortened_pct,close_pct,pops_per_min,occluded_pct,mean_arm_m,min_arm_m,spring_arm_ns,camera_boxes");
        for (const LevelId levelId : kLevels)
        {
            const LevelData& level = GetLevel(levelId);
            std::vector<Aabb> noLow;
            for (const LevelBox& box : level.boxes)
            {
                if (box.kind != LevelBoxKind::Block || box.bounds.max.y >= 2.0f)
                {
                    noLow.push_back(box.bounds);
                }
            }
            struct CameraSet
            {
                const char* name;
                std::span<const Aabb> boxes;
                float distance;
            };
            constexpr float kArm = OrbitCamera::kDistance;
            const CameraSet sets[] = { { "blockers", level.cameraSolids, kArm }, { "solids", level.solids, kArm }, { "no_low", noLow, kArm },
                { "blockers", level.cameraSolids, 2.8f }, { "blockers", level.cameraSolids, 3.6f }, { "blockers", level.cameraSolids, 4.0f } };
            for (const CameraSet& set : sets)
            {
                WorldState state = InitialWorld(GamePhase::Free, 0.0f, 0.0f, levelId);
                uint32_t shortened = 0;
                uint32_t close = 0;
                uint32_t pops = 0;
                uint32_t occluded = 0;
                double armSum = 0.0;
                float minArm = set.distance;
                float previousArm = set.distance;
                for (uint32_t i = 0; i < kSteps; ++i)
                {
                    StepWorld(state, script[i], 1.0f / 120.0f);
                    const BodyPose player{ state.player.position, state.player.yaw, state.player.teleports };
                    const ViewPose view{ state.view.yaw, state.view.pitch };
                    const Vec3 target = OrbitCamera::Target(player);
                    const Vec3 forward = OrbitCamera::Forward(view);
                    const float arm = OrbitCamera::SpringArm(target, forward, set.boxes, set.distance);
                    occluded += OrbitCamera::SpringArm(target, forward, level.cameraSolids, set.distance) < arm - 0.01f ? 1 : 0;
                    shortened += arm < set.distance ? 1 : 0;
                    close += arm < 1.5f ? 1 : 0;
                    pops += i > 0 && std::abs(arm - previousArm) > kPop ? 1 : 0;
                    previousArm = arm;
                    armSum += arm;
                    minArm = std::min(minArm, arm);
                }
                // 팔 계산 비용 (프레임마다 한 번).
                std::vector<double> rayNs;
                float sink = 0.0f;
                for (int round = 0; round < 5; ++round)
                {
                    const int64_t start = Clock::Now();
                    for (uint32_t i = 0; i < 1'000'000; ++i)
                    {
                        const ViewPose view{ static_cast<float>(i & 1023) * 0.00614f, 0.35f };
                        sink += OrbitCamera::SpringArm(OrbitCamera::Target({ state.player.position, 0.0f, 0 }), OrbitCamera::Forward(view), set.boxes,
                            set.distance);
                    }
                    rayNs.push_back(Clock::ToMilliseconds(Clock::Now() - start) * 1e6 / 1'000'000);
                }
                const double minutes = kSteps / 120.0 / 60.0;
                csv << std::format("{},{},{:.1f},{},{:.2f},{:.2f},{:.1f},{:.2f},{:.3f},{:.3f},{:.1f},{}\n", LevelName(levelId), set.name, set.distance, kSteps,
                    100.0 * shortened / kSteps, 100.0 * close / kSteps, pops / minutes, 100.0 * occluded / kSteps, armSum / kSteps, minArm, Median(rayNs),
                    set.boxes.size());
                Log::Info("Character bench camera, level {} {} arm {:.1f} m: arm shortened {:.1f} % of steps, close (< 1.5 m) {:.1f} %, pops (> {:.1f} m "
                    "in a step) {:.1f}/min, occluded {:.1f} % of steps, mean arm {:.3f} m, min {:.3f} m, spring arm {:.1f} ns over {} boxes ({:.1f})",
                    LevelName(levelId), set.name, set.distance, 100.0 * shortened / kSteps, 100.0 * close / kSteps, kPop, pops / minutes,
                    100.0 * occluded / kSteps, armSum / kSteps, minArm, Median(rayNs), set.boxes.size(), sink > 0.0f ? 1.0f : 0.0f);
            }
        }
    }
}

void Game::RunCharacterBench(const std::filesystem::path& dir)
{
    BenchTickCost(dir);
    BenchMethods(dir);
    BenchTunnel(dir);
    BenchGround(dir);
    BenchJump(dir);
    BenchMaxSteps(dir);
    BenchCamera(dir);
}
