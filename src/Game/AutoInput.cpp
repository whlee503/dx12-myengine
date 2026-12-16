#include "Game/AutoInput.h"

#include "Core/Clock.h"
#include "Core/Log.h"
#include "Game/Route.h"
#include "Platform/Window.h"

#include <algorithm>
#include <format>
#include <random>
#include <string>

namespace
{
    constexpr double kMouseIntervalMs = 4.0;
    // 규칙 경로의 다시 탭하기 간격과 누르는 동안 자동 반복 간격. 다시 탭은 게임이 단계를 알려 주는 데 걸리는 시간(debug + Sponza에서
    // 프레임 30~100 ms)보다 넉넉히 길게 둔다. 자동 반복은 OS 기본 반복(약 33 ms)보다 성기지만 포커스를 되찾은 뒤 한두 프레임 안에 되살린다.
    constexpr double kRetapMs = 700.0;
    constexpr double kRepeatMs = 100.0;

    LPARAM KeyLParam(uint32_t key, bool down, bool repeat = false)
    {
        const UINT scan = ::MapVirtualKeyW(key, MAPVK_VK_TO_VSC);
        LPARAM value = 1 | (static_cast<LPARAM>(scan) << 16);
        if (!down)
        {
            value |= (static_cast<LPARAM>(1) << 30) | (static_cast<LPARAM>(1) << 31);
        }
        else if (repeat)
        {
            value |= static_cast<LPARAM>(1) << 30;
        }
        return value;
    }
}

const char* Game::AutoInputModeName(AutoInputMode mode)
{
    switch (mode)
    {
    case AutoInputMode::Demo: return "demo";
    case AutoInputMode::Probe: return "probe";
    default: return "off";
    }
}

Game::AutoInput::~AutoInput()
{
    Stop();
}

void Game::AutoInput::Start(HWND hwnd, AutoInputMode mode, uint32_t seed, uint32_t probeCount, LevelId level)
{
    if (mode == AutoInputMode::Off || m_thread.joinable())
    {
        return;
    }
    m_hwnd = hwnd;
    m_level = level;
    m_stop = false;
    m_finished = false;
    m_timer = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (m_timer == nullptr)
    {
        // 고해상도 타이머가 없는 OS (Windows 10 1803 전). 일반 타이머로 (해상도 약 1 ms).
        m_timer = ::CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    }
    Log::Info("Auto input: {} (seed {}{})", AutoInputModeName(mode), seed,
        mode == AutoInputMode::Probe ? std::format(", {} taps", probeCount) : std::string());
    m_thread = std::thread([this, mode, seed, probeCount]
    {
        if (mode == AutoInputMode::Demo)
        {
            RunDemo(seed);
        }
        else
        {
            RunProbe(seed, probeCount);
        }
        m_finished.store(true, std::memory_order_release);
    });
}

void Game::AutoInput::Stop()
{
    m_stop = true;
    if (m_thread.joinable())
    {
        m_thread.join();
    }
    if (m_timer != nullptr)
    {
        ::CloseHandle(m_timer);
        m_timer = nullptr;
    }
}

bool Game::AutoInput::SleepFor(double milliseconds)
{
    const int64_t end = Clock::Now() + static_cast<int64_t>(milliseconds * static_cast<double>(Clock::Frequency()) / 1000.0);
    while (!m_stop.load(std::memory_order_relaxed))
    {
        const int64_t now = Clock::Now();
        if (now >= end)
        {
            return true;
        }
        // 멈춤 요청을 50 ms 안에 보도록 나눠 잔다. 단위는 100 ns, 음수는 상대 시간이다.
        const double remainingMs = std::min(Clock::ToMilliseconds(end - now), 50.0);
        LARGE_INTEGER due{};
        due.QuadPart = -std::max<LONGLONG>(static_cast<LONGLONG>(remainingMs * 10000.0), 1);
        if (m_timer == nullptr || !::SetWaitableTimerEx(m_timer, &due, 0, nullptr, nullptr, nullptr, 0))
        {
            ::Sleep(1);
            continue;
        }
        ::WaitForSingleObject(m_timer, INFINITE);
    }
    return false;
}

