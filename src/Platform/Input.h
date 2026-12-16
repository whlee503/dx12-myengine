#pragma once

#include <bitset>
#include <cstdint>

// 게임 입력 상태 (M9-2, 결정 0054). 창 메시지에서 모으고 게임 루프가 입력 샘플링 자리에서 한 번 꺼낸다.
//
// - 키: 가상 키 코드(0~255)마다 지금 누르고 있는지(down)와, 앞 샘플링 뒤 한 번이라도 눌렸는지(pressed)를 둔다.
//   pressed는 두 샘플링 사이에 눌렀다 뗀 짧은 탭을 잃지 않으려는 것이다 (게임 쪽이 스텝마다 걸쇠로 쓴다).
// - 마우스: raw input(WM_INPUT)의 상대 이동을 샘플링 사이 동안 더한다 (count, 포인터 가속 없음).
// - 포커스를 잃으면 down, pressed, 마우스 합을 비운다. 창이 포커스를 잃은 동안 뗀 키는 WM_KEYUP이 오지 않아 눌린 채로 남기 때문이다.
// - Window와 나눈 이유: 창 없이 단위 테스트한다 (tests/InputStateTests.cpp).
namespace Platform
{
    struct InputSnapshot
    {
        std::bitset<256> down;
        std::bitset<256> pressed;
        int32_t mouseDx = 0;
        int32_t mouseDy = 0;
        bool focused = false;
        // 앞 샘플링 뒤 포커스를 잃은 적이 있다 (그때 상태를 비웠다).
        bool focusLost = false;

        bool IsDown(uint32_t key) const { return key < 256 && down.test(key); }
        bool WasPressed(uint32_t key) const { return key < 256 && pressed.test(key); }
    };

    class InputAccumulator
    {
    public:
        void KeyDown(uint32_t key);
        void KeyUp(uint32_t key);
        void MouseMove(int32_t dx, int32_t dy);
        void FocusGained();
        void FocusLost();

        // 지금 상태를 돌려주고, 샘플링 사이에 모으는 것(pressed, 마우스 합, focusLost)을 비운다. down은 그대로 둔다.
        InputSnapshot Sample();

    private:
        InputSnapshot m_state;
    };
}
