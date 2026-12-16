#include "Game/GameHud.h"

#include "Core/Log.h"
#include "Platform/Window.h"

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <cstdio>

namespace
{
    constexpr ImGuiWindowFlags kOverlayFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize;

    void Text(float size, const ImVec4& color, const char* text)
    {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * size);
        ImGui::TextColored(color, "%s", text);
        ImGui::PopFont();
    }

    void CenterText(float size, const ImVec4& color, const char* text)
    {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * size);
        const float width = ImGui::CalcTextSize(text).x;
        ImGui::SetCursorPosX(std::max(0.0f, (ImGui::GetContentRegionAvail().x - width) * 0.5f));
        ImGui::TextColored(color, "%s", text);
        ImGui::PopFont();
    }
}

Game::HudData Game::MakeHudData(const WorldState& state, float stepSeconds)
{
    HudData data;
    data.phase = state.phase;
    data.failReason = state.failReason;
    data.collected = CollectedCount(state);
    data.itemCount = ItemCount(state);
    data.timeLimit = state.timeLimitSeconds;
    data.secondsLeft = state.phase == GamePhase::Title || state.phase == GamePhase::Free ? state.timeLimitSeconds
                                                                                         : static_cast<float>(state.timeLeftSteps) * stepSeconds;
    data.restarts = state.restarts;
    return data;
}

Game::GameHud::~GameHud()
{
    Shutdown();
}

bool Game::GameHud::Initialize(Platform::Window& window)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    ImGui::StyleColorsDark();
    if (!ImGui_ImplWin32_Init(window.NativeHandle()))
    {
        Log::Error("ImGui_ImplWin32_Init failed");
        ImGui::DestroyContext();
        return false;
    }
    const float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(window.NativeHandle());
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    m_initialized = true;
    Log::Info("HUD: ImGui {} (display only, no window message hook; raw mouse goes to the camera)", ImGui::GetVersion());
    return true;
}

void Game::GameHud::Shutdown()
{
    if (!m_initialized)
    {
        return;
    }
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    m_initialized = false;
}

ImDrawData* Game::GameHud::BuildFrame(const HudData& data, const AnimHudData& anim)
{
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float margin = 16.0f * ImGui::GetStyle().FontScaleDpi;
    char line[96];

    // 위 왼쪽: 남은 아이템과 시간.
    ImGui::SetNextWindowPos(ImVec2(margin, margin));
    ImGui::SetNextWindowBgAlpha(0.45f);
    if (ImGui::Begin("##status", nullptr, kOverlayFlags))
    {
        std::snprintf(line, sizeof(line), "Items  %u / %u", data.collected, data.itemCount);
        Text(1.6f, data.collected == data.itemCount && data.itemCount > 0 ? ImVec4(0.45f, 1.0f, 0.45f, 1.0f) : ImVec4(1.0f, 0.85f, 0.25f, 1.0f), line);
        const bool low = data.phase == GamePhase::Playing && data.secondsLeft <= 5.0f;
        std::snprintf(line, sizeof(line), "Time  %.1f s", static_cast<double>(data.secondsLeft));
        Text(1.6f, low ? ImVec4(1.0f, 0.35f, 0.3f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f), line);
        if (data.restarts != 0)
        {
            std::snprintf(line, sizeof(line), "Restarts  %u", data.restarts);
            Text(1.0f, ImVec4(0.7f, 0.7f, 0.7f, 1.0f), line);
        }
    }
    ImGui::End();

    // 위 오른쪽: 애니메이션 상태와 가중치 (F3).
    if (anim.show)
    {
        ImGui::SetNextWindowPos(ImVec2(display.x - margin, margin), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        ImGui::SetNextWindowBgAlpha(0.45f);
        if (ImGui::Begin("##anim", nullptr, kOverlayFlags))
        {
            std::snprintf(line, sizeof(line), "Anim  %s", anim.state);
            Text(1.3f, ImVec4(0.6f, 0.9f, 1.0f, 1.0f), line);
            const ImVec4 grey(0.85f, 0.85f, 0.85f, 1.0f);
            std::snprintf(line, sizeof(line), "speed %.2f m/s   run %.2f   rate %.2fx", static_cast<double>(anim.speed), static_cast<double>(anim.run),
                static_cast<double>(anim.rate));
            Text(1.0f, grey, line);
            std::snprintf(line, sizeof(line), "phase %.2f   air %.2f (%.2f s)   land %.2f (%.2f s)", static_cast<double>(anim.phase),
                static_cast<double>(anim.air), static_cast<double>(anim.airSeconds), static_cast<double>(anim.land), static_cast<double>(anim.landSeconds));
            Text(1.0f, grey, line);
            std::snprintf(line, sizeof(line), "pose + palette %.1f us", anim.evaluateUs);
            Text(1.0f, grey, line);
        }
        ImGui::End();
    }

    // 아래 왼쪽: 조작 안내.
    if (data.phase != GamePhase::Free)
    {
        ImGui::SetNextWindowPos(ImVec2(margin, display.y - margin), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
        ImGui::SetNextWindowBgAlpha(0.35f);
        if (ImGui::Begin("##controls", nullptr, kOverlayFlags))
        {
            Text(1.0f, ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "WASD move   Shift sprint   Space jump   Mouse / Q E camera   R restart   F2 collision   Esc quit");
        }
        ImGui::End();
    }

    // 가운데: 상태와 안내.
    const char* title = nullptr;
    const char* sub = nullptr;
    ImVec4 color(1.0f, 1.0f, 1.0f, 1.0f);
    char subBuffer[96];
    switch (data.phase)
    {
    case GamePhase::Title:
        title = "GREYBOX COLLECT";
        std::snprintf(subBuffer, sizeof(subBuffer), "Collect all %u items in %.0f s.  Press Enter to start", data.itemCount, static_cast<double>(data.timeLimit));
        sub = subBuffer;
        color = ImVec4(1.0f, 0.85f, 0.25f, 1.0f);
        break;
    case GamePhase::Cleared:
        title = "CLEARED!";
        std::snprintf(subBuffer, sizeof(subBuffer), "%.1f s left.  Press R to play again", static_cast<double>(data.secondsLeft));
        sub = subBuffer;
        color = ImVec4(0.45f, 1.0f, 0.45f, 1.0f);
        break;
    case GamePhase::Failed:
        title = "FAILED";
        std::snprintf(subBuffer, sizeof(subBuffer), "%s.  Press R to restart", data.failReason == FailReason::Fell ? "You fell out of the arena" : "Time is up");
        sub = subBuffer;
        color = ImVec4(1.0f, 0.4f, 0.35f, 1.0f);
        break;
    default:
        break;
    }
    if (title != nullptr)
    {
        ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.32f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowBgAlpha(0.55f);
        if (ImGui::Begin("##banner", nullptr, kOverlayFlags))
        {
            CenterText(3.2f, color, title);
            CenterText(1.5f, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), sub);
        }
        ImGui::End();
    }

    ImGui::Render();
    return ImGui::GetDrawData();
}
