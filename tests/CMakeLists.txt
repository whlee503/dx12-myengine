# 수학 라이브러리 단위 테스트. DirectXMath(Windows SDK에 포함)와 대조한다.
# 실행: ctest --test-dir build/<preset> --output-on-failure
# 허용 오차와 근거: docs/decisions/0005-math-conventions.md

add_executable(myengine_math_tests
    CameraTests.cpp
    MathTestUtil.h
    QuatTests.cpp
    TestMain.cpp
    TransformTests.cpp
    VectorMatrixTests.cpp
)

target_link_libraries(myengine_math_tests PRIVATE
    myengine_math
    doctest::doctest
)

myengine_set_target_options(myengine_math_tests)

# 테스트 케이스마다 CTest 테스트 하나로 등록한다. 빌드 직후 실행 파일을 --list-test-cases로 돌려 목록을 얻는다.
doctest_discover_tests(myengine_math_tests
    TEST_PREFIX "math."
)

# glTF 로더 테스트 (src/Asset). 수제 glTF를 메모리에서 읽으므로 외부 파일 없이 돈다.
# Sponza 테스트는 assets/external/Sponza가 있을 때만 확인하고, 없으면 건너뛴다.
# M10-1(결정 0068, 0069): 스킨·애니메이션 로딩과 CPU 포즈 샘플링·스키닝(src/Anim). Mannequiny 검사는
# assets/external/Mannequiny가 있을 때만 돈다 (tools/fetch-mannequiny.ps1).
add_executable(myengine_asset_tests
    AnimBlendTests.cpp
    AnimSkinningTests.cpp
    AssetCoordinateTests.cpp
    AssetGltfLoaderTests.cpp
    AssetMipGenTests.cpp
    TestMain.cpp
)

target_link_libraries(myengine_asset_tests PRIVATE
    myengine_asset
    myengine_anim
    doctest::doctest
)

