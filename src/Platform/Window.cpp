#include "Platform/Window.h"

#include "Core/Clock.h"
#include "Core/Log.h"

#include <string>

namespace
{
    constexpr wchar_t kWindowClassName[] = L"MyEngineWindow";
    constexpr LONG kMinClientWidth = 160;
    constexpr LONG kMinClientHeight = 120;

    constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;
    constexpr DWORD kWindowExStyle = 0;

    // 배율이 걸린 모니터에서도 swapchain 크기가 실제 픽셀 수와 같도록 per-monitor DPI 인식을 켠다.
    // 끄면 DWM이 확대해서 보여 주므로 측정 해상도(1920x1080)가 실제 출력과 달라진다.
    void EnableDpiAwareness()
    {
        if (!::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        {
            // 매니페스트나 이전 호출로 이미 정해졌으면 실패한다. 그 값을 그대로 쓴다.
            Log::Warning("SetProcessDpiAwarenessContext failed (error {})", ::GetLastError());
        }
    }

    bool RegisterWindowClass(HINSTANCE instance, WNDPROC proc)
    {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = proc;
        wc.hInstance = instance;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kWindowClassName;
        // 배경 브러시는 두지 않는다. 화면은 swapchain이 채운다.
        if (::RegisterClassExW(&wc) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        {
            Log::Error("RegisterClassExW failed (error {})", ::GetLastError());
            return false;
        }
        return true;
    }

    SIZE ClientToWindowSize(LONG width, LONG height, UINT dpi)
    {
        RECT rect{ 0, 0, width, height };
        ::AdjustWindowRectExForDpi(&rect, kWindowStyle, FALSE, kWindowExStyle, dpi);
        return { rect.right - rect.left, rect.bottom - rect.top };
    }
}

Platform::Window::~Window()
{
    if (m_hwnd != nullptr)
    {
        ::DestroyWindow(m_hwnd);
    }
}

bool Platform::Window::Create(std::wstring_view title, uint32_t width, uint32_t height)
{
    EnableDpiAwareness();

    const HINSTANCE instance = ::GetModuleHandleW(nullptr);
    if (!RegisterWindowClass(instance, &Window::WindowProc))
    {
        return false;
    }

    // 창은 주 모니터에 만들어지므로 그 DPI(= 시스템 DPI)로 테두리 크기를 더한다.
    const SIZE windowSize = ClientToWindowSize(static_cast<LONG>(width), static_cast<LONG>(height), ::GetDpiForSystem());
    const std::wstring titleText(title);

    m_hwnd = ::CreateWindowExW(
        kWindowExStyle, kWindowClassName, titleText.c_str(), kWindowStyle,
        CW_USEDEFAULT, CW_USEDEFAULT, windowSize.cx, windowSize.cy,
        nullptr, nullptr, instance, this);
    if (m_hwnd == nullptr)
    {
        Log::Error("CreateWindowExW failed (error {})", ::GetLastError());
        return false;
    }

    ::ShowWindow(m_hwnd, SW_SHOWDEFAULT);

    // ShowWindow 안에서 WM_SETFOCUS가 이미 왔을 수 있다. 오지 않았으면(다른 창이 앞에 있다) 포커스 없음으로 시작한다.
    if (::GetFocus() == m_hwnd)
    {
        m_input.FocusGained();
    }

    RECT client{};
    ::GetClientRect(m_hwnd, &client);
    m_clientSize = { static_cast<uint32_t>(client.right), static_cast<uint32_t>(client.bottom) };
    m_reportedSize = m_clientSize;
    Log::Info("Window created: client {}x{}, DPI {}", m_clientSize.width, m_clientSize.height, ::GetDpiForWindow(m_hwnd));
    return true;
}

bool Platform::Window::PumpMessages()
{
    // 최소화 중에는 그릴 것이 없으므로 메시지가 올 때까지 CPU를 쓰지 않고 기다린다.
    if (m_minimized)
    {
        ::WaitMessage();
    }

    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        if (msg.message == WM_QUIT)
        {
            m_closeRequested = true;
            break;
        }
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    return !m_closeRequested;
}

std::optional<Platform::WindowSize> Platform::Window::ConsumeResize()
{
    if (m_minimized || m_clientSize.width == 0 || m_clientSize.height == 0 || m_clientSize == m_reportedSize)
    {
        return std::nullopt;
    }
    m_reportedSize = m_clientSize;
    return m_clientSize;
}

std::vector<Platform::KeyPress> Platform::Window::ConsumeKeyPresses()
{
    std::vector<KeyPress> keys;
    keys.swap(m_keyPresses);
    return keys;
}

bool Platform::Window::EnableRawMouse()
{
    if (m_rawMouse)
    {
        return true;
    }
    // usage page 1(generic desktop), usage 2(mouse). 플래그 없음: 창이 앞에 있을 때만 받고, 보통의 WM_MOUSEMOVE도 그대로 온다.
    RAWINPUTDEVICE device{};
    device.usUsagePage = 0x01;
    device.usUsage = 0x02;
    device.dwFlags = 0;
    device.hwndTarget = m_hwnd;
    if (!::RegisterRawInputDevices(&device, 1, sizeof(device)))
    {
        Log::Error("RegisterRawInputDevices failed (error {})", ::GetLastError());
        return false;
    }
    m_rawMouse = true;
    Log::Info("Raw mouse input registered");
    return true;
}

void Platform::Window::SetTitle(std::wstring_view title)
{
    if (m_hwnd != nullptr)
    {
        const std::wstring text(title);
        ::SetWindowTextW(m_hwnd, text.c_str());
    }
}

void Platform::Window::RequestClose()
{
    if (m_hwnd != nullptr)
    {
        ::PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
    }
}

LRESULT CALLBACK Platform::Window::WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        auto* window = static_cast<Window*>(create->lpCreateParams);
        window->m_hwnd = hwnd;
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
    }

