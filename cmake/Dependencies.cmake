# 외부 라이브러리는 모두 FetchContent로 가져온다.
# 근거: docs/decisions/0001-build-system-and-dependencies.md
#
# 버전을 올릴 때는 버전 문자열과 SHA256을 함께 바꾼다.

include(FetchContent)

# Agility SDK와 DirectX-Headers는 같은 버전으로 맞춘다.
# 헤더의 D3D12_SDK_VERSION이 실행 파일이 export하는 D3D12SDKVersion이 되고,
# 그 값이 옆에 복사한 D3D12Core.dll의 버전과 일치해야 런타임이 로드된다.
set(MYENGINE_AGILITY_SDK_VERSION "1.620.2")
set(MYENGINE_AGILITY_SDK_SHA256 "70489669c2bbeaf318b62d72b0ac3e753d521387bfc848c9763791c4e920bfcc")
set(MYENGINE_DIRECTX_HEADERS_SHA256 "2b916ef1be5db35313f56d60499274fed39db37b54a1f0befa8aa49041c14855")

# --- DirectX-Headers ---------------------------------------------------------
# d3d12.h, d3dx12.h 최신판. Windows SDK의 d3d12.h 대신 이것을 쓴다.
set(DXHEADERS_BUILD_TEST OFF CACHE BOOL "" FORCE)
set(DXHEADERS_BUILD_GOOGLE_TEST OFF CACHE BOOL "" FORCE)
set(DXHEADERS_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    DirectX-Headers
    URL https://github.com/microsoft/DirectX-Headers/archive/refs/tags/v${MYENGINE_AGILITY_SDK_VERSION}.tar.gz
    URL_HASH SHA256=${MYENGINE_DIRECTX_HEADERS_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    EXCLUDE_FROM_ALL
)

# --- Agility SDK (NuGet: Microsoft.Direct3D.D3D12) ---------------------------
# .nupkg는 zip이므로 확장자를 바꿔 받아 FetchContent가 압축을 풀게 한다.
# CMakeLists.txt가 없는 패키지라 FetchContent_MakeAvailable은 받기만 한다.
FetchContent_Declare(
    AgilitySDK
    URL https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.d3d12/${MYENGINE_AGILITY_SDK_VERSION}/microsoft.direct3d.d3d12.${MYENGINE_AGILITY_SDK_VERSION}.nupkg
    URL_HASH SHA256=${MYENGINE_AGILITY_SDK_SHA256}
    DOWNLOAD_NAME microsoft.direct3d.d3d12.${MYENGINE_AGILITY_SDK_VERSION}.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(DirectX-Headers AgilitySDK)

set(MYENGINE_AGILITY_SDK_BIN_DIR "${agilitysdk_SOURCE_DIR}/build/native/bin/x64")
foreach(dll D3D12Core.dll d3d12SDKLayers.dll)
    if(NOT EXISTS "${MYENGINE_AGILITY_SDK_BIN_DIR}/${dll}")
        message(FATAL_ERROR "Agility SDK 패키지에 ${dll}이 없다: ${MYENGINE_AGILITY_SDK_BIN_DIR}")
    endif()
endforeach()

# 실행 파일 옆 D3D12/ 폴더에 Agility SDK 런타임을 복사한다.
# 이 경로는 src/RHI/AgilitySDK.cpp의 D3D12SDKPath(".\\D3D12\\")와 맞아야 한다.
function(myengine_deploy_agility_sdk target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/D3D12"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MYENGINE_AGILITY_SDK_BIN_DIR}/D3D12Core.dll"
            "${MYENGINE_AGILITY_SDK_BIN_DIR}/d3d12SDKLayers.dll"
            "$<TARGET_FILE_DIR:${target}>/D3D12/"
        COMMENT "Agility SDK ${MYENGINE_AGILITY_SDK_VERSION} 런타임을 D3D12/에 복사"
        VERBATIM
    )
endfunction()

# --- WinPixEventRuntime (NuGet: WinPixEventRuntime) --------------------------
# PIX 이벤트 마커(pix3.h)와 런타임 DLL. 마커는 debug와 profile 빌드에서만 켠다(MYENGINE_PIX).
# 패키지는 작아서(약 170KB) 빌드 구성과 관계없이 받는다. 링크와 DLL 복사는 마커를 켤 때만 한다.
set(MYENGINE_PIX_EVENT_RUNTIME_VERSION "1.0.240308001")
set(MYENGINE_PIX_EVENT_RUNTIME_SHA256 "726acc93d6968e2146261a1e415521747d50ad69894c2b42b5d0d4c29fd66ec4")

FetchContent_Declare(
    WinPixEventRuntime
    URL https://api.nuget.org/v3-flatcontainer/winpixeventruntime/${MYENGINE_PIX_EVENT_RUNTIME_VERSION}/winpixeventruntime.${MYENGINE_PIX_EVENT_RUNTIME_VERSION}.nupkg
    URL_HASH SHA256=${MYENGINE_PIX_EVENT_RUNTIME_SHA256}
    DOWNLOAD_NAME winpixeventruntime.${MYENGINE_PIX_EVENT_RUNTIME_VERSION}.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(WinPixEventRuntime)

set(MYENGINE_PIX_EVENT_RUNTIME_BIN_DIR "${winpixeventruntime_SOURCE_DIR}/bin/x64")
foreach(file WinPixEventRuntime.dll WinPixEventRuntime.lib)
    if(NOT EXISTS "${MYENGINE_PIX_EVENT_RUNTIME_BIN_DIR}/${file}")
        message(FATAL_ERROR "WinPixEventRuntime 패키지에 ${file}이 없다: ${MYENGINE_PIX_EVENT_RUNTIME_BIN_DIR}")
    endif()
endforeach()

add_library(WinPixEventRuntime SHARED IMPORTED GLOBAL)
add_library(WinPixEventRuntime::WinPixEventRuntime ALIAS WinPixEventRuntime)
set_target_properties(WinPixEventRuntime PROPERTIES
    IMPORTED_LOCATION "${MYENGINE_PIX_EVENT_RUNTIME_BIN_DIR}/WinPixEventRuntime.dll"
    IMPORTED_IMPLIB "${MYENGINE_PIX_EVENT_RUNTIME_BIN_DIR}/WinPixEventRuntime.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${winpixeventruntime_SOURCE_DIR}/Include/WinPixEventRuntime"
)

# MYENGINE_PIX가 켜진 빌드에서만 마커를 켜고, WinPixEventRuntime.dll을 실행 파일 옆에 복사한다.
# 꺼진 빌드(release)는 pix3.h를 포함하지도 링크하지도 않는다. 마커 매크로는 빈 문장이 된다 (src/RHI/PixEvents.h).
function(myengine_use_pix_events target)
    if(NOT MYENGINE_PIX)
        return()
    endif()
    target_link_libraries(${target} PRIVATE WinPixEventRuntime::WinPixEventRuntime)
    target_compile_definitions(${target} PRIVATE MYENGINE_PIX=1 USE_PIX)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MYENGINE_PIX_EVENT_RUNTIME_BIN_DIR}/WinPixEventRuntime.dll"
            "$<TARGET_FILE_DIR:${target}>/"
        COMMENT "WinPixEventRuntime ${MYENGINE_PIX_EVENT_RUNTIME_VERSION} DLL을 실행 파일 옆에 복사"
        VERBATIM
    )
endfunction()

# --- doctest -----------------------------------------------------------------
# 단위 테스트 프레임워크 (헤더 하나). 근거: docs/decisions/0005-math-conventions.md
# doctest의 CMakeLists.txt(설치, 예제 옵션)는 쓰지 않는다. SOURCE_SUBDIR를 없는 폴더로 지정해
# 받기만 하고, 헤더 경로와 CTest 등록 스크립트(scripts/cmake/doctest.cmake)만 쓴다.
if(MYENGINE_BUILD_TESTS)
    set(MYENGINE_DOCTEST_VERSION "2.4.12")
    set(MYENGINE_DOCTEST_SHA256 "73381c7aa4dee704bd935609668cf41880ea7f19fa0504a200e13b74999c2d70")

    FetchContent_Declare(
        doctest
        URL https://github.com/doctest/doctest/archive/refs/tags/v${MYENGINE_DOCTEST_VERSION}.tar.gz
        URL_HASH SHA256=${MYENGINE_DOCTEST_SHA256}
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR _no_cmake
    )
    FetchContent_MakeAvailable(doctest)

    add_library(doctest INTERFACE)
    add_library(doctest::doctest ALIAS doctest)
    # SYSTEM: 우리 경고 옵션(/W4 /WX)을 doctest 헤더에 적용하지 않는다.
    target_include_directories(doctest SYSTEM INTERFACE "${doctest_SOURCE_DIR}")

    include("${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake")
endif()

# --- Tracy ------------------------------------------------------------------
# CPU 계측 (zone, frame mark). profile 빌드(MYENGINE_TRACY)에서만 받고 링크한다.
# viewer(tracy-profiler)는 클라이언트와 같은 버전이어야 연결된다 (Windows용은 GitHub 릴리스의 windows-<버전>.zip).
# 근거: docs/decisions/0006-gpu-timing-and-frame-measurement.md
set(MYENGINE_TRACY_VERSION "0.14.1")
set(MYENGINE_TRACY_SHA256 "bf4af567e9c7524d07f3caa745fad02fb33bd5694f11910750382d1efbb251c1")

if(MYENGINE_TRACY)
    set(TRACY_ENABLE ON CACHE BOOL "" FORCE)
    set(TRACY_STATIC ON CACHE BOOL "" FORCE)
    # localhost에서만 기다린다. 다른 기기에서 붙을 일이 없고, 방화벽 허용 창도 뜨지 않는다.
    set(TRACY_ONLY_LOCALHOST ON CACHE BOOL "" FORCE)

    FetchContent_Declare(
        tracy
        URL https://github.com/wolfpld/tracy/archive/refs/tags/v${MYENGINE_TRACY_VERSION}.tar.gz
        URL_HASH SHA256=${MYENGINE_TRACY_SHA256}
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        # SYSTEM: 우리 경고 옵션(/W4 /WX)을 Tracy 헤더에 적용하지 않는다.
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(tracy)
endif()

# MYENGINE_TRACY가 켜진 빌드에서만 TracyClient를 링크하고 MYENGINE_TRACY를 정의한다.
# 꺼진 빌드는 Tracy 헤더를 포함하지 않는다. 계측 매크로는 빈 문장이 된다 (src/Core/Profiler.h).
function(myengine_use_tracy target)
    if(NOT MYENGINE_TRACY)
        return()
    endif()
    target_link_libraries(${target} PRIVATE Tracy::TracyClient)
    target_compile_definitions(${target} PRIVATE MYENGINE_TRACY=1)
endfunction()

# --- Dear ImGui --------------------------------------------------------------
# 통계 패널(디버그 UI). Win32 + DX12 백엔드만 빌드한다. 모든 빌드에 들어가고, 실행 중 F1이나 --no-ui로 끈다.
# ImGui의 CMakeLists.txt는 없으므로 SOURCE_SUBDIR를 없는 폴더로 지정해 받기만 하고 정적 라이브러리를 여기서 만든다.
# DX12 백엔드는 자기 셰이더를 실행 중에 D3DCompile(d3dcompiler_47.dll, 시스템 DLL)로 컴파일한다. 백엔드는 고치지 않는다.
# 근거: docs/decisions/0011-imgui-integration.md
set(MYENGINE_IMGUI_VERSION "1.93.0")
set(MYENGINE_IMGUI_SHA256 "f7bf6bc76e5d79d40d751096663e6c5d18daf08129dd52e7f7b09e4251c8eeee")

FetchContent_Declare(
    imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v${MYENGINE_IMGUI_VERSION}.tar.gz
    URL_HASH SHA256=${MYENGINE_IMGUI_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp"
)
add_library(imgui::imgui ALIAS imgui)
# SYSTEM: 우리 경고 옵션(/W4 /WX)을 ImGui 헤더에 적용하지 않는다.
target_include_directories(imgui SYSTEM PUBLIC "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
# 폐기 예정 API(DX12 백엔드의 단일 디스크립터 초기화 등)를 쓰지 않는다. 헤더의 구조체 배치가 바뀌므로 PUBLIC으로 모든 번역 단위에 같게 준다.
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS UNICODE _UNICODE)
# d3d12.h는 우리와 같은 DirectX-Headers(Agility SDK 버전)를 쓴다.
target_link_libraries(imgui PUBLIC Microsoft::DirectX-Headers d3d12 dxgi d3dcompiler dwmapi)

# --- D3D12 Memory Allocator (D3D12MA) ----------------------------------------
# GPU 메모리 할당. 힙 블록 관리와 placed/committed 선택은 D3D12MA에 맡기고, 수명(지연 삭제)은 직접 관리한다.
# 3.3.0(2026-11-09)은 나온 지 일주일이라 그 앞의 3.2.1을 쓴다.
# 저장소의 CMakeLists.txt는 find_package(directx-headers)와 install(EXPORT)를 써서 FetchContent로 받은
# DirectX-Headers와 맞지 않는다. SOURCE_SUBDIR를 없는 폴더로 지정해 받기만 하고 정적 라이브러리를 여기서 만든다.
# 근거: docs/decisions/0014-gpu-memory-allocation.md
set(MYENGINE_D3D12MA_VERSION "3.2.1")
set(MYENGINE_D3D12MA_SHA256 "2f259ebef317ca3c9ec9cce4c0c9e138dd2ca287087332259c79ddec0fdd1483")

FetchContent_Declare(
    D3D12MemoryAllocator
    URL https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator/archive/refs/tags/v${MYENGINE_D3D12MA_VERSION}.tar.gz
    URL_HASH SHA256=${MYENGINE_D3D12MA_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)
FetchContent_MakeAvailable(D3D12MemoryAllocator)

add_library(D3D12MA STATIC
    "${d3d12memoryallocator_SOURCE_DIR}/src/D3D12MemAlloc.cpp"
    "${d3d12memoryallocator_SOURCE_DIR}/include/D3D12MemAlloc.h"
)
add_library(D3D12MA::D3D12MA ALIAS D3D12MA)
# SYSTEM: 우리 경고 옵션(/W4 /WX)을 D3D12MA 헤더에 적용하지 않는다.
target_include_directories(D3D12MA SYSTEM PUBLIC "${d3d12memoryallocator_SOURCE_DIR}/include")
# d3d12.h는 Windows SDK가 아니라 우리와 같은 DirectX-Headers(Agility SDK 버전)를 쓴다.
# 헤더의 구조체와 인터페이스 선언이 같아야 하므로 PUBLIC으로 모든 번역 단위에 같게 준다.
target_compile_definitions(D3D12MA PUBLIC D3D12MA_USING_DIRECTX_HEADERS)
target_link_libraries(D3D12MA PUBLIC Microsoft::DirectX-Headers Microsoft::DirectX-Guids d3d12 dxgi)

# --- DXC (DirectX Shader Compiler) -------------------------------------------
# 셰이더는 빌드할 때 dxc.exe로 오프라인 컴파일한다 (cmake/Shaders.cmake). 실행 파일은 dxcompiler.dll을 쓰지 않는다.
# Windows SDK에 든 dxc는 SDK 버전에 따라 달라지므로 GitHub 릴리스 zip을 버전과 SHA256으로 고정한다.
# zip의 bin/x64에 dxc.exe, dxcompiler.dll, dxil.dll(서명)이 함께 있다.
# 근거: docs/decisions/0007-shader-compile-and-root-signature.md
set(MYENGINE_DXC_VERSION "1.9.2609")
set(MYENGINE_DXC_ARCHIVE "dxc_2026_09_29.zip")
set(MYENGINE_DXC_SHA256 "ad31b1fc8443175d204f77a611fdb3ef2ec42759bdc2f1167368de24a4a7e7f1")

FetchContent_Declare(
    dxc
    URL https://github.com/microsoft/DirectXShaderCompiler/releases/download/v${MYENGINE_DXC_VERSION}/${MYENGINE_DXC_ARCHIVE}
    URL_HASH SHA256=${MYENGINE_DXC_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(dxc)

set(MYENGINE_DXC_EXECUTABLE "${dxc_SOURCE_DIR}/bin/x64/dxc.exe")
foreach(file dxc.exe dxcompiler.dll dxil.dll)
    if(NOT EXISTS "${dxc_SOURCE_DIR}/bin/x64/${file}")
        message(FATAL_ERROR "DXC 패키지에 ${file}이 없다: ${dxc_SOURCE_DIR}/bin/x64")
    endif()
endforeach()
