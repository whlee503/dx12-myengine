// 명령줄 해석: 실행 인자 도움말(아래 주석)과 ParseCommandLine (결정 0048). Options 타입은 MainInternal.h.
// 아래 도움말 주석(약 19 KB)과 ParseCommandLine 함수 하나(약 32 KB)라 이 파일은 30 KB를 넘는다 (본문을 고치지 않고는 줄일 수 없다, 결정 0048).

#include "App/MainInternal.h"

#include "App/CameraPresets.h"
#include "Core/Log.h"
#include "Core/Text.h"
#include "Renderer/RenderFeatures.h"

#include <Windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

// 종료 코드: 0 정상, 1 초기화 실패, 2 debug layer 경고나 남은 객체, 지연 삭제 위반, 씬 재로드 검사 실패(상태가 다르거나 씬을 올리지 못함),
// 또는 소유 스레드 위반(debug, profile), 3 치명적 오류(Log::Fatal).
//
// 실행 인자
//   --debug-layer / --no-debug-layer        debug layer (debug 빌드 기본 켬, 그 외 끔)
//   --gpu-validation / --no-gpu-validation  GPU-based validation (debug 빌드 기본 켬)
//   --vsync / --no-vsync                    기본 켬. 끄면 tearing이 지원될 때 즉시 표시
//   --width N --height N                    클라이언트 크기 (기본 1280x720)
//   --frames N                              N프레임 후 종료 (자동 확인용)
//   --frames-in-flight N                    1~3 (기본 2, 결정 0013). 1은 M0와 같은 대조군
//   --fif-cycle N                           N프레임마다 fif를 1 → 2 → 3 → 1로 바꾼다 (전환 경로 확인, 같은 실행 안 비교용)
//   --measure PATH                          프레임 시간을 측정 규칙대로 모아 CSV로 쓰고 중앙값과 p95를 로그로 남긴다 (결정 0006, 0010).
//                                           --frames와 --fif-cycle이 없으면 첫 구간의 표본을 다 모은 뒤 끝난다
//   --ui / --no-ui                          ImGui 통계 패널 (기본 켬). 끄고 시작해도 F1로 켤 수 있다 (결정 0011)
//   부하 조절 (결정 0012). --load-preset을 먼저 적용하고, 개별 인자가 그 값을 덮어쓴다
//   --load-preset none|cpu|balanced|gpu     M1-6 비교 구간 (App/LoadSettings.cpp)
//   --cpu-load-ms X                         입력 샘플링 뒤, 제출 앞에서 CPU가 X ms 바쁘게 돈다
//   --objects N                             큐브 수 (기본 1)
//   --draw-mode instanced|per-object        그리기 방식 (기본 instanced)
//   --ps-iterations N                       메시 픽셀 셰이더의 픽셀당 반복 횟수 (기본 0)
//   GPU 메모리와 수명 (결정 0014, 0015)
//   --gpu-alloc default|committed|placed    D3D12MA 배치 방식 (기본 default)
//   --release-test N                        N프레임마다 그 프레임에서 GPU가 쓰는 버퍼를 만들고 제출 전에 지연 삭제 큐로 넘긴다
//   --release-test-unsafe                   위 시험에서 제출 직후 틀린 완료 값으로 회수해, 큐의 검사가 위반을 잡는지 본다 (종료 코드 2)
//   --alloc-bench N                         할당 방식별 생성·해제 비용과 메모리를 버퍼 N개로 재고 끝난다 (렌더링 루프를 돌지 않는다)
//   --alloc-bench-rounds N                  위 측정의 라운드 수 (기본 5, 워밍업 1라운드는 따로 버린다)
//   --alloc-bench-csv PATH                  위 측정 결과 CSV
//   bindless (결정 0017, 0018)
//   --bindless-capacity N                   bindless 힙의 디스크립터 수 (기본 65536)
//   --imgui-heap shared|separate            ImGui 텍스처 SRV를 bindless 힙에 둔다(기본) / ImGui 전용 힙 (비교용)
//   render graph transient (결정 0028, 0029)
//   --graph-aliasing on|off                 수명이 겹치지 않는 transient끼리 메모리를 나눈다(기본) / transient마다 따로 (비교용)
//   --graph-synthetic                       측정용 합성 그래프: M5 모양의 transient와 값싼 패스를 프레임 그래프에 더한다 (화면은 같다)
//   --graph-dot PATH                        프레임 10의 프레임 그래프를 PATH_frame.dot, 첫 로드 그래프를 PATH_load.dot으로 쓴다 (Graphviz)
//   --descriptor-bench N                    디스크립터 인덱스 할당기 비교(연산 N회)와 디스크립터 생성 비용을 재고 끝난다
//   --descriptor-bench-rounds N             위 측정의 라운드 수 (기본 5, 워밍업 1라운드는 따로 버린다)
//   --descriptor-bench-csv PATH             위 측정 결과 CSV (디바이스 측정은 PATH 이름 뒤에 _device를 붙인 파일)
//   glTF 씬 (M2-4, 결정 0019). 씬을 읽지 못하면 오류 로그를 남기고 큐브를 그린다
//   --scene PATH|sponza                     glTF 씬을 올려 큐브 대신 그린다. sponza는 실행 파일 위쪽 폴더에서
//                                           assets/external/Sponza/glTF/Sponza.gltf를 찾는다 (tools/fetch-sponza.ps1)
//   --mip-gen gpu|cpu|none                  텍스처 밉을 compute로(기본) / CPU로 / 만들지 않음
//   --texture-staging-mib N                 N MiB 원본 버퍼 둘을 번갈아 쓴다 (기본 16, 8 이상). 0이면 업로드 전체 크기의 버퍼 하나
//   --scene-load-csv PATH                   씬 로드·업로드 시간과 메모리를 PATH에 한 행 덧붙인다 (없으면 머리 행부터)
//   씬 BLAS (M6-1, 결정 0042). DXR Tier 1.1 미만이면 경고를 남기고 만들지 않는다
//   --rt-blas on|off                        씬을 올릴 때 BLAS를 만든다 / 만들지 않는다(기본). 화면은 바뀌지 않는다
//   --rt-blas-unit mesh|draw                glTF 메시마다 BLAS 하나(기본, primitive는 geometry) / primitive마다 BLAS 하나 (비교용)
//   --rt-blas-compaction on|off             compacted 크기로 복사한다(기본) / 빌드 결과 그대로 (비교용)
//   --rt-blas-temporaries committed|placed  빌드 동안만 쓰는 scratch·compaction 전 결과를 committed로(기본) / D3D12MA 블록 안에 (비교용)
//   --rt-scratch-budget-kib N               scratch 합이 N KiB를 넘지 않게 빌드를 묶는다 (묶음 사이 UAV 배리어). 0이면 모두 한 묶음(기본)
//   씬 TLAS (M6-2, 결정 0043, 0044). BLAS가 있어야 한다 (--rt-tlas on이나 --debug-view rt-geometry는 --rt-blas를 따로 주지 않으면 켠다)
//   --rt-tlas on|off                        프레임마다 프록시 트랜스폼으로 TLAS를 갱신한다 (그래프의 TlasBuild 패스) / 끔(기본). 화면은 같다
//   --rt-tlas-update auto|rebuild|refit     바뀐 것 없으면 건너뜀, 트랜스폼만 바뀌면 refit(기본) / 매 프레임 rebuild / 매 프레임 refit
//   --rt-tlas-rebuild-interval N            auto에서 refit을 N번 이어 한 뒤 rebuild (기본 32, 결정 0066. 0: 구성이 바뀔 때만)
//   --rt-skinned-blas auto|rebuild|refit    스킨드 프록시 BLAS를 포즈가 바뀐 프레임에: refit, N번 뒤 rebuild(기본, N 0) / 매번 rebuild /
//                                           늘 refit (M10-3, 결정 0074)
//   --rt-skinned-blas-interval N            auto에서 refit을 N번 이어 한 뒤 rebuild (결정 0074. 기본 0: 처음 빌드 뒤 늘 refit)
//   --rt-skinned-blas-build trace|build     스킨드 BLAS 빌드 플래그 PREFER_FAST_TRACE / PREFER_FAST_BUILD(기본)
//   --rt-tlas-instances N                   측정용: 씬 인스턴스를 N개가 될 때까지 복제해 TLAS에만 넣는다 (40 m 격자)
//   --rt-tlas-motion M                      측정용: 인스턴스마다 반지름 M m 수평 원을 120프레임에 한 바퀴 돈다 (매 프레임 트랜스폼이 바뀐다)
//   --camera N                              고정 시점 번호 (App/CameraPresets.cpp, 기본 0). 키 V로 다음 시점
//   --camera-path none|orbit|presets        프레임 번호로 정하는 카메라 경로 (App/CameraPath.h, M5-4). 벽시계를 쓰지 않는다
//                                           orbit: --camera 시점의 눈이 수평 원을 돈다. presets: --camera부터 시점 0~3을 차례로 잇는다
//   --camera-path-frames N                  orbit 한 바퀴 / presets 구간 하나의 프레임 수 (기본 240)
//   --camera-path-radius M                  orbit 반지름 m (기본 0.5)
//   --camera-path-hold F                    경로가 프레임 F에서 멈춘다 (수렴한 기준 화면용, M6-5)
//   --rt-reflection-seed-offset N           GGX 표본 난수 씨앗 = 프레임 번호 + N (기본 0, 정지 기준과 표본을 나누지 않게 하는 측정용, M6-6)
//   --camera-path-offset K                  경로의 프레임 = 프레임 번호 + K (hold와 같은 값이면 처음부터 그 시점에 멈춰 있다)
//   --scene-cubes N                         씬 위에 동적 큐브 프록시 N개 (M9-1, 결정 0050, 0051, App/SceneCubes.h). 씬과 같은 패스에서
//                                           그리고, 프레임 번호로 자기 자리를 돈다 (기본 0: 씬을 그리면 큐브 프록시가 없다)
//   --scene-cubes-frames N                  큐브가 한 바퀴 도는 프레임 수 (기본 120)
//   --scene-cubes-cut N                     N프레임마다 시작 자세로 순간이동 (cut 갱신: 오브젝트 모션 0, 기본 0 = 없음)
//   --scene-cubes-flow V                    원 대신 +x로 계속 흘러간다. 평균 V m/프레임, 큐브마다 0.25~1.75배 (M9-5, refit 누적 측정)
//   --scene-skinned N                       씬 위에 스킨드 캐릭터(Mannequiny) N개 (M10-2, 결정 0070~0073, App/SceneSkinned.h). 디퍼드
//                                           경로의 G-buffer·CSM·오브젝트 모션에서 그린다 (기본 0). tools/fetch-mannequiny.ps1이 먼저다
//   --scene-skinned-clip NAME               재생할 클립 (기본 run, bind면 바인드 포즈로 멈춤)
//   --scene-skinned-cut N                   N프레임마다 재생을 처음으로 (cut: 앞 스킨드 위치를 쓰지 않는다, 기본 0 = 없음)
//   --scene-skinned-spacing M               격자 간격 m (기본 1.2)
//   --scene-skinned-walk R                  격자 대신 반지름 R m 원 위를 돈다 (M10-3: TLAS refit, 반사 디노이즈 확인)
//   --scene-skinned-walk-speed V            걷는 속도 m/s (기본 1.5, 60 fps에서 프레임마다 2.5 cm). run 클립의 발과 맞추지 않는다
//   --scene-skinned-hold F                  캐릭터 움직임·재생이 프레임 F에서 멈춘다 (--camera-path-hold와 같이 디노이즈 기준 화면용)
//   --scene-skinned-offset K                캐릭터 움직임·재생의 프레임 = 프레임 번호 + K (hold와 같은 값이면 처음부터 멈춰 있다)
//   --scene-skinned-bind-frames N           처음 N프레임은 바인드 포즈로 선다 (스킨드 BLAS가 바인드 포즈로 빌드된 뒤 refit하는 저하 측정용)
//   --skinning gpu|cpu                      스킨드 정점을 compute 패스가 만든다(gpu, 기본) / 렌더 쪽 CPU가 만들어 복사한다(cpu, 비교용)
//   --skinned-motion skinned|rigid          스킨드 프록시의 오브젝트 모션: 앞 스킨드 위치(기본) / world 변화만(비교 캡처용)
//   --skinning-verify N                     프레임 N의 스킨드 정점을 읽어 CPU 기준과 비교해 로그에 남긴다 (0이면 끔)
//   --upload-ring-mib N                     업로드 링 용량 MiB (기본 8). --skinning cpu는 프록시마다 486 KiB를 쓰므로 많이 세우면 늘린다
//   --capture PATH                          --capture-frame번째 프레임(기본 60)의 back buffer를 PNG로 쓴다
//   --capture-frame N
//   씬 재로드 누수 확인 (M2-5, 결정 0020). --scene이 있어야 한다
//   --scene-reload N                        씬을 N번 내렸다 다시 올린다. 주기마다 GPU 메모리, bindless 힙, 지연 삭제 큐 상태를 찍고
//                                           끝에 처음 값과 비교한다. 다르면 종료 코드 2. --frames가 없으면 마지막 주기 뒤에 끝난다
//   --scene-reload-interval N               각 단계(올린 채, 내린 채)를 N프레임 그린다 (기본 30, fif + 2 이상)
//   --scene-reload-immediate                큐브 단계 없이 씬을 바로 바꾼다 (Renderer::LoadScene이 옛 씬을 놓고 새 씬을 올린다)
//   --scene-replace flush|overlap           씬을 바꿀 때 GPU를 기다려 옛 씬을 먼저 파괴한다(기본) / 옛 씬을 둔 채 새 씬을 올린다 (비교용)
//   --scene-reload-source disk|memory       다시 올릴 때 glTF를 디스크에서 다시 읽는다(기본) / 처음 읽은 CPU 씬을 들고 있다가 쓴다
//   렌더 커맨드 큐와 씬 프록시 (M3-1, 결정 0021, 0022)
//   --proxy-update dirty|snapshot           바뀐 오브젝트만 프록시로 보낸다(기본) / 프레임마다 모든 오브젝트를 보낸다 (비교용)
//   --static-objects                        큐브가 돌지 않는다 (위 비교에서 바뀌는 것이 없는 경우)
//   --command-bench N                       명령 표현 방식(아레나 클로저, std::function, std::variant)을 프레임 N개로 재고 끝난다
//   --command-bench-csv PATH                위 측정 결과 CSV
//   렌더 스레드 (M3-2, 결정 0023)
//   --render-thread / --no-render-thread    렌더 스레드를 띄운다(기본) / 단일 스레드 (M3-1 경로, 비교용)
//   --game-lead N                           게임 스레드가 렌더 스레드보다 앞설 수 있는 프레임 수 1~2 (기본 1, 정의는 RenderThread.h)
//   --lead-wait begun|finished              앞섬 대기가 렌더 스레드의 다음 BeginFrame까지 기다리나(begun, 기본) F-N 완료까지만인가
//                                           (finished, M3-2 방식). 결정 0024
//   --handoff-bench N                       스레드 경계 비용(잠금, flush 왕복)을 N회로 재고 끝난다 (CPU만, 결정 0023)
//   --handoff-bench-csv PATH                위 측정 결과 CSV
//   --thread-check-unsafe                   시험용 틀린 코드: 프레임 30에서 게임 스레드가 렌더 쪽 함수를 직접 부른다.
//                                           렌더 스레드 켬 + debug/profile에서 소유 스레드 위반 1 (종료 코드 2)
//   렌더링 기능 (M5-1, Renderer/RenderFeatures.h, 결정 0033, 0034). 씬(--scene)에만 적용된다. 큐브 장면은 언제나 M4 포워드 경로다
//   --render-path deferred|forward          디퍼드 G-buffer + PBR(기본) / M4 포워드 경로 (램버트, main과 같은 화면)
//   --gbuffer-layout oct-rg16|xyz-rgb10a2|xyz-rgba16f   G-buffer 노멀 포맷 (기본 oct-rg16, 나머지는 비교용)
//   --hdr-format rgba16f|r11g11b10f         라이팅 결과 HDR 포맷 (기본 rgba16f, r11g11b10f는 비교용)
//   --lighting-pass ps|cs                   라이팅을 풀스크린 픽셀 셰이더로(기본) / compute로 (비교용)
//   --debug-view none|base-color|normal|metallic|roughness|occlusion|depth|cascade|shadow|diffuse|specular|motion|rt-geometry|reflection
//                                           디퍼드 경로에서 G-buffer 채널이나 라이팅 항 하나를 보인다 (기본 none).
//                                           cascade(캐스케이드 색), shadow(섀도우 항)는 그림자 켬에서만
//                                           rt-geometry는 카메라 광선을 TLAS에 쏘아 맞힌 geometry 번호를 색으로 (M6-2, TLAS를 켠다)
//                                           reflection은 RT 반사 텍스처 × 반사 가중 (M6-4, --reflections rt에서만)
//   캐스케이드 섀도우 (M5-3, 결정 0038). 디퍼드 경로에만 적용된다
//   --shadows on|off                        디렉셔널 라이트 캐스케이드 섀도우 (기본 on. off는 M5-1 디퍼드 화면 그대로)
//   --csm-cascades N                        캐스케이드 수 1~4 (기본 4)
//   --shadow-map-size N                     캐스케이드 하나의 한 변 텍셀 256~8192 (기본 2048)
//   --shadow-filter 1|3x3|5x5               PCF 격자 (비교 샘플 1/9/25개, 기본 3x3)
//   --shadow-distance M                     그림자 거리 m (기본 40)
//   --csm-split-lambda L                    분할: 0 균등 .. 1 로그 (기본 0.75)
//   --csm-stabilize on|off                  텍셀 격자 스냅 (기본 on, off는 반짝임 비교용)
//   --shadow-slope-bias F                   섀도우 깊이의 기울기 비례 bias (기본 1.5, 0038 바이어스 훑기, M5-5)
//   --shadow-normal-offset F                받는 쪽 노멀 오프셋, 텍셀 월드 크기의 배수 (기본 1.5)
//   --light-direction X,Y,Z                 디퍼드 라이팅의 빛이 나아가는 방향 (기본 0.25,-1,0.35)
//   --depth-mode standard|reversed          씬 깊이 [0, 1] LESS(기본) / reversed-Z GREATER (결정 0005 비교 측정용, 그림자 켬 디퍼드만)
//   RT 섀도우 (M6-3, 결정 0045). 그림자 켬 디퍼드에만 적용된다. TLAS를 켜고, --rt-blas를 따로 주지 않으면 BLAS도 켠다.
//   TLAS가 없는 프레임(BLAS 없이 올린 씬)은 CSM으로 그린다
//   --shadow-method csm|rt                  캐스케이드 섀도우맵(기본) / inline RayQuery 섀도우 광선
//   --rt-shadow-pass mask|inline            GBuffer 뒤 RtShadows 패스가 마스크를 쓰고 라이팅이 읽음(기본) / 라이팅 안에서 바로 (비교용)
//   --rt-shadow-alpha-test on|off           알파 테스트 geometry를 후보 루프에서 텍스처 알파로 거름(기본 on) / 모두 불투명 (FORCE_OPAQUE)
//   --rt-shadow-cull none|back|front        광선에서 본 뒷면/앞면 삼각형을 무시 (기본 none: 양면이 모두 가린다)
//   --rt-shadow-cone-deg F                  태양 반각(도). 0이면 하드 섀도우(기본), 0보다 크면 픽셀·프레임마다 원뿔 표본 1개 (노이즈)
//   --rt-shadow-normal-offset F             광선 원점 노멀 오프셋, 그 거리의 화면 픽셀 크기의 배수 (기본 1)
//   RT 반사 (M6-4, 결정 0046). 디퍼드에만 적용된다. TLAS를 켜고, --rt-blas를 따로 주지 않으면 BLAS도 켠다.
//   TLAS가 없는 프레임(BLAS 없이 올린 씬)은 반사 없이 그린다. RT 섀도우와 함께 켤 수 있다
//   --reflections off|rt                    고정 앰비언트의 EnvBRDF 근사(기본) / inline RayQuery 반사 광선
//   --rt-reflection-resolution full|half    반사 텍스처 해상도 (기본 full)
//   --rt-reflection-sampling mirror|ggx     거울 방향 하나 + roughness 문턱(기본) / GGX VNDF 표본 1 spp (노이즈, M6-5 디노이즈 몫)
//   --rt-reflection-max-roughness F         이 perceptual roughness 이상은 광선 없이 앰비언트 (기본 0.5)
//   --rt-reflection-roughness-fade F        문턱 아래 이 폭에서 반사 가중이 0 → 1 (기본 0.1)
//   --rt-reflection-mip zero|cone           hit 텍스처 밉: 0 / ray cone (기본 cone)
//   --rt-reflection-hit-shadows on|off      hit 지점에서 빛 쪽 섀도우 광선 (기본 on)
//   --rt-reflection-alpha-test on|off       알파 테스트 geometry를 후보 루프에서 거름 (기본 on)
//   --rt-reflection-composite lighting|pass 라이팅 셰이더 안(기본) / 라이팅 뒤 가산 합성 패스 (비교용)
//   --rt-reflection-normal-offset F         광선 원점 노멀 오프셋, 화면 픽셀 크기의 배수 (기본 1)
//   --rt-reflection-override none|floor|all 확인용: 반사 항의 roughness·metallic을 덮어쓴다 (floor = 위를 향한 면)
//   --rt-reflection-override-roughness F    덮어쓸 roughness (기본 0.05)
//   --rt-reflection-override-metallic F     덮어쓸 metallic (기본 0)
//   --rt-denoise auto|off|temporal|full     반사 디노이즈 (M6-5, 결정 0047). auto = ggx면 full, mirror면 off (기본 auto)
//   --rt-denoise-reprojection surface|hit   history 위치: 표면 모션 / hit 거리 가상 위치 (기본 hit)
//   --rt-denoise-history pair|copy          history 수명: committed 두 장 번갈아 / 한 장 + 복사 패스 (기본 pair)
//   --rt-denoise-history-frames N           누적 최대 프레임 수, 1~64 (기본 8)
//   --rt-denoise-clamp on|off               history를 이웃 분산으로 자르기 (기본 on)
//   --rt-denoise-spatial-passes N           full의 à-trous 반복 수, 1~4 (기본 2)
//   모션 벡터와 TAA (M5-4, 결정 0039, 0040). 디퍼드 경로에만 적용된다. 디버그 보기를 켜면 TAA를 쓰지 않는다
//                                           (--debug-view motion은 TAA 패스 대신 모션 벡터를 보이고 jitter는 남긴다)
//   --motion-vectors off|depth|gbuffer      카메라 모션 벡터: 깊이 재투영 풀스크린 패스(기본) / G-buffer 패스의 네 번째 타깃(비교용)
//   --object-motion on|off                  동적 프록시(--scene-cubes)의 오브젝트 모션 벡터 (M9-1, 결정 0051). off면 카메라 모션만
//   --taa on|off                            TAA (기본 on. off는 M5-3 화면 그대로)
//   --taa-jitter 0|8|16                     Halton(2,3) jitter 길이 (기본 8, 0은 jitter 없음)
//   --taa-clamp none|clamp|clip             history를 3x3 이웃으로: 묶지 않음 / RGB min-max clamp / YCoCg variance clip(기본)
//   --taa-history-filter bilinear|catmull-rom   history 샘플 필터 (기본 catmull-rom)
//   --taa-blend F                           지금 프레임 비중 0.01~1 (기본 0.1)
//   --taa-dilate on|off                     3x3에서 가장 가까운 깊이의 모션 벡터를 쓴다 (기본 on)
//   --taa-luma-weight on|off                밝기 가중 섞기 (기본 off, 0040의 비교안, M5-5)
//   --taa-reconstruction on|off             지금 프레임 3x3 재구성 필터 (기본 off, 0040의 비교안, M5-5)
//   실행 중 바꾸기 (M5-5, 결정 0041). 통계 패널(F1)의 "Render features"에서도 바꾼다
//   --split-barriers on|off                 render graph split barrier (결정 0036, 기본 off). 화면은 같고 배리어 기록만 바뀐다
//   --feature-cycle N                       N프레임마다 기능 설정을 정해진 변형과 시작 설정 사이에서 번갈아 바꾼다 (토글 경로 확인용,
//                                           TAA 끔, TAA 상수, 그림자 끔, PCF, G-buffer 모션, HDR 포맷, 디버그 보기, split barrier, 묶음,
//                                           TLAS 켬/끔, RT 디버그 보기, TLAS 갱신 방식, 그림자 방식, RT 섀도우 inline, RT 섀도우 옵션,
//                                           RT 반사 켬/끔, 반사 해상도, 표본 방식, 합성 자리, hit 섀도우, 밉, 반사 옵션,
//                                           디노이즈 켬/끔, reprojection, history 수명, temporal/full, 디노이즈 옵션)
//   --feature-cycle-variant K               --feature-cycle이 변형 K(0~31, Main.cpp ApplyFeatureVariant) 하나만 시작 설정과 번갈아 쓴다.
//                                           --measure와 함께 쓰면 바꾼 프레임마다 새 구간이 시작되므로 같은 실행 안 A/B 측정이 된다
//                                           (구간 1, 3, 5...가 시작 설정, 2, 4, 6...이 변형)
//
// 단축키
//   1, 2, 3                                 frames-in-flight 변경
//   F1                                      통계 패널 보이기/숨기기
//   C                                       큐브 색 바꾸기 (입력 하나가 그 프레임 화면에 보이는지 확인, 로그에 지연이 남는다)
//   V                                       씬 고정 시점 바꾸기 (씬을 올렸을 때)
//   R                                       씬을 다시 올리기 (--scene이 있을 때, 옛 씬은 --scene-replace대로 놓는다)
namespace
{
    // 반사 디노이즈 인자 (M6-5, 결정 0047). ParseCommandLine의 else-if 사슬이 컴파일러 중첩 한도(C1061)에 걸려 따로 뺐다.
    // 인자를 처리했으면 true (i는 값 자리까지 나간다).
    bool ParseRtDenoiseArgument(std::wstring_view arg, bool hasValue, LPWSTR* argv, int& i, ReflectionSettings& reflections)
    {
        RtDenoiseSettings& denoise = reflections.denoise;
        if (arg == L"--rt-denoise" && hasValue)
        {
            if (!ParseRtDenoiseMode(argv[++i], denoise.mode))
                Log::Warning("--rt-denoise must be auto, off, temporal or full (index {})", i);
        }
        else if (arg == L"--rt-denoise-reprojection" && hasValue)
        {
            if (!ParseRtDenoiseReprojection(argv[++i], denoise.reprojection))
                Log::Warning("--rt-denoise-reprojection must be surface or hit (index {})", i);
        }
        else if (arg == L"--rt-denoise-history" && hasValue)
        {
            if (!ParseRtDenoiseHistory(argv[++i], denoise.history))
                Log::Warning("--rt-denoise-history must be pair or copy (index {})", i);
        }
        else if (arg == L"--rt-denoise-history-frames" && hasValue)
            denoise.maxHistoryFrames =
                std::clamp(static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10)), 1u, 64u);
        else if (arg == L"--rt-denoise-clamp" && hasValue)
        {
            const std::wstring_view value = argv[++i];
            if (value == L"on" || value == L"off")
                denoise.clamp = value == L"on";
            else
                Log::Warning("--rt-denoise-clamp must be on or off (index {})", i);
        }
        else if (arg == L"--rt-reflection-seed-offset" && hasValue)
            reflections.seedOffset = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        else if (arg == L"--rt-denoise-spatial-passes" && hasValue)
            denoise.spatialPasses =
                std::clamp(static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10)), 1u, 4u);
        else
            return false;
        return true;
    }

    // 동적 프록시 인자 (M9-1, 결정 0050, 0051). 같은 이유(C1061)로 사슬 밖에 둔다.
    bool ParseDynamicProxyArgument(std::wstring_view arg, bool hasValue, LPWSTR* argv, int& i, MainInternal::Options& options)
    {
        if (arg == L"--scene-cubes" && hasValue)
            options.sceneCubes.count = std::min(static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10)), 100000u);
        else if (arg == L"--scene-cubes-frames" && hasValue)
            options.sceneCubes.periodFrames = std::max(static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10)), 1u);
        else if (arg == L"--scene-cubes-cut" && hasValue)
            options.sceneCubes.cutFrames = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        else if (arg == L"--scene-cubes-flow" && hasValue)
            options.sceneCubes.flow = std::wcstof(argv[++i], nullptr);
        else if (arg == L"--object-motion" && hasValue)
        {
            const std::wstring_view value = argv[++i];
            if (value == L"on" || value == L"off")
                options.features.objectMotion = value == L"on";
            else
                Log::Warning("--object-motion must be on or off (index {})", i);
        }
        else
            return false;
        return true;
    }
}

