# render graph 라이브러리 (M4-1). 렌더러가 프레임 패스를 그래프로 기록한다 (M4-2).
add_subdirectory(RenderGraph)

# 렌더러 라이브러리 (M9-2, 결정 0052): Core, Platform, RHI, Renderer와 셰이더. 측정·데모 실행 파일 myengine(App/)과
# 게임 실행 파일 myengine_game(Game/)이 같이 쓴다. 실행 파일만 하는 일(Agility SDK 런타임 복사, PIX DLL 복사)은
# myengine_configure_executable이 실행 파일마다 붙인다.
add_library(myengine_renderer STATIC
    Core/Clock.h
    Core/Log.cpp
    Core/Log.h
    Core/Paths.cpp
    Core/Paths.h
    Core/Profiler.h
    Core/Text.cpp
    Core/Text.h
    Core/ThreadCheck.cpp
    Core/ThreadCheck.h
    Platform/Input.cpp
    Platform/Input.h
    Platform/Window.cpp
    Platform/Window.h
    RHI/AgilitySDK.cpp
    RHI/AgilitySDK.h
    RHI/CommandContext.cpp
    RHI/CommandContext.h
    RHI/CommandQueue.cpp
    RHI/CommandQueue.h
    RHI/DebugLayer.cpp
    RHI/DebugLayer.h
    RHI/DeferredRelease.cpp
    RHI/DeferredRelease.h
    RHI/DescriptorHeap.cpp
    RHI/DescriptorHeap.h
    RHI/DescriptorIndexAllocator.cpp
    RHI/DescriptorIndexAllocator.h
    RHI/Device.cpp
    RHI/Device.h
    RHI/GpuAllocator.cpp
    RHI/GpuAllocator.h
    RHI/GpuTimer.cpp
    RHI/GpuTimer.h
    RHI/PixEvents.h
    RHI/RHICommon.cpp
    RHI/RHICommon.h
    RHI/Resources.cpp
    RHI/Resources.h
    RHI/SwapChain.cpp
    RHI/SwapChain.h
    RHI/UploadRing.cpp
    RHI/UploadRing.h
    Renderer/CascadeShadows.cpp
    Renderer/CascadeShadows.h
    Renderer/CommandHandoff.cpp
    Renderer/CommandHandoff.h
    Renderer/DeferredMeshPipelines.cpp
    Renderer/DeferredSkinnedPipelines.cpp
    Renderer/DeferredPasses.cpp
    Renderer/DeferredPasses.h
    Renderer/DeferredPassesInternal.h
    Renderer/DenoiseMath.h
    Renderer/DenoisePasses.cpp
    Renderer/DenoisePasses.h
    Renderer/FrameTiming.h
    Renderer/GBufferEncoding.h
    Renderer/GpuScene.cpp
    Renderer/GpuScene.h
    Renderer/ImGuiPass.cpp
    Renderer/ImGuiPass.h
    Renderer/Mesh.cpp
    Renderer/Mesh.h
    Renderer/MeshPass.cpp
    Renderer/MeshPass.h
    Renderer/MipGenPass.cpp
    Renderer/MipGenPass.h
    Renderer/DynamicRayTracingGeometry.cpp
    Renderer/DynamicRayTracingGeometry.h
    Renderer/RayTracingGeometry.cpp
    Renderer/RayTracingGeometry.h
    Renderer/RayTracingPasses.cpp
    Renderer/RayTracingPasses.h
    Renderer/RayTracingPlan.cpp
    Renderer/RayTracingPlan.h
    Renderer/RayTracingScene.cpp
    Renderer/RayTracingScene.h
    Renderer/RenderCommandQueue.cpp
    Renderer/RenderCommandQueue.h
    Renderer/RenderCommands.cpp
    Renderer/RenderCommands.h
    Renderer/RenderFeatures.cpp
    Renderer/RenderFeatures.h
    Renderer/RenderThread.cpp
    Renderer/RenderThread.h
    Renderer/Renderer.cpp
    Renderer/Renderer.h
    Renderer/RendererDeferred.cpp
    Renderer/RendererDiagnostics.cpp
    Renderer/RendererFrame.cpp
    Renderer/RendererFrameBegin.cpp
    Renderer/RendererFrameGraph.cpp
    Renderer/RendererInternal.h
    Renderer/RendererPassConstants.cpp
    Renderer/RendererRayTracing.cpp
    Renderer/RendererScene.cpp
    Renderer/RendererSettings.cpp
    Renderer/RendererStats.cpp
    Renderer/SceneProxy.cpp
    Renderer/SceneProxy.h
    Renderer/SceneView.h
    Renderer/GpuSkinning.cpp
    Renderer/GpuSkinning.h
    Renderer/SkinningPass.cpp
    Renderer/SkinningPass.h
    Renderer/SkinnedBlas.cpp
    Renderer/SkinnedBlas.h
    Renderer/StagingUploader.cpp
    Renderer/StagingUploader.h
    Renderer/SyntheticGraph.cpp
    Renderer/SyntheticGraph.h
    Renderer/TemporalMath.h
    Renderer/TemporalPasses.cpp
    Renderer/TemporalPasses.h
    Renderer/TransientBackend.cpp
    Renderer/TransientBackend.h
    Renderer/UiDrawSnapshot.cpp
    Renderer/UiDrawSnapshot.h
)