void Game::AutoInput::PostKey(uint32_t key, bool down)
{
    ::PostMessageW(m_hwnd, down ? WM_KEYDOWN : WM_KEYUP, key, KeyLParam(key, down));
}

void Game::AutoInput::PostKeyRepeat(uint32_t key)
{
    ::PostMessageW(m_hwnd, WM_KEYDOWN, key, KeyLParam(key, true, true));
}

void Game::AutoInput::PostMouse(int32_t dx, int32_t dy)
{
    ::PostMessageW(m_hwnd, Platform::kSyntheticMouseMessage, static_cast<WPARAM>(static_cast<int64_t>(dx)), static_cast<LPARAM>(dy));
}

void Game::AutoInput::PublishState(GamePhase phase, const Math::Vec3& player, float viewYaw, bool grounded)
{
    m_phase.store(static_cast<uint32_t>(phase), std::memory_order_relaxed);
    m_playerX.store(player.x, std::memory_order_relaxed);
    m_playerZ.store(player.z, std::memory_order_relaxed);
    m_viewYaw.store(viewYaw, std::memory_order_relaxed);
    m_grounded.store(grounded, std::memory_order_relaxed);
    m_published.fetch_add(1, std::memory_order_release);
}

bool Game::AutoInput::WaitForPhase(GamePhase phase, double timeoutMs)
{
    const int64_t end = Clock::Now() + static_cast<int64_t>(timeoutMs * static_cast<double>(Clock::Frequency()) / 1000.0);
    while (m_phase.load(std::memory_order_relaxed) != static_cast<uint32_t>(phase))
    {
        if (Clock::Now() >= end || !SleepFor(2.0))
        {
            return false;
        }
    }
    return true;
}

void Game::AutoInput::TapKey(uint32_t key, double holdMs)
{
    PostKey(key, true);
    SleepFor(holdMs);
    PostKey(key, false);
}

bool Game::AutoInput::TapUntilPhase(uint32_t key, uint32_t retryKey, GamePhase phase, double timeoutMs)
{
    const int64_t end = Clock::Now() + static_cast<int64_t>(timeoutMs * static_cast<double>(Clock::Frequency()) / 1000.0);
    TapKey(key);
    while (!WaitForPhase(phase, kRetapMs))
    {
        if (m_stop.load(std::memory_order_relaxed) || Clock::Now() >= end)
        {
            Log::Warning("Auto input: rules route gave up waiting for phase {} ({} retaps so far)", GamePhaseName(phase), m_retaps);
            return false;
        }
        ++m_retaps;
        Log::Info("Auto input: rules route retap {} for phase {} (game reports {})", m_retaps, GamePhaseName(phase),
            GamePhaseName(static_cast<GamePhase>(m_phase.load(std::memory_order_relaxed))));
        TapKey(retryKey);
    }
    return true;
}

bool Game::AutoInput::HoldUntilPhase(uint32_t key, GamePhase phase, double timeoutMs)
{
    const int64_t end = Clock::Now() + static_cast<int64_t>(timeoutMs * static_cast<double>(Clock::Frequency()) / 1000.0);
    PostKey(key, true);
    bool reached = true;
    while (!WaitForPhase(phase, kRepeatMs))
    {
        if (m_stop.load(std::memory_order_relaxed) || Clock::Now() >= end)
        {
            Log::Warning("Auto input: rules route gave up waiting for phase {} while holding a key", GamePhaseName(phase));
            reached = false;
            break;
        }
        PostKeyRepeat(key);
    }
    PostKey(key, false);
    return reached;
}

