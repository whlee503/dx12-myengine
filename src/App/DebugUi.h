#pragma once

struct ImDrawData;

namespace Platform
{
    class Window;
}

// Dear ImGui 컨텍스트와 Win32 백엔드, 창 메시지 연결, 보이기/숨기기. 결정 0011.
//
// - 창 메시지는 Platform::Window의 메시지 훅으로 받는다. Platform은 ImGui를 모른다.
// - 숨긴 동안에는 메시지를 ImGui에 넘기지 않고 NewFrame/Render도 하지 않는다. 프레임 비용이 0이고,
//   NewFrame 없이 입력 이벤트만 쌓이는 일도 없다.
// - DX12 백엔드는 Renderer(ImGuiPass)가 맡는다. Renderer보다 먼저 만들고(Initialize) 나중에 부순다(Shutdown).
class DebugUi
{
public:
    DebugUi() = default;
    ~DebugUi();

    DebugUi(const DebugUi&) = delete;
    DebugUi& operator=(const DebugUi&) = delete;

    bool Initialize(Platform::Window& window, bool visible);
    // Renderer::Shutdown 뒤에 부른다. 창의 메시지 훅도 해제한다.
    void Shutdown();

    bool Visible() const { return m_visible; }
    void SetVisible(bool visible) { m_visible = visible; }

    // ImGui 창이 키보드 입력을 쓰는 중인지 (숨겼으면 false). 이때는 단축키를 처리하지 않는다.
    bool WantsKeyboard() const;

    // 보일 때만 부른다. Renderer::BeginUiFrame 뒤, 패널을 그리기 전.
    void BeginFrame();
    // 패널을 그린 뒤 부른다. Renderer::RenderFrame에 넘길 그리기 데이터.
    ImDrawData* EndFrame();

private:
    Platform::Window* m_window = nullptr;
    bool m_initialized = false;
    bool m_visible = true;
};
