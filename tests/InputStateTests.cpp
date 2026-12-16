// 게임 입력 상태와 스텝 입력 나누기 (src/Platform/Input.h, src/Game/TickInput.h, M9-2, 결정 0054).
#include "Game/TickInput.h"
#include "Platform/Input.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <limits>
#include <vector>

using Game::ButtonSampling;
using Game::MouseSplit;
using Game::TickInput;
using Game::TickInputBuilder;
using Platform::InputAccumulator;
using Platform::InputSnapshot;

TEST_CASE("held keys stay down across samples and pressed latches until the next sample")
{
    InputAccumulator input;
    input.FocusGained();
    input.KeyDown('W');
    InputSnapshot first = input.Sample();
    CHECK(first.IsDown('W'));
    CHECK(first.WasPressed('W'));
    CHECK(first.focused);

    // 다음 샘플: 아직 누르고 있지만 새로 누른 것은 아니다.
    InputSnapshot second = input.Sample();
    CHECK(second.IsDown('W'));
    CHECK_FALSE(second.WasPressed('W'));

    // 샘플 사이에 눌렀다 뗀 탭: down은 아니지만 pressed로 남는다.
    input.KeyDown(' ');
    input.KeyUp(' ');
    InputSnapshot tap = input.Sample();
    CHECK_FALSE(tap.IsDown(' '));
    CHECK(tap.WasPressed(' '));
    CHECK_FALSE(input.Sample().WasPressed(' '));
}

TEST_CASE("key auto-repeat is not a new press")
{
    InputAccumulator input;
    input.KeyDown('D');
    (void)input.Sample();
    input.KeyDown('D'); // 자동 반복
    input.KeyDown('D');
    const InputSnapshot snapshot = input.Sample();
    CHECK(snapshot.IsDown('D'));
    CHECK_FALSE(snapshot.WasPressed('D'));
}

TEST_CASE("mouse motion sums between samples, saturates, and is cleared by sampling")
{
    InputAccumulator input;
    input.MouseMove(3, -2);
    input.MouseMove(4, 5);
    InputSnapshot snapshot = input.Sample();
    CHECK(snapshot.mouseDx == 7);
    CHECK(snapshot.mouseDy == 3);
    snapshot = input.Sample();
    CHECK(snapshot.mouseDx == 0);
    CHECK(snapshot.mouseDy == 0);

    input.MouseMove(std::numeric_limits<int32_t>::max(), std::numeric_limits<int32_t>::min());
    input.MouseMove(10, -10);
    snapshot = input.Sample();
    CHECK(snapshot.mouseDx == std::numeric_limits<int32_t>::max());
    CHECK(snapshot.mouseDy == std::numeric_limits<int32_t>::min());
}

TEST_CASE("losing focus clears held keys, presses and mouse motion")
{
    InputAccumulator input;
    input.FocusGained();
    input.KeyDown('W');
    input.KeyDown(' ');
    input.MouseMove(40, 0);
    input.FocusLost();
    // 포커스를 잃은 동안 W를 떼도 WM_KEYUP이 오지 않는다. 그래도 눌린 채로 남지 않아야 한다.
    InputSnapshot snapshot = input.Sample();
    CHECK_FALSE(snapshot.IsDown('W'));
    CHECK_FALSE(snapshot.WasPressed(' '));
    CHECK(snapshot.mouseDx == 0);
    CHECK_FALSE(snapshot.focused);
    CHECK(snapshot.focusLost);

    input.FocusGained();
    snapshot = input.Sample();
    CHECK(snapshot.focused);
    CHECK_FALSE(snapshot.focusLost);
}

TEST_CASE("keys map to game buttons")
{
    std::bitset<256> keys;
    keys.set('W');
    keys.set('D');
    keys.set(0x10); // VK_SHIFT
    CHECK(Game::MapButtons(keys) == (Game::kButtonForward | Game::kButtonRight | Game::kButtonSprint));
}