bool Game::AutoInput::FollowRoute(double timeoutMs)
{
    // 상태가 한두 프레임 늦게 오므로(게임이 프레임 끝에 알리고, 보낸 마우스는 다음 프레임 입력에 들어간다) 돌릴 각의 절반만 보낸다.
    // 한 번에 0.3 rad까지. 새 프레임의 상태가 왔을 때만 판단한다.
    constexpr float kMouseGain = 0.5f;
    constexpr float kMouseMaxRadians = 0.3f;
    RouteFollower follower(GetLevel(m_level).route);
    bool forward = false;
    bool sprint = false;
    uint64_t seen = m_published.load(std::memory_order_acquire);
    int64_t last = Clock::Now();
    int64_t nextRepeat = last;
    const int64_t repeatTicks = static_cast<int64_t>(kRepeatMs * static_cast<double>(Clock::Frequency()) / 1000.0);
    const int64_t end = last + static_cast<int64_t>(timeoutMs * static_cast<double>(Clock::Frequency()) / 1000.0);
    const auto setKey = [&](uint32_t key, bool& held, bool down)
    {
        if (held != down)
        {
            PostKey(key, down);
            held = down;
        }
    };
    bool running = true;
    while (m_phase.load(std::memory_order_relaxed) == static_cast<uint32_t>(GamePhase::Playing) && Clock::Now() < end)
    {
        const uint64_t published = m_published.load(std::memory_order_acquire);
        if (published != seen)
        {
            seen = published;
            const int64_t now = Clock::Now();
            const float dt = static_cast<float>(Clock::ToMilliseconds(now - last) / 1000.0);
            last = now;
            const Math::Vec3 player{ m_playerX.load(std::memory_order_relaxed), 0.0f, m_playerZ.load(std::memory_order_relaxed) };
            const RouteSteer steer = follower.Update(player, m_viewYaw.load(std::memory_order_relaxed), m_grounded.load(std::memory_order_relaxed), dt);
            const int32_t counts = RouteMouseCounts(steer.turn, kMouseGain, kMouseMaxRadians);
            if (counts != 0)
            {
                PostMouse(counts, 0);
            }
            setKey(VK_SHIFT, sprint, steer.sprint);
            setKey('W', forward, steer.forward);
            if (steer.jump)
            {
                TapKey(VK_SPACE);
            }
        }
        if (Clock::Now() >= nextRepeat)
        {
            // 누르는 동안 자동 반복 (HoldUntilPhase와 같은 이유: 포커스 잃음으로 비워진 누른 상태를 되살린다).
            if (forward)
            {
                PostKeyRepeat('W');
            }
            if (sprint)
            {
                PostKeyRepeat(VK_SHIFT);
            }
            nextRepeat = Clock::Now() + repeatTicks;
        }
        if (!SleepFor(2.0))
        {
            running = false;
            break;
        }
    }
    setKey('W', forward, false);
    setKey(VK_SHIFT, sprint, false);
    Log::Info("Auto input: route reached waypoint {} of {} (waypoint jumps {}, stuck jumps {})", follower.Next(), GetLevel(m_level).route.size(),
        follower.WaypointJumps(), follower.StuckJumps());
    return running;
}

