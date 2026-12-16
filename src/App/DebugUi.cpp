#include "App/DebugUi.h"

#include "Core/Log.h"
#include "Platform/Window.h"

#include <imgui.h>
#include <imgui_impl_win32.h>

// imgui_impl_win32.h는 <windows.h>를 끌어오지 않으려고 이 선언을 #if 0 안에 둔다. 헤더의 안내대로 직접 선언한다.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

DebugUi::~DebugUi()
{
    Shutdown();
}

bool DebugUi::Initialize(Platform::Window& window, bool visible)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    // 창 위치와 크기를 imgui.ini로 남기지 않는다. 실행 폴더에 파일을 쓰지 않는다.
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    ImGui::StyleColorsDark();

    if (!ImGui_ImplWin32_Init(window.NativeHandle()))
    {
        Log::Error("ImGui_ImplWin32_Init failed");
        ImGui::DestroyContext();
        return false;
    }

    // 창은 per-monitor DPI를 인식한다 (Platform::Window). 배율이 걸린 모니터에서도 글자가 읽히게 키운다.
    const float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(window.NativeHandle());
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;

    m_window = &window;
    m_visible = visible;
    m_initialized = true;

    // 숨긴 동안에는 넘기지 않는다. NewFrame 없이 넘기면 ImGui의 입력 이벤트 큐가 계속 쌓인다.
    window.SetMessageHook([this](HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) -> std::optional<LRESULT>
    {
        if (!m_visible)
        {
            return std::nullopt;
        }
        // true를 돌려주는 것은 커서를 ImGui가 정한 WM_SETCURSOR 정도다. 나머지는 창이 평소대로 처리한다.
        if (ImGui_ImplWin32_WndProcHandler(hwnd, message, wParam, lParam))
        {
            return TRUE;
        }
        return std::nullopt;
    });
    Log::Info("ImGui {} initialized (DPI scale {:.2f}, {})", ImGui::GetVersion(), scale, visible ? "visible" : "hidden, F1 shows");
    return true;
}

void DebugUi::Shutdown()
{
    if (!m_initialized)
    {
        return;
    }
    m_window->SetMessageHook({});
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    m_window = nullptr;
    m_initialized = false;
}

bool DebugUi::WantsKeyboard() const
{
    return m_initialized && m_visible && ImGui::GetIO().WantCaptureKeyboard;
}

void DebugUi::BeginFrame()
{
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
}

ImDrawData* DebugUi::EndFrame()
{
    ImGui::Render();
    return ImGui::GetDrawData();
}
