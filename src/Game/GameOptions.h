#pragma once

#include "Game/AutoInput.h"
#include "Game/GameLoop.h"
#include "Game/GameScene.h"
#include "Game/ItemVisual.h"
#include "Renderer/RenderFeatures.h"

#include <cstdint>
#include <filesystem>

// myengine_game 명령줄 (M9-2). 렌더러 쪽 인자 이름은 myengine과 같다 (--no-vsync, --frames-in-flight, --render-thread ...).
//
//   --scene PATH|sponza | --no-scene   배경 씬 (기본 sponza, 없으면 큐브만 포워드로)
//   --width N --height N               창 클라이언트 크기 (기본 1280x720)
//   --vsync | --no-vsync               (기본 켬)
//   --frames-in-flight 1~3             (기본 2)
//   --render-thread | --no-render-thread  (기본 켬, 앞섬 1, 결정 0024)
//   --debug-layer | --no-debug-layer, --gpu-validation | --no-gpu-validation  (debug 빌드 기본 켬)
//   --frames N                         N프레임 뒤 끝냄
//   --steps N                          시뮬레이션 N스텝 뒤 끝냄 (기록 길이)
//   --time-step fixed|variable         고정 스텝 + 보간(기본) / 프레임마다 가변 스텝 하나 (비교용, 결정 0053)
//   --tick-rate N                      초당 스텝 수 (기본 120, 결정 0058)
//   --max-steps N                      한 프레임 최대 스텝 수, 0은 제한 없음 (기본 8)
//   --render-blend interpolate|extrapolate|current   스텝 사이 렌더 자세 (기본 interpolate)
//   --mouse-split even|first-step      한 프레임의 마우스 이동을 스텝에 나누는 방식 (기본 even, 결정 0054)
//   --button-sampling latched|held     짧은 탭을 스텝에 걸쇠로 남기나 (기본 latched)
//   --record PATH                      스텝 입력과 상태 해시를 기록한다
//   --replay PATH                      기록의 스텝 입력으로 돌리고 스텝마다 해시를 비교한다. 기록 끝에서 끝냄. 어긋나면 종료 코드 2
//   --auto-input off|demo|probe        자동 입력 스레드 (기본 off)
//   --auto-input-seed N                (기본 1)
//   --probe-taps N                     probe 탭 수 (기본 200). 다 보내면 끝냄
//   --latency-csv PATH                 probe 탭마다 한 줄
//   --measure CSV                      워밍업 300 + 표본 1000프레임을 myengine과 같은 형식으로 재고 끝낸다 (M9-6, measurements/README.md)
//   --capture PATH --capture-frame N   N번째 프레임 화면을 PNG로 (기본 60)
//   --loop-bench DIR                   창 없이 시간 처리·캐릭터 비교 측정을 하고 CSV를 DIR에 쓴다 (결정 0053~0058)
//   --anim-bench DIR                   창 없이 캐릭터 애니메이션 측정(발 미끄러짐, 포즈 비용)을 하고 CSV를 DIR에 쓴다 (M10-4, 결정 0078)
//   --spring-arm on|off                카메라 팔이 상자에 막히면 당긴다 (기본 on, 결정 0057)
//   --camera-arm <m>                   카메라 팔 길이 (기본 3.2 m, 0.5~8). 렌더 쪽 값이라 기록·해시와 상관없다 (M11-2 손 플레이 비교용)
//   --camera orbit|overview            3인칭 궤도 카메라(기본) / 고정 전경 시점 (렌더 쪽만, 캡처용)
//   --level sponza|greybox             레벨 (기본 sponza, M11-2 결정 0085. 결정 0081). 재생은 기록 머리의 레벨로 덮어쓴다
//   --show-collision                   충돌 상자를 그리고 시작한다 (Sponza 레벨은 기본 숨김, F2로 켜고 끈다. 결정 0082)
//   --item-motion on|off               아이템이 돌고 떠오른다 (기본 on, 렌더 쪽만이라 기록·해시와 상관없다. 결정 0086)
//   --ambient R,G,B                    디퍼드 라이팅의 앰비언트 색 (선형, 기본은 게임 조명 값. 결정 0087). 렌더 쪽만
//   --light-direction X,Y,Z            해가 나아가는 방향 (기본은 게임 조명 값, 이름은 myengine과 같다). 렌더 쪽만
//   --hide-character                   캐릭터를 그리지 않는다 (휘도 측정의 캐릭터 픽셀 마스크용, M11-3)
//   --step-per-frame                   프레임마다 스텝 하나 분의 시간을 넣는다 (벽시계 대신. 재생 + --capture-frame을 틱에 묶는 측정용, M11-3)
//   --time-limit S                     제한 시간 (초, 기본은 레벨 값). 기록과 재생은 같은 값이어야 한다 (결정 0061)
//   --skip-title                       시작 화면 없이 바로 플레이 (캡처와 측정용)
//   --no-hud                           ImGui HUD를 켜지 않는다 (결정 0062)
//   --character mannequin|box          캐릭터: Mannequiny 스킨드 메시와 애니메이션(기본, M10-4 결정 0077) / M9의 상자.
//                                      배경 씬이 없거나 포워드 경로면 스킨드 프록시가 그려지지 않으므로 상자로 그린다
//   --anim-debug                       애니메이션 상태·가중치 패널을 켜고 시작한다 (F3으로 켜고 끈다)
//   --shadow-method csm|rt             그림자: 캐스케이드(기본) / RT 섀도우 (M9-5, 이름과 뜻은 myengine과 같다, 결정 0045)
//   --reflections off|rt               RT 반사 (기본 off, 결정 0046). RT를 하나라도 켜면 배경 씬을 BLAS와 함께 올린다
//   --rt-reflection-sampling mirror|ggx, --rt-reflection-override none|floor|all,
//   --rt-reflection-override-roughness F, --rt-reflection-override-metallic F  (myengine과 같다)
//   --rt-tlas-update auto|rebuild|refit, --rt-tlas-rebuild-interval N (기본 32)  TLAS 갱신 (결정 0043, 0066)
//   게임 물체(캐릭터, 레벨 상자, 아이템)는 큐브 BLAS를 같이 쓰는 TLAS 인스턴스로 RT 그림자·반사에 나온다 (결정 0064)
//
// 단축키: Enter 시작, W/S/A/D 카메라 기준 이동, Shift 질주, Space 점프, 마우스 또는 Q/E 카메라 회전(마우스 Y는 pitch), R 재시작,
// 1~3 frames in flight, F2 충돌 상자 표시, F3 애니메이션 패널, Esc 끝냄.
namespace Game
{
#if defined(MYENGINE_DEBUG)
    constexpr bool kDebugBuild = true;
#else
    constexpr bool kDebugBuild = false;
#endif