bool Game::AutoInput::RunRulesRoute()
{
    // 경로는 레벨 표의 웨이포인트다 (LevelData::route, 결정 0084). 그레이박스: 시작 x −4.5에서 +X로, 구멍(x −1.0~0.6) 앞 x −1.9와
    // 울타리(x 4.9) 앞 x 3.3에서 점프. Sponza: 중정 → 화분 위 → +X 끝 → 팔각 받침 위 → +Z 회랑 → −X 끝 → −Z 회랑.
    constexpr double kPhaseTimeoutMs = 20000.0;
    constexpr double kClearTimeoutMs = 120000.0;
    const LevelData& level = GetLevel(m_level);
    // 게임이 첫 상태를 알려 줄 때까지 기다린다 (씬을 올리고 첫 프레임들의 PSO 생성이 끝나기까지 몇 초 걸린다).
    while (m_phase.load(std::memory_order_relaxed) == static_cast<uint32_t>(GamePhase::Free))
    {
        if (!SleepFor(5.0))
        {
            return false;
        }
    }
    if (!SleepFor(300.0))
    {
        return false;
    }
    // 키 하나를 잃어도 이어 가도록 단계가 바뀔 때까지 다시 보낸다 (TapUntilPhase, HoldUntilPhase). 재시작은 처음엔 R, 다시 보낼 때는 Enter다:
    // Cleared·Failed에서는 둘 다 재시작이고, 이미 Playing으로 넘어간 뒤 늦게 도착한 Enter는 아무 일도 하지 않는다 (R은 재시작한다).
    // 1. 시작 화면 → Enter (--skip-title이면 이미 플레이 중이다).
    if (m_phase.load(std::memory_order_relaxed) == static_cast<uint32_t>(GamePhase::Title)
        && !TapUntilPhase(VK_RETURN, VK_RETURN, GamePhase::Playing, kPhaseTimeoutMs))
    {
        return !m_stop.load();
    }
    if (!WaitForPhase(GamePhase::Playing, kPhaseTimeoutMs))
    {
        return !m_stop.load();
    }
    // 2. (그레이박스) 구멍으로 그냥 달려 떨어진다 (낙하 실패) → R. Sponza는 떨어질 곳이 없다 (결정 0080).
    if (level.routeFallsFirst
        && (!HoldUntilPhase('W', GamePhase::Failed, kPhaseTimeoutMs) || !SleepFor(200.0)
            || !TapUntilPhase('R', VK_RETURN, GamePhase::Playing, kPhaseTimeoutMs)))
    {
        return !m_stop.load();
    }
    // 3. 웨이포인트를 따라 아이템을 다 모은다 (클리어) → R. 키를 잃어 시간이 다 가거나 떨어지면 재시작해서 세 번까지 다시 한다.
    constexpr uint32_t kClearAttempts = 3;
    for (uint32_t attempt = 0; attempt < kClearAttempts; ++attempt)
    {
        const int64_t start = Clock::Now();
        if (!FollowRoute(kClearTimeoutMs))
        {
            return false;
        }
        const bool cleared = m_phase.load(std::memory_order_relaxed) == static_cast<uint32_t>(GamePhase::Cleared);
        Log::Info("Auto input: rules route clear attempt {} ended in phase {} after {:.2f} s", attempt + 1,
            GamePhaseName(static_cast<GamePhase>(m_phase.load(std::memory_order_relaxed))), Clock::ToMilliseconds(Clock::Now() - start) / 1000.0);
        if (!SleepFor(300.0) || !TapUntilPhase('R', VK_RETURN, GamePhase::Playing, kPhaseTimeoutMs))
        {
            return !m_stop.load();
        }
        if (cleared)
        {
            break;
        }
    }
    // 4. 가만히 서서 시간 초과 → R.
    if (WaitForPhase(GamePhase::Failed, kClearTimeoutMs))
    {
        if (!SleepFor(200.0))
        {
            return false;
        }
        TapUntilPhase('R', VK_RETURN, GamePhase::Playing, kPhaseTimeoutMs);
    }
    Log::Info("Auto input: rules route done ({} retaps)", m_retaps);
    return !m_stop.load();
}