namespace
{
    // 스킨드 프록시 인자 (M10-2, 결정 0070~0073). 같은 이유(C1061)로 사슬 밖에 둔다.
    bool ParseSkinnedArgument(std::wstring_view arg, bool hasValue, LPWSTR* argv, int& i, MainInternal::Options& options)
    {
        if (arg == L"--scene-skinned" && hasValue)
            options.sceneSkinned.count = std::min(static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10)), 1024u);
        else if (arg == L"--scene-skinned-clip" && hasValue)
            options.sceneSkinned.clip = Text::ToUtf8(argv[++i]);
        else if (arg == L"--scene-skinned-cut" && hasValue)
            options.sceneSkinned.cutFrames = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        else if (arg == L"--scene-skinned-spacing" && hasValue)
            options.sceneSkinned.spacing = std::max(std::wcstof(argv[++i], nullptr), 0.0f);
        else if (arg == L"--scene-skinned-walk" && hasValue)
            options.sceneSkinned.walkRadius = std::max(std::wcstof(argv[++i], nullptr), 0.0f);
        else if (arg == L"--scene-skinned-walk-speed" && hasValue)
            options.sceneSkinned.walkSpeed = std::max(std::wcstof(argv[++i], nullptr), 0.0f);
        else if (arg == L"--scene-skinned-hold" && hasValue)
            options.sceneSkinned.holdFrame = std::wcstoull(argv[++i], nullptr, 10);
        else if (arg == L"--scene-skinned-offset" && hasValue)
            options.sceneSkinned.frameOffset = std::wcstoull(argv[++i], nullptr, 10);
        else if (arg == L"--scene-skinned-bind-frames" && hasValue)
            options.sceneSkinned.bindFrames = std::wcstoull(argv[++i], nullptr, 10);
        else if (arg == L"--skinning" && hasValue)
        {
            if (!ParseSkinningMode(argv[++i], options.skinning.mode))
                Log::Warning("--skinning must be gpu or cpu (index {})", i);
        }
        else if (arg == L"--skinned-motion" && hasValue)
        {
            const std::wstring_view value = argv[++i];
            if (value == L"skinned" || value == L"rigid")
                options.skinning.skinnedMotion = value == L"skinned";
            else
                Log::Warning("--skinned-motion must be skinned or rigid (index {})", i);
        }
        else if (arg == L"--skinning-verify" && hasValue)
            options.skinning.verifyFrame = std::wcstoull(argv[++i], nullptr, 10);
        else if (arg == L"--upload-ring-mib" && hasValue)
            options.uploadRingBytes = std::clamp<uint64_t>(std::wcstoull(argv[++i], nullptr, 10), 1, 1024) * 1024ull * 1024ull;
        else
            return false;
        return true;
    }
}