    auto* window = reinterpret_cast<Window*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (window == nullptr)
    {
        return ::DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return window->HandleMessage(message, wParam, lParam);
}

LRESULT Platform::Window::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (m_messageHook)
    {
        if (const std::optional<LRESULT> result = m_messageHook(m_hwnd, message, wParam, lParam))
        {
            return *result;
        }
    }

    switch (message)
    {
    case WM_SIZE:
        m_minimized = (wParam == SIZE_MINIMIZED);
        if (!m_minimized)
        {
            m_clientSize = { LOWORD(lParam), HIWORD(lParam) };
        }
        return 0;

    case WM_GETMINMAXINFO:
    {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        const SIZE minSize = ClientToWindowSize(kMinClientWidth, kMinClientHeight, ::GetDpiForWindow(m_hwnd));
        info->ptMinTrackSize = { minSize.cx, minSize.cy };
        return 0;
    }

    case WM_DPICHANGED:
    {
        // 다른 배율의 모니터로 옮겼다. Windows가 제안한 크기로 바꾸면 WM_SIZE가 뒤따른다.
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        Log::Info("DPI changed to {} (suggested window {}x{})", HIWORD(wParam),
            suggested->right - suggested->left, suggested->bottom - suggested->top);
        ::SetWindowPos(m_hwnd, nullptr, suggested->left, suggested->top,
            suggested->right - suggested->left, suggested->bottom - suggested->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }

    case WM_KEYDOWN:
        // lParam의 30번 비트: 이전에도 눌려 있었음(자동 반복).
        if ((lParam & (1 << 30)) == 0)
        {
            m_keyPresses.push_back({ static_cast<uint32_t>(wParam), Clock::Now() });
        }
        m_input.KeyDown(static_cast<uint32_t>(wParam));
        return 0;

    // 아래 넷은 상태만 기록하고 기본 처리를 그대로 한다 (Alt 메뉴, Alt+F4, 포커스 처리).
    case WM_KEYUP:
    case WM_SYSKEYUP:
        m_input.KeyUp(static_cast<uint32_t>(wParam));
        return ::DefWindowProcW(m_hwnd, message, wParam, lParam);

    case WM_SYSKEYDOWN:
        m_input.KeyDown(static_cast<uint32_t>(wParam));
        return ::DefWindowProcW(m_hwnd, message, wParam, lParam);

    case WM_SETFOCUS:
        m_input.FocusGained();
        return ::DefWindowProcW(m_hwnd, message, wParam, lParam);

    case WM_KILLFOCUS:
        // 포커스를 잃은 동안 뗀 키는 WM_KEYUP이 오지 않는다. 누른 상태를 비운다 (결정 0054).
        m_input.FocusLost();
        return ::DefWindowProcW(m_hwnd, message, wParam, lParam);

    case WM_INPUT:
    {
        if (m_rawMouse)
        {
            RAWINPUT raw{};
            UINT size = sizeof(raw);
            if (::GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1)
                && raw.header.dwType == RIM_TYPEMOUSE && (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
            {
                m_input.MouseMove(raw.data.mouse.lLastX, raw.data.mouse.lLastY);
            }
        }
        // WM_INPUT은 DefWindowProc가 raw input 버퍼를 정리한다.
        return ::DefWindowProcW(m_hwnd, message, wParam, lParam);
    }

    case kSyntheticMouseMessage:
        m_input.MouseMove(static_cast<int32_t>(static_cast<int64_t>(wParam)), static_cast<int32_t>(static_cast<int64_t>(lParam)));
        return 0;

    case WM_ERASEBKGND:
        // GDI로 배경을 지우면 present 전에 깜빡인다.
        return 1;

    case WM_CLOSE:
        // 창은 바로 부수지 않는다. 메인 루프가 swapchain을 먼저 정리한 뒤 Window 소멸자가 부순다.
        m_closeRequested = true;
        return 0;

    case WM_DESTROY:
        ::SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, 0);
        m_hwnd = nullptr;
        ::PostQuitMessage(0);
        return 0;

    default:
        return ::DefWindowProcW(m_hwnd, message, wParam, lParam);
    }
}
