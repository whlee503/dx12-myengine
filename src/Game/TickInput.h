#pragma once

#include "Platform/Input.h"

#include <cstdint>

// 시뮬레이션 스텝 하나가 읽는 입력과, 프레임마다 샘플링한 입력을 스텝으로 나누는 규칙 (M9-2, 결정 0054).
//
// 흐름: 입력 샘플링(프레임마다 한 번, Window::SampleInput) → TickInputBuilder::AddSample → 고정 스텝마다 Take.
// 스텝은 TickInput만 읽는다. 기록·재생(InputRecord)도 이 단위로 하므로, 재생은 프레임 시간과 상관없이 같은 스텝 입력을 낸다.
namespace Game
{
    // 게임 동작 (키 바인딩과 상관없는 단위). 기록 형식에 그대로 들어가므로 비트 자리를 바꾸지 않는다.
    enum Button : uint32_t
    {
        kButtonForward = 1u << 0,
        kButtonBack = 1u << 1,
        kButtonLeft = 1u << 2,
        kButtonRight = 1u << 3,
        kButtonSprint = 1u << 4,
        kButtonJump = 1u << 5,
        kButtonTurnLeft = 1u << 6,
        kButtonTurnRight = 1u << 7,
        // M9-4 (결정 0060): 시작 화면에서 시작(Enter), 재시작(R). 기록 형식은 그대로다 (buttons는 u32).
        kButtonStart = 1u << 8,
        kButtonRestart = 1u << 9,
    };

    struct TickInput
    {
        // 이 스텝에서 누른 것으로 보는 동작 (누르고 있음 + 앞 스텝 뒤 눌렸다 뗀 것).
        uint32_t buttons = 0;
        // 앞 스텝 뒤 새로 눌린 동작 (점프 같은 한 번짜리, M9-3).
        uint32_t pressed = 0;
        // 이 스텝 몫의 raw 마우스 이동 (count).
        int32_t mouseDx = 0;
        int32_t mouseDy = 0;

        bool operator==(const TickInput&) const = default;
    };

    // 키 → 동작 (W/S/A/D, Shift, Space, Q/E, Enter, R).
    uint32_t MapButtons(const std::bitset<256>& keys);

    // 한 프레임의 마우스 이동을 그 프레임의 스텝들에 어떻게 나누나.
    enum class MouseSplit : uint8_t
    {
        // 스텝 수로 나눈다. 정수 count를 k(i+1)/n - k i/n으로 나눠 합이 정확히 원래 값이다 (기본).
        Even,
        // 첫 스텝이 다 갖는다 (비교용).
        FirstStep,
    };

    // 스텝이 동작을 무엇으로 보나.
    enum class ButtonSampling : uint8_t
    {
        // 누르고 있음 OR 앞 스텝 뒤 눌린 적 있음 (짧은 탭을 잃지 않는다, 기본).
        Latched,
        // 프레임 샘플링 순간 누르고 있음만 (비교용).
        Held,
    };

    const char* MouseSplitName(MouseSplit split);
    const char* ButtonSamplingName(ButtonSampling sampling);

    class TickInputBuilder
    {
    public:
        TickInputBuilder(MouseSplit split = MouseSplit::Even, ButtonSampling sampling = ButtonSampling::Latched)
            : m_split(split), m_sampling(sampling) {}

        // 입력 샘플링 한 번. 스텝이 돌지 않은 프레임(0 스텝)의 눌림과 마우스 이동은 다음 스텝까지 쌓인다.
        // 포커스를 잃었으면 쌓인 것을 버린다 (창이 상태를 비운 것과 맞춘다).
        void AddSample(const Platform::InputSnapshot& snapshot);
        void AddSample(uint32_t heldButtons, uint32_t pressedButtons, int32_t mouseDx, int32_t mouseDy, bool focusLost = false);

        // 이번 프레임의 stepIndex번째(0부터) 스텝 입력. 한 프레임에서 0, 1, ..., stepCount-1 순서로 부른다.
        TickInput Take(uint32_t stepIndex, uint32_t stepCount);

        MouseSplit Split() const { return m_split; }
        ButtonSampling Sampling() const { return m_sampling; }

    private:
        MouseSplit m_split;
        ButtonSampling m_sampling;
        uint32_t m_held = 0;
        // 앞 스텝 뒤 눌린 동작 (스텝이 가져갈 때까지 쌓인다).
        uint32_t m_latched = 0;
        // 앞 스텝 뒤 쌓인 마우스 이동.
        int64_t m_pendingX = 0;
        int64_t m_pendingY = 0;
        // 이번 프레임에 나눌 몫 (stepIndex 0에서 쌓인 것을 옮긴다).
        int64_t m_frameX = 0;
        int64_t m_frameY = 0;
        uint32_t m_frameLatched = 0;
    };
}