target_compile_definitions(myengine_asset_tests PRIVATE MYENGINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

myengine_set_target_options(myengine_asset_tests)

doctest_discover_tests(myengine_asset_tests
    TEST_PREFIX "asset."
)

# 렌더 커맨드 큐, 씬 프록시 표, 게임 → 렌더 스레드 묶음 넘기기 테스트 (M3-1, M3-2, 결정 0021, 0022, 0023).
# D3D12를 쓰지 않는 파일만 같이 컴파일한다.
add_executable(myengine_render_tests
    CascadeShadowsTests.cpp
    DenoiseTests.cpp
    GBufferEncodingTests.cpp
    RayTracingPlanTests.cpp
    RenderCommandQueueTests.cpp
    RenderFeaturesTests.cpp
    RenderThreadTests.cpp
    SceneProxyTests.cpp
    TemporalTests.cpp
    TestMain.cpp
    "${PROJECT_SOURCE_DIR}/src/App/CameraPath.cpp"
    "${PROJECT_SOURCE_DIR}/src/App/CameraPath.h"
    "${PROJECT_SOURCE_DIR}/src/App/CameraPresets.cpp"
    "${PROJECT_SOURCE_DIR}/src/App/CameraPresets.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/CascadeShadows.cpp"
    "${PROJECT_SOURCE_DIR}/src/Renderer/CascadeShadows.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/CommandHandoff.cpp"
    "${PROJECT_SOURCE_DIR}/src/Renderer/CommandHandoff.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/DenoiseMath.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/RayTracingPlan.cpp"
    "${PROJECT_SOURCE_DIR}/src/Renderer/RayTracingPlan.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/RenderCommandQueue.cpp"
    "${PROJECT_SOURCE_DIR}/src/Renderer/RenderCommandQueue.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/RenderFeatures.cpp"
    "${PROJECT_SOURCE_DIR}/src/Renderer/RenderFeatures.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/SceneProxy.cpp"
    "${PROJECT_SOURCE_DIR}/src/Renderer/SceneProxy.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/TemporalMath.h"
)

target_include_directories(myengine_render_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")

target_link_libraries(myengine_render_tests PRIVATE
    myengine_math
    doctest::doctest
    user32
)

myengine_set_target_options(myengine_render_tests)

doctest_discover_tests(myengine_render_tests
    TEST_PREFIX "render."
)

# render graph 테스트 (M4-1~M4-3, 결정 0026, 0027, 0028). 선언, 의존 간선, culling, 수명, 오류, dot 출력, 배리어,
# transient 배치·aliasing·캐시(가짜 백엔드), split barrier 옵션(M5-2, 결정 0036), 가속 구조 접근(M6-2, 결정 0044). GPU 없이 돈다.
add_executable(myengine_rendergraph_tests
    RenderGraphAccelerationTests.cpp
    RenderGraphSplitTests.cpp
    RenderGraphTests.cpp
    RenderGraphTransientTests.cpp
    TestMain.cpp
)

target_link_libraries(myengine_rendergraph_tests PRIVATE
    myengine_rendergraph
    doctest::doctest
)

myengine_set_target_options(myengine_rendergraph_tests)

doctest_discover_tests(myengine_rendergraph_tests
    TEST_PREFIX "rendergraph."
)

# --measure의 GPU 구간 기록 (M5-2, 결정 0035). FrameMeasurement와 그것이 쓰는 파일만 같이 컴파일한다. GPU 없이 돈다.
add_executable(myengine_measurement_tests
    FrameMeasurementTests.cpp
    TestMain.cpp
    "${PROJECT_SOURCE_DIR}/src/App/FrameMeasurement.cpp"
    "${PROJECT_SOURCE_DIR}/src/App/LoadSettings.cpp"
    "${PROJECT_SOURCE_DIR}/src/Core/Log.cpp"
    "${PROJECT_SOURCE_DIR}/src/Core/Text.cpp"
)

target_include_directories(myengine_measurement_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")

target_link_libraries(myengine_measurement_tests PRIVATE
    myengine_math
    Microsoft::DirectX-Headers
    doctest::doctest
)

myengine_set_target_options(myengine_measurement_tests)

doctest_discover_tests(myengine_measurement_tests
    TEST_PREFIX "measurement."
)

# 게임 루프 테스트 (M9-2, 결정 0053, 0054): 입력 상태, 스텝 입력 나누기, 고정 스텝 누적기, 입력 기록 왕복, 기록·재생 결정론,
# 보간된 world와 씬 프록시 표의 앞 행렬. M9-3(결정 0055~0057): 터널링·모서리 끼임 재현, move-and-slide, 접지, 점프, 카메라 팔.
# M9-4(결정 0059~0061): 상태 머신, 아이템, 시간 초과, 낙하 실패, 재시작, 규칙 경로의 기록·재생. M10-4(결정 0077): 애니메이션 상태 머신.
# 창과 GPU 없이 돈다.
add_executable(myengine_game_tests
    CharacterAnimTests.cpp
    CharacterTests.cpp
    GameLoopTests.cpp
    GameRulesTests.cpp
    InputStateTests.cpp
    LevelTests.cpp
    TestMain.cpp
    "${PROJECT_SOURCE_DIR}/src/Game/Character.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/Character.h"
    "${PROJECT_SOURCE_DIR}/src/Game/CharacterAnim.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/CharacterAnim.h"
    "${PROJECT_SOURCE_DIR}/src/Game/Collision.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/Collision.h"
    "${PROJECT_SOURCE_DIR}/src/Game/FixedStepClock.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/FixedStepClock.h"
    "${PROJECT_SOURCE_DIR}/src/Game/GameLoop.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/GameLoop.h"
    "${PROJECT_SOURCE_DIR}/src/Game/GameWorld.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/GameWorld.h"
    "${PROJECT_SOURCE_DIR}/src/Game/GreyboxLevel.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/Level.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/Level.h"
    "${PROJECT_SOURCE_DIR}/src/Game/InputRecord.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/InputRecord.h"
    "${PROJECT_SOURCE_DIR}/src/Game/ItemVisual.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/ItemVisual.h"
    "${PROJECT_SOURCE_DIR}/src/Game/Route.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/Route.h"
    "${PROJECT_SOURCE_DIR}/src/Game/SponzaLevel.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/TickInput.cpp"
    "${PROJECT_SOURCE_DIR}/src/Game/TickInput.h"
    "${PROJECT_SOURCE_DIR}/src/Platform/Input.cpp"
    "${PROJECT_SOURCE_DIR}/src/Platform/Input.h"
    "${PROJECT_SOURCE_DIR}/src/Renderer/SceneProxy.cpp"
    "${PROJECT_SOURCE_DIR}/src/Renderer/SceneProxy.h"
)

target_include_directories(myengine_game_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")

target_link_libraries(myengine_game_tests PRIVATE
    myengine_math
    doctest::doctest
    user32
)

myengine_set_target_options(myengine_game_tests)

doctest_discover_tests(myengine_game_tests
    TEST_PREFIX "game."
)

# GPU compute 스키닝 대 CPU 기준 구현 (M10-2, 결정 0070). 렌더러의 SkinningPass와 bin/shaders/Skinning.CSSkin.cso로 dispatch한다.
# 하드웨어 어댑터(없으면 WARP)가 없으면 건너뛴다. Mannequiny 검사는 tools/fetch-mannequiny.ps1이 받은 에셋이 없으면 건너뛴다.
add_executable(myengine_skinning_gpu_tests
    SkinningGpuTests.cpp
    TestMain.cpp
)

target_link_libraries(myengine_skinning_gpu_tests PRIVATE
    myengine_renderer
    doctest::doctest
)

target_compile_definitions(myengine_skinning_gpu_tests PRIVATE MYENGINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

myengine_set_target_options(myengine_skinning_gpu_tests)
myengine_deploy_agility_sdk(myengine_skinning_gpu_tests)

doctest_discover_tests(myengine_skinning_gpu_tests
    TEST_PREFIX "skinning."
)

# GPU가 필요한 측정과 검사 (M5-2): GpuTimer 구간 하나의 비용과 분해능(결정 0035), split barrier를 debug layer 아래에서 제출(결정 0036).
# CTest에는 등록하지 않는다. 실행: build\<프리셋>\bin\myengine_gpu_bench.exe [--frames N] | --split-check
add_executable(myengine_gpu_bench
    GpuBench.cpp
    "${PROJECT_SOURCE_DIR}/src/Core/Log.cpp"
    "${PROJECT_SOURCE_DIR}/src/RHI/GpuTimer.cpp"
    "${PROJECT_SOURCE_DIR}/src/RHI/RHICommon.cpp"
)

target_include_directories(myengine_gpu_bench PRIVATE "${PROJECT_SOURCE_DIR}/src")

target_link_libraries(myengine_gpu_bench PRIVATE
    myengine_rendergraph
    Microsoft::DirectX-Headers
    Microsoft::DirectX-Guids
    d3d12
    dxgi
    dxguid
)

myengine_set_target_options(myengine_gpu_bench)
myengine_deploy_agility_sdk(myengine_gpu_bench)