    struct GameOptions
    {
        std::filesystem::path scenePath = L"sponza";
        bool debugLayer = kDebugBuild;
        bool gpuValidation = kDebugBuild;
        bool vsync = true;
        uint32_t width = 1280;
        uint32_t height = 720;
        uint32_t framesInFlight = 2;
        bool renderThread = true;
        uint64_t frameLimit = 0;
        uint64_t stepLimit = 0;
        // 게임의 기본 레벨은 Sponza 1층이다 (M11-2, 결정 0085). 그레이박스는 --level greybox (테스트·비교 레벨).
        GameLoopSettings loop{ .level = LevelId::Sponza };
        std::filesystem::path recordPath;
        std::filesystem::path replayPath;
        AutoInputMode autoInput = AutoInputMode::Off;
        uint32_t autoInputSeed = 1;
        uint32_t probeTaps = 200;
        std::filesystem::path latencyCsv;
        std::filesystem::path measurePath;
        std::filesystem::path capturePath;
        uint64_t captureFrame = 60;
        std::filesystem::path loopBenchDir;
        std::filesystem::path animBenchDir;
        bool springArm = true;
        float cameraArm = 3.2f;
        bool overviewCamera = false;
        bool hud = true;
        // 캐릭터를 Mannequiny 스킨드 메시로 (false면 M9의 상자).
        bool skinnedCharacter = true;
        bool animDebug = false;
        // 충돌 상자를 처음부터 그린다 (레벨 기본값 위에 켠다).
        bool showCollision = false;
        // 아이템의 렌더 쪽 모양 (결정 0086). itemMotion이 꺼지면 M11-2처럼 멈춘 큐브다.
        bool itemMotion = true;
        // 캐릭터를 그리지 않는다 (측정용: 같은 프레임의 그린 화면과 비교해 캐릭터 픽셀을 고른다). 시뮬레이션은 그대로.
        bool hideCharacter = false;
        // 프레임마다 스텝 하나 (측정용, 벽시계 대신). 재생 캡처의 프레임 번호를 틱에 묶는다.
        bool stepPerFrame = false;
        ItemVisualSettings itemVisual;
        // 게임 조명 (결정 0087).
        GameLighting lighting;
        // 렌더링 기능 (M9-5): RT 섀도우·반사·TLAS 갱신만 인자로 받는다. 나머지는 기본값이다.
        RenderFeatures features;
        // 배경 씬을 BLAS와 함께 올린다 (TLAS를 쓰는 기능이 켜졌을 때).
        bool sceneBlas = false;
    };

    GameOptions ParseGameCommandLine();
    void LogGameOptions(const GameOptions& options);
}