target_include_directories(myengine_renderer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(myengine_renderer PUBLIC
    Microsoft::DirectX-Headers
    Microsoft::DirectX-Guids
    imgui::imgui
    D3D12MA::D3D12MA
    myengine_anim
    myengine_asset
    myengine_math
    myengine_rendergraph
    d3d12
    dxgi
    dxguid
    shell32
    version
)

myengine_set_target_options(myengine_renderer)
# PIX 마커와 Tracy 계측 매크로는 헤더(RHI/PixEvents.h, Core/Profiler.h)에 있으므로 라이브러리와 실행 파일이 같은 정의를 봐야 한다.
if(MYENGINE_PIX)
    target_link_libraries(myengine_renderer PUBLIC WinPixEventRuntime::WinPixEventRuntime)
    target_compile_definitions(myengine_renderer PUBLIC MYENGINE_PIX=1 USE_PIX)
endif()
if(MYENGINE_TRACY)
    target_link_libraries(myengine_renderer PUBLIC Tracy::TracyClient)
    target_compile_definitions(myengine_renderer PUBLIC MYENGINE_TRACY=1)
endif()

# 렌더러 라이브러리를 쓰는 실행 파일 공통: 컴파일 옵션, Agility SDK 런타임(D3D12/)과 PIX DLL 복사, 디버거 작업 디렉터리.
# 디버거 작업 디렉터리 = 실행 파일 폴더 (build/<preset>/bin). Visual Studio 폴더 열기(launch.vs.json의
# ${debugInfo.defaultWorkingDirectory})와 VS 생성기 모두 이 속성을 읽는다. 코드는 작업 디렉터리에 기대지 않고
# 실행 파일 위치(Core/Paths.h)를 기준으로 경로를 만든다.
function(myengine_configure_executable target)
    target_link_libraries(${target} PRIVATE myengine_renderer)
    myengine_set_target_options(${target})
    myengine_deploy_agility_sdk(${target})
    myengine_use_pix_events(${target})
    myengine_use_tracy(${target})
    set_target_properties(${target} PROPERTIES
        VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:${target}>"
    )
endfunction()

# 측정·데모 실행 파일 (M0~M9-1의 myengine, 인자 그대로).
add_executable(myengine WIN32
    App/AllocBenchmark.cpp
    App/AllocBenchmark.h
    App/CameraPath.cpp
    App/CameraPath.h
    App/CameraPresets.cpp
    App/CameraPresets.h
    App/CommandBenchmark.cpp
    App/CommandBenchmark.h
    App/DebugUi.cpp
    App/DebugUi.h
    App/DemoScene.cpp
    App/DemoScene.h
    App/DescriptorBenchmark.cpp
    App/DescriptorBenchmark.h
    App/FrameMeasurement.cpp
    App/FrameMeasurement.h
    App/LoadSettings.cpp
    App/LoadSettings.h
    App/Main.cpp
    App/MainFeatureCycle.cpp
    App/MainInternal.h
    App/MainLog.cpp
    App/MainOptions.cpp
    App/MainReloadCheck.cpp
    App/MainScene.cpp
    App/Percentiles.h
    App/SceneCubes.cpp
    App/SceneCubes.h
    App/SceneSkinned.cpp
    App/SceneSkinned.h
    App/StatsPanel.cpp
    App/StatsPanel.h
)
myengine_configure_executable(myengine)

# 게임 실행 파일 (M9-2, 결정 0052, 0053, 0054). 게임 코드는 Game/에 있고 App/의 측정·벤치 코드를 쓰지 않는다.
# --measure(M9-6)는 myengine과 같은 FrameMeasurement를 쓴다 (App/의 측정 코드 하나만 가져온다).
add_executable(myengine_game WIN32
    App/FrameMeasurement.cpp
    App/FrameMeasurement.h
    App/LoadSettings.cpp
    App/LoadSettings.h
    App/Percentiles.h
    Game/AnimBench.cpp
    Game/AnimBench.h
    Game/AutoInput.cpp
    Game/AutoInput.h
    Game/Character.cpp
    Game/CharacterAnim.cpp
    Game/CharacterAnim.h
    Game/CharacterAnimator.cpp
    Game/CharacterAnimator.h
    Game/CharacterBench.cpp
    Game/CharacterBench.h
    Game/Character.h
    Game/Collision.cpp
    Game/Collision.h
    Game/FixedStepClock.cpp
    Game/FixedStepClock.h
    Game/GameHud.cpp
    Game/GameHud.h
    Game/GameLoop.cpp
    Game/GameLoop.h
    Game/GameLoopBench.cpp
    Game/GameLoopBench.h
    Game/GameMain.cpp
    Game/GameOptions.cpp
    Game/GameOptions.h
    Game/GameScene.cpp
    Game/GameScene.h
    Game/GameWorld.cpp
    Game/GameWorld.h
    Game/GreyboxLevel.cpp
    Game/Level.cpp
    Game/Level.h
    Game/InputRecord.cpp
    Game/InputRecord.h
    Game/ItemVisual.cpp
    Game/ItemVisual.h
    Game/LatencyProbe.cpp
    Game/LatencyProbe.h
    Game/Route.cpp
    Game/Route.h
    Game/SponzaLevel.cpp
    Game/TickInput.cpp
    Game/TickInput.h
)
myengine_configure_executable(myengine_game)

# 셰이더 (빌드할 때 dxc로 컴파일, bin/shaders/*.cso). 규칙: cmake/Shaders.cmake
set(MYENGINE_MESH_SHADER_SOURCES
    "${PROJECT_SOURCE_DIR}/shaders/BrdfCommon.hlsli"
    "${PROJECT_SOURCE_DIR}/shaders/DeferredLighting.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/GBuffer.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/GBufferCommon.hlsli"
    "${PROJECT_SOURCE_DIR}/shaders/MaterialCommon.hlsli"
    "${PROJECT_SOURCE_DIR}/shaders/Mesh.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/MeshCommon.hlsli"
    "${PROJECT_SOURCE_DIR}/shaders/MeshDeferred.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/MipGen.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/MotionCommon.hlsli"
    "${PROJECT_SOURCE_DIR}/shaders/RayTracingCommon.hlsli"
    "${PROJECT_SOURCE_DIR}/shaders/RayTracingDebug.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/RayTracingReflections.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/ReflectionDenoise.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/RtReflectionCommon.hlsli"
    "${PROJECT_SOURCE_DIR}/shaders/Scene.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/SceneCommon.hlsli"
    "${PROJECT_SOURCE_DIR}/shaders/ShadowDepth.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/SkinnedMesh.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/Skinning.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/Synthetic.hlsl"
    "${PROJECT_SOURCE_DIR}/shaders/TemporalAA.hlsl"
)
myengine_add_shader(myengine_renderer SOURCE shaders/Mesh.hlsl ENTRY VSMain PROFILE vs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/Mesh.hlsl ENTRY PSMain PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/Scene.hlsl ENTRY VSMain PROFILE vs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/Scene.hlsl ENTRY PSOpaque PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/Scene.hlsl ENTRY PSMasked PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/MipGen.hlsl ENTRY CSMain PROFILE cs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/Synthetic.hlsl ENTRY CSMain PROFILE cs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/Skinning.hlsl ENTRY CSSkin PROFILE cs_6_6)
# 디퍼드 경로 (M5-1, 결정 0033, 0034). G-buffer PS는 노멀 인코딩마다 진입점이 따로다.
myengine_add_shader(myengine_renderer SOURCE shaders/GBuffer.hlsl ENTRY VSMain PROFILE vs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/GBuffer.hlsl ENTRY VSMainMotion PROFILE vs_6_6)
foreach(encoding Oct XyzUnorm XyzFloat)
    myengine_add_shader(myengine_renderer SOURCE shaders/GBuffer.hlsl ENTRY PSOpaque${encoding} PROFILE ps_6_6)
    myengine_add_shader(myengine_renderer SOURCE shaders/GBuffer.hlsl ENTRY PSMasked${encoding} PROFILE ps_6_6)
    myengine_add_shader(myengine_renderer SOURCE shaders/GBuffer.hlsl ENTRY PSOpaque${encoding}Motion PROFILE ps_6_6)
    myengine_add_shader(myengine_renderer SOURCE shaders/GBuffer.hlsl ENTRY PSMasked${encoding}Motion PROFILE ps_6_6)
endforeach()
myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY VSFullscreen PROFILE vs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY PSLighting PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY CSLighting PROFILE cs_6_6)
# 캐스케이드 섀도우 (M5-3): PCF 격자 크기마다 진입점이 따로다 (그림자 끔 진입점 PSLighting/CSLighting은 M5-1 그대로).
foreach(filter 1 3 5)
    myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY PSLightingShadow${filter} PROFILE ps_6_6)
    myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY CSLightingShadow${filter} PROFILE cs_6_6)
