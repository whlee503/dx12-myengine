#include "Game/TickInput.h"

#include <Windows.h>

#include <limits>

namespace
{
    struct Binding
    {
        uint32_t key;
        uint32_t button;
    };

    constexpr Binding kBindings[] = {
        { 'W', Game::kButtonForward },
        { 'S', Game::kButtonBack },
        { 'A', Game::kButtonLeft },
        { 'D', Game::kButtonRight },
        { VK_SHIFT, Game::kButtonSprint },
        { VK_SPACE, Game::kButtonJump },
        { 'Q', Game::kButtonTurnLeft },
        { 'E', Game::kButtonTurnRight },
        { VK_RETURN, Game::kButtonStart },
        { 'R', Game::kButtonRestart },
    };

    int32_t ClampToInt32(int64_t value)
    {
        if (value > std::numeric_limits<int32_t>::max())
        {
            return std::numeric_limits<int32_t>::max();
        }
        if (value < std::numeric_limits<int32_t>::min())
        {
            return std::numeric_limits<int32_t>::min();
        }
        return static_cast<int32_t>(value);
    }

    // value를 count개로 나눈 index번째 몫. 몫의 합은 정확히 value다 (f(k) = value * k / count가 telescoping).
    int64_t Share(int64_t value, uint32_t index, uint32_t count)
    {
        return value * static_cast<int64_t>(index + 1) / static_cast<int64_t>(count) - value * static_cast<int64_t>(index) / static_cast<int64_t>(count);
    }
}

uint32_t Game::MapButtons(const std::bitset<256>& keys)
{
    uint32_t buttons = 0;
    for (const Binding& binding : kBindings)
    {
        if (keys.test(binding.key))
        {
            buttons |= binding.button;
        }
    }
    return buttons;
}

const char* Game::MouseSplitName(MouseSplit split)
{
    return split == MouseSplit::Even ? "even" : "first-step";
}

const char* Game::ButtonSamplingName(ButtonSampling sampling)
{
    return sampling == ButtonSampling::Latched ? "latched" : "held";
}

void Game::TickInputBuilder::AddSample(const Platform::InputSnapshot& snapshot)
{
    AddSample(MapButtons(snapshot.down), MapButtons(snapshot.pressed), snapshot.mouseDx, snapshot.mouseDy, snapshot.focusLost);
}

void Game::TickInputBuilder::AddSample(uint32_t heldButtons, uint32_t pressedButtons, int32_t mouseDx, int32_t mouseDy, bool focusLost)
{
    if (focusLost)
    {
        m_latched = 0;
        m_pendingX = 0;
        m_pendingY = 0;
    }
    m_held = heldButtons;
    m_latched |= pressedButtons;
    m_pendingX += mouseDx;
    m_pendingY += mouseDy;
}

Game::TickInput Game::TickInputBuilder::Take(uint32_t stepIndex, uint32_t stepCount)
{
    if (stepCount == 0)
    {
        return {};
    }
    if (stepIndex == 0)
    {
        m_frameX = m_pendingX;
        m_frameY = m_pendingY;
        m_frameLatched = m_latched;
        m_pendingX = 0;
        m_pendingY = 0;
        m_latched = 0;
    }
    TickInput input;
    input.pressed = stepIndex == 0 ? m_frameLatched : 0;
    input.buttons = m_held;
    if (m_sampling == ButtonSampling::Latched)
    {
        input.buttons |= input.pressed;
    }
    if (m_split == MouseSplit::Even)
    {
        input.mouseDx = ClampToInt32(Share(m_frameX, stepIndex, stepCount));
        input.mouseDy = ClampToInt32(Share(m_frameY, stepIndex, stepCount));
    }
    else if (stepIndex == 0)
    {
        input.mouseDx = ClampToInt32(m_frameX);
        input.mouseDy = ClampToInt32(m_frameY);
    }
    return input;
}