void Game::AutoInput::RunDemo(uint32_t seed)
{
    if (!RunRulesRoute())
    {
        return;
    }
    std::mt19937 rng(seed);
    const auto uniform = [&](double low, double high) { return std::uniform_real_distribution<double>(low, high)(rng); };
    const auto chance = [&](double p) { return uniform(0.0, 1.0) < p; };
    constexpr uint32_t kMoveKeys[] = { 'W', 'A', 'S', 'D' };
    // 그레이박스는 앞의 7개만 쓴다 (M9·M10의 데모 입력 순서 그대로). 다른 레벨은 F2(충돌 상자 표시 켜고 끄기)도 누른다:
    // 실행 중 상자 프록시를 만들고 없애는 경로를 debug layer 검사에서 지나게 한다.
    constexpr uint32_t kTapKeys[] = { 'Q', 'E', VK_SPACE, 'W', 'D', 'R', VK_RETURN, VK_F2 };
    const uint32_t tapCount = m_level == LevelId::Greybox ? 7u : 8u;
    uint32_t action = 0;
    while (!m_stop.load(std::memory_order_relaxed))
    {
        ++action;
        if (action % 17 == 0)
        {
            // 누른 채 포커스를 잃는다: 창은 눌린 상태를 비워야 한다 (WM_KEYUP은 포커스를 다시 얻은 뒤에 온다).
            PostKey('W', true);
            if (!SleepFor(uniform(60.0, 160.0))) break;
            ::PostMessageW(m_hwnd, WM_KILLFOCUS, 0, 0);
            if (!SleepFor(uniform(30.0, 80.0))) break;
            ::PostMessageW(m_hwnd, WM_SETFOCUS, 0, 0);
            if (!SleepFor(uniform(60.0, 160.0))) break;
            PostKey('W', false);
            continue;
        }
        const double pick = uniform(0.0, 1.0);
        if (pick < 0.55)
        {
            // 이동 키 조합을 누른 채 (마우스를 같이 움직이기도 한다).
            uint32_t held[3]{};
            uint32_t count = 0;
            for (const uint32_t key : kMoveKeys)
            {
                if (count < 2 && chance(0.4))
                {
                    held[count++] = key;
                }
            }
            if (count == 0)
            {
                held[count++] = kMoveKeys[rng() % 4];
            }
            if (chance(0.3))
            {
                held[count++] = VK_SHIFT;
            }
            for (uint32_t i = 0; i < count; ++i)
            {
                PostKey(held[i], true);
            }
            const double duration = uniform(150.0, 900.0);
            const bool mouse = chance(0.5);
            const int32_t speed = static_cast<int32_t>(rng() % 9) - 4;
            const int64_t end = Clock::Now() + static_cast<int64_t>(duration * static_cast<double>(Clock::Frequency()) / 1000.0);
            bool stopped = false;
            while (Clock::Now() < end)
            {
                if (mouse)
                {
                    PostMouse(speed + static_cast<int32_t>(rng() % 3) - 1, static_cast<int32_t>(rng() % 3) - 1);
                }
                if (!SleepFor(kMouseIntervalMs))
                {
                    stopped = true;
                    break;
                }
            }
            for (uint32_t i = 0; i < count; ++i)
            {
                PostKey(held[i], false);
            }
            if (stopped) break;
        }
        else if (pick < 0.8)
        {
            // 스텝 길이(16.7 ms)보다 짧을 수 있는 탭.
            const uint32_t key = kTapKeys[rng() % tapCount];
            PostKey(key, true);
            if (!SleepFor(uniform(5.0, 30.0))) break;
            PostKey(key, false);
            if (!SleepFor(uniform(20.0, 120.0))) break;
        }
        else
        {
            if (!SleepFor(uniform(50.0, 300.0))) break;
        }
    }
}

void Game::AutoInput::RunProbe(uint32_t seed, uint32_t count)
{
    std::mt19937 rng(seed);
    // 시작 직후(씬 올린 뒤 첫 프레임들)는 건너뛴다.
    if (!SleepFor(500.0))
    {
        return;
    }
    for (uint32_t i = 0; i < count; ++i)
    {
        // 앞 탭의 움직임이 멈추고(뗀 뒤 다음 스텝) 화면이 가라앉을 시간 + 프레임 위상에 고르게 퍼지는 간격.
        if (!SleepFor(std::uniform_real_distribution<double>(120.0, 280.0)(rng)))
        {
            return;
        }
        const uint32_t key = i % 2 == 0 ? 'D' : 'A';
        m_probeQpc.store(Clock::Now(), std::memory_order_release);
        m_probeTaps.fetch_add(1, std::memory_order_acq_rel);
        PostKey(key, true);
        if (!SleepFor(40.0))
        {
            PostKey(key, false);
            return;
        }
        PostKey(key, false);
    }
    // 마지막 탭의 반응이 GPU 결과까지 나올 시간.
    SleepFor(300.0);
}