endforeach()
# RT 섀도우 (M6-3, 결정 0045): 마스크를 읽는 라이팅, 라이팅 안에서 광선을 쏘는 비교안, 마스크 패스 (inline RayQuery)
foreach(source Mask Ray)
    myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY PSLightingShadow${source} PROFILE ps_6_6)
    myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY CSLightingShadow${source} PROFILE cs_6_6)
endforeach()
myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY CSRtShadowMask PROFILE cs_6_6)
# RT 반사의 라이팅 안 합성 (M6-4, 결정 0046 비교안): 위 라이팅 진입점마다 Reflect 판
foreach(source "" Shadow1 Shadow3 Shadow5 ShadowMask ShadowRay)
    myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY PSLighting${source}Reflect PROFILE ps_6_6)
    myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY CSLighting${source}Reflect PROFILE cs_6_6)
endforeach()
myengine_add_shader(myengine_renderer SOURCE shaders/ShadowDepth.hlsl ENTRY VSShadow PROFILE vs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/ShadowDepth.hlsl ENTRY PSShadowMasked PROFILE ps_6_6)
# 동적 메시 프록시(큐브)를 디퍼드 경로의 씬 패스 안에서 (M9-1, 결정 0050, 0051)
foreach(entry VSGBuffer VSGBufferMotion VSShadow VSObjectMotion)
    myengine_add_shader(myengine_renderer SOURCE shaders/MeshDeferred.hlsl ENTRY ${entry} PROFILE vs_6_6)
