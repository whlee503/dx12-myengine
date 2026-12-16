#pragma once

#include "Platform/Input.h"

#include <Windows.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace Platform
{
    struct WindowSize
    {
        uint32_t width = 0;
        uint32_t height = 0;

        bool operator==(const WindowSize&) const = default;
    };

    // 키 누름 하나. qpc는 창 프로시저가 WM_KEYDOWN을 처리한 시각(Core/Clock.h)이다.
    struct KeyPress
    {
        uint32_t key = 0;
        int64_t qpc = 0;
    };

    // 자동 입력(게임의 --auto-input, 결정 0054)이 raw 마우스 대신 보내는 상대 이동. wParam, lParam은 int32 dx, dy다.
    // WM_INPUT은 다른 프로세스나 스레드가 만들 수 없으므로 같은 누적 함수(InputAccumulator::MouseMove)로 들어가는 메시지를 따로 둔다.
    constexpr UINT kSyntheticMouseMessage = WM_APP + 1;

    // 창 프로시저가 자기 처리보다 먼저 부르는 함수. 값을 돌려주면 그 값으로 메시지 처리를 끝내고,
    // std::nullopt면 창이 평소대로 처리한다. Platform이 위 계층(디버그 UI)을 직접 부르지 않도록 위 계층이 등록한다 (결정 0011).
    using MessageHook = std::function<std::optional<LRESULT>(HWND, UINT, WPARAM, LPARAM)>;

    // Win32 창 하나와 그 메시지 처리.
    // 크기 변경은 즉시 처리하지 않고 기록만 해 두었다가 메인 루프가 ConsumeResize()로 가져간다.
    // 테두리를 끄는 동안(WM_ENTERSIZEMOVE ~ WM_EXITSIZEMOVE)은 Win32 모달 루프 안이라
    // 메인 루프가 돌지 않으므로, 끌기가 끝난 뒤 한 번만 반영된다.
    class Window
    {
    public:
        Window() = default;
        ~Window();

        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;

        // 클라이언트 영역이 width x height 물리 픽셀인 창을 만들고 보여 준다.
        bool Create(std::wstring_view title, uint32_t width, uint32_t height);

        // 쌓인 메시지를 모두 처리한다. 최소화 상태에서는 메시지가 올 때까지 잠든다.
        // 창 닫기(WM_CLOSE)나 WM_QUIT을 받으면 false. 창은 소멸자에서 부순다.
        bool PumpMessages();

        // 마지막으로 가져간 뒤 클라이언트 크기가 바뀌었으면 새 크기. 최소화 중에는 보고하지 않는다.
        std::optional<WindowSize> ConsumeResize();

        // 마지막으로 가져간 뒤 눌린 키(가상 키 코드, 자동 반복 제외)를 눌린 순서대로 돌려주고 비운다.
        // 입력 시스템은 아니다. 실행 중 설정 전환용 단축키와 입력→화면 지연 확인용 키만 다룬다.
        std::vector<KeyPress> ConsumeKeyPresses();

        // 게임 입력 상태 (M9-2, 결정 0054). 키의 누름 상태와 포커스는 언제나 모은다. raw 마우스는 EnableRawMouse 뒤에만 온다.
        // 입력 샘플링 자리에서 프레임마다 한 번 부른다 (샘플링 사이에 모은 것을 비운다).
        InputSnapshot SampleInput() { return m_input.Sample(); }
        // raw input으로 마우스 상대 이동을 받는다 (RegisterRawInputDevices, 포커스가 있을 때만). 측정·데모 실행 파일은 부르지 않는다.
        bool EnableRawMouse();

        // 메시지 훅을 등록한다. 빈 함수를 넘기면 해제한다. 훅이 가리키는 객체가 창보다 먼저 사라지면 그 전에 해제해야 한다.
        void SetMessageHook(MessageHook hook) { m_messageHook = std::move(hook); }

        void SetTitle(std::wstring_view title);
        void RequestClose();

        HWND NativeHandle() const { return m_hwnd; }
        WindowSize ClientSize() const { return m_clientSize; }
        bool IsMinimized() const { return m_minimized; }

    private:
        static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
        LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);

        HWND m_hwnd = nullptr;
        WindowSize m_clientSize{};
        WindowSize m_reportedSize{};
        std::vector<KeyPress> m_keyPresses;
        InputAccumulator m_input;
        bool m_rawMouse = false;
        MessageHook m_messageHook;
        bool m_minimized = false;
        bool m_closeRequested = false;
    };
}
