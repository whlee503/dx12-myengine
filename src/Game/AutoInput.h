#pragma once

#include <Windows.h>

#include "Game/GameWorld.h"

#include <atomic>
#include <cstdint>
#include <thread>

// 자동 입력 (M9-2, 결정 0054). 별도 스레드가 게임 창에 키 메시지와 마우스 이동 메시지를 실제 시각에 맞춰 보낸다.
// 사람 없이 입력 기록(결정론 테스트)과 입력 → 표시 지연 측정을 돌리기 위해서다.
//
// - 키는 WM_KEYDOWN/WM_KEYUP을 PostMessage로 보낸다. 창의 메시지 처리(InputAccumulator)를 사람 입력과 같은 길로 지난다.
// - 마우스는 Platform::kSyntheticMouseMessage로 보낸다 (WM_INPUT은 만들 수 없다). 4 ms마다 작은 이동 (250 Hz 마우스처럼).
// - 메시지를 보내는 시각은 게임 루프와 상관없이 흩어진다 (프레임 위상에 고르게 퍼진 입력).
// - Demo: 이동 키 조합, 질주, Q/E 회전, 마우스 회전, 5~30 ms 짧은 탭, 포커스 잃기(WM_KILLFOCUS → WM_SETFOCUS)를 seed로 정한
//   순서대로 끝없이 보낸다. 시각은 실제 시각이라 같은 seed여도 스텝마다 입력은 실행마다 다르다 (그래서 기록한다).
// - Demo의 처음은 규칙 경로다 (M9-4 결정 0063, M11-2 결정 0084): Enter로 시작 → (그레이박스만) 구멍으로 달려 떨어짐(실패) → R →
//   레벨의 웨이포인트를 따라가며 아이템을 다 모음(클리어) → R → 가만히 있다가 시간 초과(실패) → R. 게임이 매 프레임 알려 주는
//   상태(PublishState: 단계, 캐릭터 x·z, 카메라 yaw, 접지)를 읽고 RouteFollower(Route.h)로 W·Shift·Space와 마우스 X(카메라 돌리기)를 정하는
//   닫힌 고리라서 프레임 시간이 흔들려도(시뮬레이션이 시계를 못 따라가도) 같은 경로를 간다. 그 뒤는 무작위 입력이다.
//   창이 포커스를 잃어 키를 잃어도(누른 상태와 pressed를 비운다) 단계가 바뀔 때까지 탭을 다시 보내고, 누르는 키는 자동 반복으로
//   되살리고, 클리어는 세 번까지 다시 한다 (2026-12-13, debug + Sponza에서 시작 Enter를 잃던 문제).
// - Probe: 멈춘 플레이어에게 D/A 탭(40 ms)을 120~280 ms 간격으로 count번 보낸다. 키를 보낸 QPC를 LastProbeQpc로 알려 준다.
namespace Game
{
    enum class AutoInputMode : uint8_t
    {
        Off,
        Demo,
        Probe,
    };

    const char* AutoInputModeName(AutoInputMode mode);

    class AutoInput
    {
    public:
        AutoInput() = default;
        ~AutoInput();

        AutoInput(const AutoInput&) = delete;
        AutoInput& operator=(const AutoInput&) = delete;

        // level: Demo의 규칙 경로가 따라갈 레벨 (LevelData::route).
        void Start(HWND hwnd, AutoInputMode mode, uint32_t seed, uint32_t probeCount, LevelId level = LevelId::Greybox);
        void Stop();

        // Probe: 마지막 탭의 WM_KEYDOWN을 보내기 직전 QPC와 그 키. 탭마다 늘어나는 번호도 같이 준다.
        int64_t LastProbeQpc() const { return m_probeQpc.load(std::memory_order_acquire); }
        uint32_t ProbeTaps() const { return m_probeTaps.load(std::memory_order_acquire); }
        bool Finished() const { return m_finished.load(std::memory_order_acquire); }

        // 게임이 프레임마다 알려 주는 상태 (규칙 경로가 읽는다). 스레드 사이는 atomic 하나씩이라 서로 한두 프레임 어긋날 수 있다.
        void PublishState(Game::GamePhase phase, const Math::Vec3& player, float viewYaw, bool grounded);

    private:
        void RunDemo(uint32_t seed);
        // 규칙 경로 (결정 0063). 끝까지 갔으면 true, 멈춤 요청이면 false.
        bool RunRulesRoute();
        bool WaitForPhase(Game::GamePhase phase, double timeoutMs);
        // 규칙 경로가 키 하나를 잃어도 이어 가게 한다 (2026-12-13). 창이 포커스를 잃으면 누른 상태와 pressed를 비우므로(결정 0054)
        // 게임 스레드가 멈춘 동안(씬 로드, debug PSO 생성) 큐에 쌓인 키 눌림이 뒤따른 WM_KILLFOCUS에 지워질 수 있다.
        // TapUntilPhase: key를 한 번 탭하고, kRetapMs 안에 phase가 안 되면 retryKey를 다시 탭한다 (timeoutMs까지).
        // retryKey는 이미 phase에 간 뒤 늦게 도착해도 상태를 바꾸지 않는 키여야 한다 (Enter: Playing에서는 아무 일도 없다).
        bool TapUntilPhase(uint32_t key, uint32_t retryKey, Game::GamePhase phase, double timeoutMs);
        // HoldUntilPhase: key를 누른 채 phase를 기다린다. 누르는 동안 kRepeatMs마다 자동 반복 WM_KEYDOWN을 다시 보내, 포커스 잃음으로
        // 비워진 누른 상태를 되살린다 (사람이 누르고 있을 때 OS가 보내는 것과 같은 메시지).
        bool HoldUntilPhase(uint32_t key, Game::GamePhase phase, double timeoutMs);
        void TapKey(uint32_t key, double holdMs = 30.0);
        // 웨이포인트를 따라 아이템을 다 모은다. Playing이 아닌 단계가 되거나 timeoutMs가 지나면 끝. 멈춤 요청이면 false.
        bool FollowRoute(double timeoutMs);
        void RunProbe(uint32_t seed, uint32_t count);
        // 멈출 때까지 ms 동안 잔다. 멈춰야 하면 false.
        bool SleepFor(double milliseconds);
        void PostKey(uint32_t key, bool down);
        // 자동 반복 WM_KEYDOWN (lParam 30번 비트 = 앞서 눌려 있었음). 창은 KeyPress로 세지 않는다.
        void PostKeyRepeat(uint32_t key);
        void PostMouse(int32_t dx, int32_t dy);

        HWND m_hwnd = nullptr;
        LevelId m_level = LevelId::Greybox;
        HANDLE m_timer = nullptr;
        std::thread m_thread;
        std::atomic<bool> m_stop{ false };
        std::atomic<bool> m_finished{ false };
        std::atomic<int64_t> m_probeQpc{ 0 };
        std::atomic<uint32_t> m_probeTaps{ 0 };
        std::atomic<uint32_t> m_phase{ 0 };
        std::atomic<float> m_playerX{ 0.0f };
        std::atomic<float> m_playerZ{ 0.0f };
        std::atomic<float> m_viewYaw{ 0.0f };
        std::atomic<bool> m_grounded{ false };
        // PublishState 횟수 (새 프레임의 상태가 왔는지).
        std::atomic<uint64_t> m_published{ 0 };
        // 규칙 경로에서 다시 보낸 탭 수 (로그용).
        uint32_t m_retaps = 0;
    };
}
