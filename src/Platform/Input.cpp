#include "Platform/Input.h"

#include <limits>

namespace
{
    // 샘플링 사이 마우스 합이 넘치지 않게 묶는다 (한 프레임에 2^31 count는 오지 않지만, 창이 오래 멈추면 쌓일 수 있다).
    int32_t SaturatingAdd(int32_t a, int32_t b)
    {
        const int64_t sum = static_cast<int64_t>(a) + static_cast<int64_t>(b);
        if (sum > std::numeric_limits<int32_t>::max())
        {
            return std::numeric_limits<int32_t>::max();
        }
        if (sum < std::numeric_limits<int32_t>::min())
        {
            return std::numeric_limits<int32_t>::min();
        }
        return static_cast<int32_t>(sum);
    }
}

void Platform::InputAccumulator::KeyDown(uint32_t key)
{
    if (key >= 256)
    {
        return;
    }
    // 자동 반복(WM_KEYDOWN이 누르고 있는 동안 계속 온다)은 새로 누른 것이 아니다.
    if (!m_state.down.test(key))
    {
        m_state.pressed.set(key);
    }
    m_state.down.set(key);
}

void Platform::InputAccumulator::KeyUp(uint32_t key)
{
    if (key >= 256)
    {
        return;
    }
    m_state.down.reset(key);
}

void Platform::InputAccumulator::MouseMove(int32_t dx, int32_t dy)
{
    m_state.mouseDx = SaturatingAdd(m_state.mouseDx, dx);
    m_state.mouseDy = SaturatingAdd(m_state.mouseDy, dy);
}

void Platform::InputAccumulator::FocusGained()
{
    m_state.focused = true;
}

void Platform::InputAccumulator::FocusLost()
{
    m_state.down.reset();
    m_state.pressed.reset();
    m_state.mouseDx = 0;
    m_state.mouseDy = 0;
    m_state.focused = false;
    m_state.focusLost = true;
}

Platform::InputSnapshot Platform::InputAccumulator::Sample()
{
    const InputSnapshot snapshot = m_state;
    m_state.pressed.reset();
    m_state.mouseDx = 0;
    m_state.mouseDy = 0;
    m_state.focusLost = false;
    return snapshot;
}