endforeach()
foreach(encoding Oct XyzUnorm XyzFloat)
    myengine_add_shader(myengine_renderer SOURCE shaders/MeshDeferred.hlsl ENTRY PSGBuffer${encoding} PROFILE ps_6_6)
    myengine_add_shader(myengine_renderer SOURCE shaders/MeshDeferred.hlsl ENTRY PSGBuffer${encoding}Motion PROFILE ps_6_6)
endforeach()
myengine_add_shader(myengine_renderer SOURCE shaders/MeshDeferred.hlsl ENTRY PSObjectMotion PROFILE ps_6_6)
# 스킨드 프록시 (M10-2, 결정 0072, 0073). 픽셀 셰이더는 GBuffer.PS*와 MeshDeferred.PSObjectMotion을 같이 쓴다.
foreach(entry VSGBuffer VSGBufferMotion VSObjectMotion)
    myengine_add_shader(myengine_renderer SOURCE shaders/SkinnedMesh.hlsl ENTRY ${entry} PROFILE vs_6_6)
endforeach()
myengine_add_shader(myengine_renderer SOURCE shaders/DeferredLighting.hlsl ENTRY PSTonemap PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/TemporalAA.hlsl ENTRY PSMotionVectors PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/TemporalAA.hlsl ENTRY PSTemporalAA PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/TemporalAA.hlsl ENTRY PSMotionView PROFILE ps_6_6)
# inline RayQuery (SM 6.5 이상, M6-2)
myengine_add_shader(myengine_renderer SOURCE shaders/RayTracingDebug.hlsl ENTRY PSRtGeometry PROFILE ps_6_6)
# RT 반사 (M6-4, 결정 0046): 반사 패스, 라이팅 뒤 합성, 반사 보기
myengine_add_shader(myengine_renderer SOURCE shaders/RayTracingReflections.hlsl ENTRY CSRtReflections PROFILE cs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/RayTracingReflections.hlsl ENTRY PSReflectionComposite PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/RayTracingReflections.hlsl ENTRY PSReflectionView PROFILE ps_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/ReflectionDenoise.hlsl ENTRY CSReflectionTemporal PROFILE cs_6_6)
myengine_add_shader(myengine_renderer SOURCE shaders/ReflectionDenoise.hlsl ENTRY CSReflectionSpatial PROFILE cs_6_6)
# IDE에서 셰이더 파일이 보이게 한다 (컴파일은 위 명령이 한다).
target_sources(myengine_renderer_shaders PRIVATE ${MYENGINE_MESH_SHADER_SOURCES})