namespace MainInternal
{

    Options ParseCommandLine()
    {
        Options options;
        // 개별 부하 인자는 프리셋 위에 덮어쓴다. 인자 순서와 상관없게 따로 모았다가 마지막에 합친다.
        std::optional<LoadPreset> loadPreset;
        std::optional<float> cpuLoadMs;
        std::optional<uint32_t> objects;
        std::optional<MeshDrawMode> drawMode;
        std::optional<uint32_t> pixelShaderIterations;
        int argc = 0;
        LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
        if (argv == nullptr)
        {
            return options;
        }
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring_view arg = argv[i];
            const bool hasValue = i + 1 < argc;
            if (ParseRtDenoiseArgument(arg, hasValue, argv, i, options.features.reflections)) continue;
            if (ParseDynamicProxyArgument(arg, hasValue, argv, i, options)) continue;
            if (ParseSkinnedArgument(arg, hasValue, argv, i, options)) continue;
            if (arg == L"--debug-layer") options.debugLayer = true;
            else if (arg == L"--no-debug-layer") options.debugLayer = false;
            else if (arg == L"--gpu-validation") options.gpuValidation = true;
            else if (arg == L"--no-gpu-validation") options.gpuValidation = false;
            else if (arg == L"--vsync") options.vsync = true;
            else if (arg == L"--no-vsync") options.vsync = false;
            else if (arg == L"--width" && hasValue) options.width = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--height" && hasValue) options.height = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--frames" && hasValue) options.frameLimit = std::wcstoull(argv[++i], nullptr, 10);
            else if (arg == L"--frames-in-flight" && hasValue) options.framesInFlight = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--fif-cycle" && hasValue) options.fifCycle = std::wcstoull(argv[++i], nullptr, 10);
            else if (arg == L"--measure" && hasValue) options.measurePath = argv[++i];
            else if (arg == L"--ui") options.ui = true;
            else if (arg == L"--no-ui") options.ui = false;
            else if (arg == L"--cpu-load-ms" && hasValue) cpuLoadMs = std::wcstof(argv[++i], nullptr);
            else if (arg == L"--objects" && hasValue) objects = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--ps-iterations" && hasValue) pixelShaderIterations = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--draw-mode" && hasValue)
            {
                drawMode = ParseDrawMode(argv[++i]);
                if (!drawMode) Log::Warning("--draw-mode must be instanced or per-object (index {})", i);
            }
            else if (arg == L"--gpu-alloc" && hasValue)
            {
                if (!RHI::ParseAllocationMode(argv[++i], options.allocationMode))
                    Log::Warning("--gpu-alloc must be default, committed or placed (index {})", i);
            }
            else if (arg == L"--release-test" && hasValue) options.releaseTestInterval = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--release-test-unsafe") options.releaseTestUnsafe = true;
            else if (arg == L"--alloc-bench" && hasValue)
            {
                options.allocBench.bufferCount = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
                options.runAllocBench = true;
            }
            else if (arg == L"--alloc-bench-rounds" && hasValue) options.allocBench.rounds = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--alloc-bench-csv" && hasValue) options.allocBench.csvPath = argv[++i];
            else if (arg == L"--bindless-capacity" && hasValue) options.bindlessCapacity = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--imgui-heap" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"shared") options.imguiSharedHeap = true;
                else if (value == L"separate") options.imguiSharedHeap = false;
                else Log::Warning("--imgui-heap must be shared or separate (index {})", i);
            }
            else if (arg == L"--graph-aliasing" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on") options.graphAliasing = true;
                else if (value == L"off") options.graphAliasing = false;
                else Log::Warning("--graph-aliasing must be on or off (index {})", i);
            }
            else if (arg == L"--graph-synthetic") options.graphSynthetic = true;
            else if (arg == L"--graph-dot" && hasValue) options.graphDotPath = argv[++i];
            else if (arg == L"--descriptor-bench" && hasValue)
            {
                options.descriptorBench.operations = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
                options.runDescriptorBench = true;
            }
            else if (arg == L"--descriptor-bench-rounds" && hasValue) options.descriptorBench.rounds = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--descriptor-bench-csv" && hasValue) options.descriptorBench.csvPath = argv[++i];
            else if (arg == L"--scene" && hasValue) options.scenePath = argv[++i];
            else if (arg == L"--mip-gen" && hasValue)
            {
                if (!ParseMipGeneration(argv[++i], options.sceneUpload.mips))
                    Log::Warning("--mip-gen must be gpu, cpu or none (index {})", i);
            }
            else if (arg == L"--texture-staging-mib" && hasValue)
                options.sceneUpload.stagingBufferBytes = static_cast<uint64_t>(std::wcstoull(argv[++i], nullptr, 10)) * 1024 * 1024;
            else if (arg == L"--scene-load-csv" && hasValue) options.sceneLoadCsv = argv[++i];
            else if (arg == L"--rt-blas" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on") options.sceneUpload.rayTracing.enabled = true;
                else if (value == L"off") options.sceneUpload.rayTracing.enabled = false;
                else Log::Warning("--rt-blas must be on or off (index {})", i);
                options.rtBlasGiven = true;
            }
            else if (arg == L"--rt-tlas" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on") options.features.rayTracing.tlas = true;
                else if (value == L"off") options.features.rayTracing.tlas = false;
                else Log::Warning("--rt-tlas must be on or off (index {})", i);
            }
            else if (arg == L"--rt-tlas-update" && hasValue)
            {
                if (!RayTracing::ParseTlasUpdateMode(argv[++i], options.features.rayTracing.update))
                    Log::Warning("--rt-tlas-update must be auto, rebuild or refit (index {})", i);
            }
            else if (arg == L"--rt-tlas-rebuild-interval" && hasValue)
                options.features.rayTracing.rebuildInterval = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--rt-skinned-blas" && hasValue)
            {
                if (!RayTracing::ParseDeformingBlasUpdate(argv[++i], options.features.rayTracing.skinnedBlas.update))
                    Log::Warning("--rt-skinned-blas must be auto, rebuild or refit (index {})", i);
            }
            else if (arg == L"--rt-skinned-blas-interval" && hasValue)
                options.features.rayTracing.skinnedBlas.rebuildInterval = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--rt-skinned-blas-build" && hasValue)
            {
                if (!RayTracing::ParseBlasBuildPreference(argv[++i], options.features.rayTracing.skinnedBlas.preference))
                    Log::Warning("--rt-skinned-blas-build must be trace or build (index {})", i);
            }
            else if (arg == L"--rt-tlas-instances" && hasValue)
                options.tlasTest.instances = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--rt-tlas-motion" && hasValue)
                options.tlasTest.motion = std::wcstof(argv[++i], nullptr);
            else if (arg == L"--rt-blas-unit" && hasValue)
            {
                if (!RayTracing::ParseBlasGranularity(argv[++i], options.sceneUpload.rayTracing.granularity))
                    Log::Warning("--rt-blas-unit must be mesh or draw (index {})", i);
            }
            else if (arg == L"--rt-blas-compaction" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on") options.sceneUpload.rayTracing.compaction = true;
                else if (value == L"off") options.sceneUpload.rayTracing.compaction = false;
                else Log::Warning("--rt-blas-compaction must be on or off (index {})", i);
            }
            else if (arg == L"--rt-blas-temporaries" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"committed") options.sceneUpload.rayTracing.committedTemporaries = true;
                else if (value == L"placed") options.sceneUpload.rayTracing.committedTemporaries = false;
                else Log::Warning("--rt-blas-temporaries must be committed or placed (index {})", i);
            }
            else if (arg == L"--rt-scratch-budget-kib" && hasValue)
                options.sceneUpload.rayTracing.scratchBudgetBytes = static_cast<uint64_t>(std::wcstoull(argv[++i], nullptr, 10)) * 1024;
            else if (arg == L"--camera" && hasValue) options.camera = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--camera-path" && hasValue)
            {
                if (!CameraPath::ParseMode(argv[++i], options.cameraPath.mode))
                    Log::Warning("--camera-path must be none, orbit or presets (index {})", i);
            }
            else if (arg == L"--camera-path-frames" && hasValue)
                options.cameraPath.periodFrames = std::max(static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10)), 1u);
            else if (arg == L"--camera-path-radius" && hasValue)
                options.cameraPath.orbitRadius = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 100.0f);
            else if (arg == L"--camera-path-hold" && hasValue) options.cameraPath.holdFrame = std::wcstoull(argv[++i], nullptr, 10);
            else if (arg == L"--camera-path-offset" && hasValue) options.cameraPath.frameOffset = std::wcstoull(argv[++i], nullptr, 10);
            else if (arg == L"--capture" && hasValue) options.capturePath = argv[++i];
            else if (arg == L"--capture-frame" && hasValue) options.captureFrame = std::wcstoull(argv[++i], nullptr, 10);
            else if (arg == L"--scene-reload" && hasValue) options.sceneReloads = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--scene-reload-interval" && hasValue) options.sceneReloadInterval = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--scene-reload-immediate") options.sceneReloadImmediate = true;
            else if (arg == L"--scene-replace" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"flush") options.sceneUpload.flushPreviousScene = true;
                else if (value == L"overlap") options.sceneUpload.flushPreviousScene = false;
                else Log::Warning("--scene-replace must be flush or overlap (index {})", i);
            }
            else if (arg == L"--scene-reload-source" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"disk") options.sceneReloadFromMemory = false;
                else if (value == L"memory") options.sceneReloadFromMemory = true;
                else Log::Warning("--scene-reload-source must be disk or memory (index {})", i);
            }
            else if (arg == L"--proxy-update" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"dirty") options.proxyUpdate = ProxyUpdateMode::Dirty;
                else if (value == L"snapshot") options.proxyUpdate = ProxyUpdateMode::Snapshot;
                else Log::Warning("--proxy-update must be dirty or snapshot (index {})", i);
            }
            else if (arg == L"--static-objects") options.staticObjects = true;
            else if (arg == L"--command-bench" && hasValue)
            {
                options.commandBench.frames = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
                options.runCommandBench = true;
            }
            else if (arg == L"--command-bench-csv" && hasValue) options.commandBench.csvPath = argv[++i];
            else if (arg == L"--render-thread") options.renderThread = true;
            else if (arg == L"--no-render-thread") options.renderThread = false;
            else if (arg == L"--game-lead" && hasValue) options.gameLead = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
            else if (arg == L"--lead-wait" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"begun") options.leadWait = GameLeadWait::Begun;
                else if (value == L"finished") options.leadWait = GameLeadWait::Finished;
                else Log::Warning("--lead-wait must be begun or finished (index {})", i);
            }
            else if (arg == L"--thread-check-unsafe") options.threadCheckUnsafe = true;
            else if (arg == L"--handoff-bench" && hasValue)
            {
                options.handoffBench.iterations = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
                options.runHandoffBench = true;
            }
            else if (arg == L"--handoff-bench-csv" && hasValue) options.handoffBench.csvPath = argv[++i];
            else if (arg == L"--render-path" && hasValue)
            {
                if (!ParseRenderPath(argv[++i], options.features.renderPath))
                    Log::Warning("--render-path must be deferred or forward (index {})", i);
            }
            else if (arg == L"--gbuffer-layout" && hasValue)
            {
                if (!ParseGBufferLayout(argv[++i], options.features.gbufferLayout))
                    Log::Warning("--gbuffer-layout must be oct-rg16, xyz-rgb10a2 or xyz-rgba16f (index {})", i);
            }
            else if (arg == L"--hdr-format" && hasValue)
            {
                if (!ParseHdrFormat(argv[++i], options.features.hdrFormat))
                    Log::Warning("--hdr-format must be rgba16f or r11g11b10f (index {})", i);
            }
            else if (arg == L"--lighting-pass" && hasValue)
            {
                if (!ParseLightingPassType(argv[++i], options.features.lightingPass))
                    Log::Warning("--lighting-pass must be ps or cs (index {})", i);
            }
            else if (arg == L"--debug-view" && hasValue)
            {
                if (!ParseDebugView(argv[++i], options.features.debugView))
                    Log::Warning("--debug-view must be none, base-color, normal, metallic, roughness, occlusion, depth, cascade, shadow, diffuse, "
                        "specular, motion, rt-geometry or reflection (index {})", i);
            }
            else if (arg == L"--shadows" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on" || value == L"off")
                    options.features.shadows.enabled = value == L"on";
                else
                    Log::Warning("--shadows must be on or off (index {})", i);
            }
            else if (arg == L"--csm-cascades" && hasValue)
                options.features.shadows.cascadeCount = std::clamp(static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10)), 1u, 4u);
            else if (arg == L"--shadow-map-size" && hasValue)
                options.features.shadows.mapSize = std::clamp(static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10)), 256u, 8192u);
            else if (arg == L"--shadow-filter" && hasValue)
            {
                if (!ParseShadowFilter(argv[++i], options.features.shadows.filter))
                    Log::Warning("--shadow-filter must be 1, 3x3 or 5x5 (index {})", i);
            }
            else if (arg == L"--shadow-distance" && hasValue)
                options.features.shadows.distance = std::clamp(std::wcstof(argv[++i], nullptr), 1.0f, 1000.0f);
            else if (arg == L"--csm-split-lambda" && hasValue)
                options.features.shadows.splitLambda = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 1.0f);
            else if (arg == L"--shadow-slope-bias" && hasValue)
                options.features.shadows.slopeBias = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 20.0f);
            else if (arg == L"--shadow-normal-offset" && hasValue)
                options.features.shadows.normalOffsetTexels = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 20.0f);
            else if (arg == L"--csm-stabilize" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on" || value == L"off")
                    options.features.shadows.stabilize = value == L"on";
                else
                    Log::Warning("--csm-stabilize must be on or off (index {})", i);
            }
            else if (arg == L"--shadow-method" && hasValue)
            {
                if (!ParseShadowMethod(argv[++i], options.features.shadows.method))
                    Log::Warning("--shadow-method must be csm or rt (index {})", i);
            }
            else if (arg == L"--rt-shadow-pass" && hasValue)
            {
                if (!ParseRtShadowPass(argv[++i], options.features.shadows.rt.pass))
                    Log::Warning("--rt-shadow-pass must be mask or inline (index {})", i);
            }
            else if (arg == L"--rt-shadow-alpha-test" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on" || value == L"off")
                    options.features.shadows.rt.alphaTest = value == L"on";
                else
                    Log::Warning("--rt-shadow-alpha-test must be on or off (index {})", i);
            }
            else if (arg == L"--rt-shadow-cull" && hasValue)
            {
                if (!ParseRtShadowCull(argv[++i], options.features.shadows.rt.cull))
                    Log::Warning("--rt-shadow-cull must be none, back or front (index {})", i);
            }
            else if (arg == L"--rt-shadow-cone-deg" && hasValue)
                options.features.shadows.rt.coneAngleDegrees = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 10.0f);
            else if (arg == L"--rt-shadow-normal-offset" && hasValue)
                options.features.shadows.rt.normalOffsetPixels = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 64.0f);
            else if (arg == L"--reflections" && hasValue)
            {
                if (!ParseReflectionMethod(argv[++i], options.features.reflections.method))
                    Log::Warning("--reflections must be off or rt (index {})", i);
            }
            else if (arg == L"--rt-reflection-resolution" && hasValue)
            {
                if (!ParseRtReflectionResolution(argv[++i], options.features.reflections.resolution))
                    Log::Warning("--rt-reflection-resolution must be full or half (index {})", i);
            }
            else if (arg == L"--rt-reflection-sampling" && hasValue)
            {
                if (!ParseRtReflectionSampling(argv[++i], options.features.reflections.sampling))
                    Log::Warning("--rt-reflection-sampling must be mirror or ggx (index {})", i);
            }
            else if (arg == L"--rt-reflection-max-roughness" && hasValue)
                options.features.reflections.maxRoughness = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 1.01f);
            else if (arg == L"--rt-reflection-roughness-fade" && hasValue)
                options.features.reflections.roughnessFade = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 1.0f);
            else if (arg == L"--rt-reflection-mip" && hasValue)
            {
                if (!ParseRtReflectionMip(argv[++i], options.features.reflections.mip))
                    Log::Warning("--rt-reflection-mip must be zero or cone (index {})", i);
            }
            else if (arg == L"--rt-reflection-hit-shadows" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on" || value == L"off")
                    options.features.reflections.hitShadows = value == L"on";
                else
                    Log::Warning("--rt-reflection-hit-shadows must be on or off (index {})", i);
            }
            else if (arg == L"--rt-reflection-alpha-test" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on" || value == L"off")
                    options.features.reflections.alphaTest = value == L"on";
                else
                    Log::Warning("--rt-reflection-alpha-test must be on or off (index {})", i);
            }
            else if (arg == L"--rt-reflection-composite" && hasValue)
            {
                if (!ParseRtReflectionComposite(argv[++i], options.features.reflections.composite))
                    Log::Warning("--rt-reflection-composite must be pass or lighting (index {})", i);
            }
            else if (arg == L"--rt-reflection-normal-offset" && hasValue)
                options.features.reflections.normalOffsetPixels = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 64.0f);
            else if (arg == L"--rt-reflection-override" && hasValue)
            {
                if (!ParseRtReflectionOverride(argv[++i], options.features.reflections.materialOverride))
                    Log::Warning("--rt-reflection-override must be none, floor or all (index {})", i);
            }
            else if (arg == L"--rt-reflection-override-roughness" && hasValue)
                options.features.reflections.overrideRoughness = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 1.0f);
            else if (arg == L"--rt-reflection-override-metallic" && hasValue)
                options.features.reflections.overrideMetallic = std::clamp(std::wcstof(argv[++i], nullptr), 0.0f, 1.0f);
            else if (arg == L"--depth-mode" && hasValue)
            {
                if (!ParseDepthMode(argv[++i], options.features.depthMode))
                    Log::Warning("--depth-mode must be standard or reversed (index {})", i);
            }
            else if (arg == L"--light-direction" && hasValue)
            {
                Math::Vec3 direction;
                if (swscanf_s(argv[++i], L"%f,%f,%f", &direction.x, &direction.y, &direction.z) == 3 && Math::LengthSquared(direction) > 0.0f)
                    options.lightDirection = direction;
                else
                    Log::Warning("--light-direction must be X,Y,Z (index {})", i);
            }
            else if (arg == L"--motion-vectors" && hasValue)
            {
                if (!ParseMotionVectorMode(argv[++i], options.features.motionVectors))
                    Log::Warning("--motion-vectors must be off, depth or gbuffer (index {})", i);
            }
            else if (arg == L"--taa" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on" || value == L"off")
                    options.features.taa.enabled = value == L"on";
                else
                    Log::Warning("--taa must be on or off (index {})", i);
            }
            else if (arg == L"--taa-jitter" && hasValue)
            {
                const uint32_t samples = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
                if (samples == 0 || samples == 8 || samples == 16)
                    options.features.taa.jitterSamples = samples;
                else
                    Log::Warning("--taa-jitter must be 0, 8 or 16 (index {})", i);
            }
            else if (arg == L"--taa-clamp" && hasValue)
            {
                if (!ParseTaaClamp(argv[++i], options.features.taa.clamp))
                    Log::Warning("--taa-clamp must be none, clamp or clip (index {})", i);
            }
            else if (arg == L"--taa-history-filter" && hasValue)
            {
                if (!ParseTaaHistoryFilter(argv[++i], options.features.taa.historyFilter))
                    Log::Warning("--taa-history-filter must be bilinear or catmull-rom (index {})", i);
            }
            else if (arg == L"--taa-blend" && hasValue)
                options.features.taa.blend = std::clamp(std::wcstof(argv[++i], nullptr), 0.01f, 1.0f);
            else if (arg == L"--taa-dilate" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on" || value == L"off")
                    options.features.taa.dilate = value == L"on";
                else
                    Log::Warning("--taa-dilate must be on or off (index {})", i);
            }
            else if ((arg == L"--taa-luma-weight" || arg == L"--taa-reconstruction") && hasValue)
            {
                const std::wstring_view value = argv[++i];
                bool& target = arg == L"--taa-luma-weight" ? options.features.taa.lumaWeight : options.features.taa.reconstruction;
                if (value == L"on" || value == L"off")
                    target = value == L"on";
                else
                    Log::Warning("{} must be on or off (index {})", Text::ToUtf8(arg), i);
            }
            else if (arg == L"--split-barriers" && hasValue)
            {
                const std::wstring_view value = argv[++i];
                if (value == L"on" || value == L"off")
                    options.features.splitBarriers = value == L"on";
                else
                    Log::Warning("--split-barriers must be on or off (index {})", i);
            }
            else if (arg == L"--feature-cycle" && hasValue)
                options.featureCycle = std::wcstoull(argv[++i], nullptr, 10);
            else if (arg == L"--feature-cycle-variant" && hasValue)
                options.featureCycleVariant = static_cast<int32_t>(std::wcstol(argv[++i], nullptr, 10));
            else if (arg == L"--load-preset" && hasValue)
            {
                loadPreset = ParseLoadPreset(argv[++i]);
                if (!loadPreset) Log::Warning("--load-preset must be none, cpu, balanced or gpu (index {})", i);
            }
            else Log::Warning("Unknown argument ignored (index {})", i);
        }
        ::LocalFree(argv);
        if (loadPreset) options.load = LoadPresetSettings(*loadPreset);
        if (cpuLoadMs) options.load.cpuLoadMs = std::max(*cpuLoadMs, 0.0f);
        if (objects) options.load.objects = std::max(*objects, 1u);
        if (drawMode) options.load.drawMode = *drawMode;
        if (pixelShaderIterations) options.load.pixelShaderIterations = *pixelShaderIterations;
        if (options.framesInFlight < 1 || options.framesInFlight > Renderer::kMaxFramesInFlight)
        {
            Log::Warning("--frames-in-flight {} is out of range 1~{}, using 2", options.framesInFlight, Renderer::kMaxFramesInFlight);
            options.framesInFlight = 2;
        }
        if (!options.debugLayer)
        {
            options.gpuValidation = false;
        }
        if (options.bindlessCapacity < 1024)
        {
            Log::Warning("--bindless-capacity {} is below 1024, using 1024", options.bindlessCapacity);
            options.bindlessCapacity = 1024;
        }
        if (options.releaseTestUnsafe && options.releaseTestInterval == 0)
        {
            options.releaseTestInterval = 1;
        }
        if (options.camera >= CameraPresets::Count())
        {
            Log::Warning("--camera {} is out of range 0~{}, using 0", options.camera, CameraPresets::Count() - 1);
            options.camera = 0;
        }
        // 한 단계가 fif + 1프레임보다 짧으면 앞 단계에서 놓은 것이 아직 GPU 완료를 기다리는 중에 상태를 찍게 된다.
        const uint32_t minReloadInterval = Renderer::kMaxFramesInFlight + 2;
        if (options.sceneReloads != 0 && options.sceneReloadInterval < minReloadInterval)
        {
            Log::Warning("--scene-reload-interval {} is below {}, using {}", options.sceneReloadInterval, minReloadInterval, minReloadInterval);
            options.sceneReloadInterval = minReloadInterval;
        }
        if (options.gameLead < 1 || options.gameLead > RenderThread::kMaxGameLead)
        {
            Log::Warning("--game-lead {} is out of range 1~{}, using 1", options.gameLead, RenderThread::kMaxGameLead);
            options.gameLead = 1;
        }
        if (options.sceneReloads != 0 && options.scenePath.empty())
        {
            Log::Warning("--scene-reload needs --scene, ignored");
            options.sceneReloads = 0;
        }
        if (options.features.debugView != DebugView::None && options.features.renderPath != RenderPath::Deferred)
        {
            Log::Warning("--debug-view needs --render-path deferred, ignored");
            options.features.debugView = DebugView::None;
        }
        const bool shadowView = options.features.debugView == DebugView::Cascade || options.features.debugView == DebugView::Shadow;
        if (shadowView && !options.features.shadows.enabled)
        {
            Log::Warning("--debug-view {} needs --shadows on, ignored", DebugViewName(options.features.debugView));
            options.features.debugView = DebugView::None;
        }
        // 그림자는 디퍼드 경로에만 있다. 포워드와 큐브 장면은 M4 경로 그대로다 (확인 A).
        if (options.features.renderPath != RenderPath::Deferred)
        {
            options.features.shadows.enabled = false;
        }
        if (options.features.depthMode == DepthMode::Reversed && !options.features.shadows.enabled)
        {
            Log::Warning("--depth-mode reversed needs the deferred path with --shadows on, ignored");
            options.features.depthMode = DepthMode::Standard;
        }
        // 모션 벡터와 TAA는 디퍼드 경로에만 있다 (M5-4). 디버그 보기는 채널 값을 그대로 보이므로 TAA를 쓰지 않는다 (결정 0040).
        if (options.features.renderPath != RenderPath::Deferred)
        {
            options.features.taa.enabled = false;
            options.features.motionVectors = MotionVectorMode::Off;
        }
        // --debug-view motion은 TAA 패스 대신 모션 벡터를 보이지만 jitter는 그대로 둔다 (jitter한 깊이에서도 정지 카메라의 모션이 0인지 본다).
        if (options.features.taa.enabled && options.features.debugView != DebugView::None && options.features.debugView != DebugView::Motion)
        {
            Log::Info("--debug-view {}: TAA is not used", DebugViewName(options.features.debugView));
            options.features.taa.enabled = false;
        }
        if ((options.features.taa.enabled || options.features.debugView == DebugView::Motion)
            && options.features.motionVectors == MotionVectorMode::Off)
        {
            Log::Warning("TAA and --debug-view motion need motion vectors, using --motion-vectors depth");
            options.features.motionVectors = MotionVectorMode::Depth;
        }
        // RT 디버그 보기는 TLAS를 쓰고, TLAS는 BLAS가 있어야 한다 (M6-2). --rt-blas를 직접 주지 않았으면 켠다.
        if (options.features.debugView == DebugView::RayTracingGeometry)
        {
            options.features.rayTracing.tlas = true;
        }
        // RT 섀도우도 TLAS를 읽는다 (M6-3, 결정 0045). 캐스케이드 보기는 섀도우 항 보기로 (NormalizeRenderFeatures와 같은 규칙).
        if (UsesRayTracedShadows(options.features))
        {
            if (!options.features.rayTracing.tlas)
            {
                Log::Info("--shadow-method rt needs the TLAS, using --rt-tlas on");
            }
            options.features.rayTracing.tlas = true;
            if (options.features.debugView == DebugView::Cascade)
            {
                options.features.debugView = DebugView::Shadow;
            }
        }
        // RT 반사도 TLAS를 읽는다 (M6-4, 결정 0046). 반사 보기는 RT 반사가 있을 때만 (NormalizeRenderFeatures와 같은 규칙).
        if (UsesRayTracedReflections(options.features))
        {
            if (!options.features.rayTracing.tlas)
            {
                Log::Info("--reflections rt needs the TLAS, using --rt-tlas on");
            }
            options.features.rayTracing.tlas = true;
        }
        else if (options.features.debugView == DebugView::Reflection)
        {
            Log::Warning("--debug-view reflection needs --reflections rt on the deferred path, ignored");
            options.features.debugView = DebugView::None;
        }
        if (options.features.rayTracing.tlas && !options.rtBlasGiven && !options.sceneUpload.rayTracing.enabled)
        {
            Log::Info("--rt-tlas needs scene BLAS, using --rt-blas on");
            options.sceneUpload.rayTracing.enabled = true;
        }
        return options;
    }
}
