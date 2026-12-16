#pragma once

#include "Game/GameWorld.h"

struct ImDrawData;

namespace Platform
{
    class Window;
}

// 게임 HUD (M9-4, 결정 0062): Dear ImGui로 남은 아이템, 남은 시간, 상태(시작 / 플레이 / 클리어 / 실패와 안내)를 그린다.
//
// - 표시 전용이다. 창에 입력 플래그(NoInputs)를 주고 창 메시지 훅도 달지 않는다: raw 마우스는 늘 카메라로 가고, ImGui는 마우스도
//   키도 받지 않는다 (키보드는 TickInput 경로가 받는다). 그래서 입력 기록과 결정론에 ImGui가 끼지 않는다.
// - 글자는 영어 ASCII다 (기본 폰트에 한글 글리프가 없다).
// - ImGui 컨텍스트는 Renderer(DX12 백엔드)보다 먼저 만들고 나중에 부순다. 선언 순서가 그것을 보장한다 (DebugUi와 같다).
namespace Game
{
    // HUD가 읽는 월드의 요약. 시뮬레이션 상태(보간하지 않은 현재 스텝)에서 만든다.
    struct HudData
    {
        GamePhase phase = GamePhase::Free;
        FailReason failReason = FailReason::None;
        uint32_t collected = 0;
        uint32_t itemCount = 0;
        // 남은 시간 (초). Title은 제한 시간 전체.
        float secondsLeft = 0.0f;
        float timeLimit = 0.0f;
        uint32_t restarts = 0;
    };

    HudData MakeHudData(const WorldState& state, float stepSeconds);

    // 애니메이션 디버그 패널 (M10-4, F3): 상태와 블렌드 가중치. 렌더 자세(보간한 값)에서 만든다.
    struct AnimHudData
    {
        bool show = false;
        const char* state = "";
        float speed = 0.0f;  // 속도 파라미터 (m/s)
        float run = 0.0f;    // idle ↔ run 가중치
        float rate = 0.0f;   // run 재생 속도
        float phase = 0.0f;
        float air = 0.0f;
        float land = 0.0f;
        float airSeconds = 0.0f;
        float landSeconds = 0.0f;
        double evaluateUs = 0.0;
    };

    class GameHud
    {
    public:
        GameHud() = default;
        ~GameHud();

        GameHud(const GameHud&) = delete;
        GameHud& operator=(const GameHud&) = delete;

        bool Initialize(Platform::Window& window);
        // Renderer::Shutdown 뒤에 부른다.
        void Shutdown();

        // 프레임마다 한 번: NewFrame → 패널 → Render. 그리기 데이터를 낸다 (RenderThread::CaptureUi에 넘긴다).
        ImDrawData* BuildFrame(const HudData& data, const AnimHudData& anim = {});

    private:
        bool m_initialized = false;
    };
}