TEST_CASE("even mouse split gives every step a share and the shares sum exactly")
{
    for (const int32_t total : { 0, 1, 7, -7, 100, -101, 9999 })
    {
        for (uint32_t steps = 1; steps <= 7; ++steps)
        {
            TickInputBuilder builder(MouseSplit::Even, ButtonSampling::Latched);
            builder.AddSample(0, 0, total, -total);
            int64_t sumX = 0;
            int64_t sumY = 0;
            int32_t minShare = std::numeric_limits<int32_t>::max();
            int32_t maxShare = std::numeric_limits<int32_t>::min();
            for (uint32_t i = 0; i < steps; ++i)
            {
                const TickInput input = builder.Take(i, steps);
                sumX += input.mouseDx;
                sumY += input.mouseDy;
                minShare = std::min(minShare, input.mouseDx);
                maxShare = std::max(maxShare, input.mouseDx);
            }
            CHECK(sumX == total);
            CHECK(sumY == -total);
            // 몫의 차이는 1 count 이하다.
            CHECK(maxShare - minShare <= 1);
        }
    }
}

TEST_CASE("first-step mouse split gives the whole frame motion to the first step")
{
    TickInputBuilder builder(MouseSplit::FirstStep, ButtonSampling::Latched);
    builder.AddSample(0, 0, 30, 9);
    CHECK(builder.Take(0, 3).mouseDx == 30);
    CHECK(builder.Take(1, 3).mouseDx == 0);
    CHECK(builder.Take(2, 3).mouseDy == 0);
}

TEST_CASE("input of frames without steps carries over to the next step")
{
    TickInputBuilder builder;
    // 0 스텝 프레임 둘: Take가 불리지 않는다.
    builder.AddSample(0, Game::kButtonJump, 5, 0);
    builder.AddSample(0, 0, 6, 1);
    const TickInput first = builder.Take(0, 1);
    CHECK(first.mouseDx == 11);
    CHECK(first.mouseDy == 1);
    CHECK(first.pressed == Game::kButtonJump);
    CHECK(first.buttons == Game::kButtonJump);
    // 가져간 뒤에는 비어 있다.
    builder.AddSample(0, 0, 0, 0);
    const TickInput second = builder.Take(0, 1);
    CHECK(second == TickInput{});
}

TEST_CASE("a press only reaches the first step of its frame")
{
    TickInputBuilder builder;
    builder.AddSample(Game::kButtonForward, Game::kButtonForward, 0, 0);
    const TickInput first = builder.Take(0, 2);
    const TickInput second = builder.Take(1, 2);
    CHECK(first.pressed == Game::kButtonForward);
    CHECK(second.pressed == 0);
    CHECK(first.buttons == Game::kButtonForward);
    CHECK(second.buttons == Game::kButtonForward);
}

TEST_CASE("latched sampling keeps a short tap that held sampling loses")
{
    // 샘플 사이에 눌렀다 뗀 탭: held 비트는 0, pressed 비트만 있다.
    TickInputBuilder latched(MouseSplit::Even, ButtonSampling::Latched);
    TickInputBuilder held(MouseSplit::Even, ButtonSampling::Held);
    latched.AddSample(0, Game::kButtonRight, 0, 0);
    held.AddSample(0, Game::kButtonRight, 0, 0);
    CHECK(latched.Take(0, 1).buttons == Game::kButtonRight);
    CHECK(held.Take(0, 1).buttons == 0);
}

TEST_CASE("focus loss drops input accumulated for the next step")
{
    TickInputBuilder builder;
    builder.AddSample(Game::kButtonForward, Game::kButtonJump, 50, 0);
    // 다음 샘플에서 포커스를 잃었다: 쌓인 눌림과 마우스를 버린다.
    builder.AddSample(0, 0, 0, 0, true);
    const TickInput input = builder.Take(0, 1);
    CHECK(input == TickInput{});
}
