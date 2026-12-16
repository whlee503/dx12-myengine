cmake_minimum_required(VERSION 3.28)

project(dx12-myengine
    VERSION 0.1.0
    DESCRIPTION "UE 구조를 참조한 DX12 렌더러"
    LANGUAGES CXX
)

if(NOT WIN32)
    message(FATAL_ERROR "Windows 전용 프로젝트다.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "x64 툴체인으로 configure해야 한다. x64 개발자 명령 프롬프트를 쓴다.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# C++20 모듈은 쓰지 않는다. 켜 두면 Ninja가 파일마다 의존성 스캔 단계를 추가로 돈다.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# 실행 파일과 런타임 DLL을 build/<preset>/bin 한 곳에 모은다.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerOptions)
include(BuildConfigCheck)

# PIX 마커는 debug와 profile 빌드에서 켠다. release(측정용)에는 마커 코드가 들어가지 않는다.
if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR MYENGINE_PROFILE)
    set(MYENGINE_PIX ON)
else()
    set(MYENGINE_PIX OFF)
endif()
message(STATUS "myengine: PIX markers ${MYENGINE_PIX}")

# Tracy CPU 계측은 profile 빌드에서만 켠다. release(측정용)와 debug에는 Tracy 코드가 들어가지 않는다.
# profile 트리에서 -DMYENGINE_TRACY=OFF로 끌 수 있다 (켠 비용을 같은 빌드 타입끼리 비교할 때).
# 근거: docs/decisions/0006-gpu-timing-and-frame-measurement.md
option(MYENGINE_TRACY "Tracy CPU 계측 (profile 빌드에서만 켤 수 있다)" ${MYENGINE_PROFILE})
if(MYENGINE_TRACY AND NOT MYENGINE_PROFILE)
    message(FATAL_ERROR "MYENGINE_TRACY는 profile 빌드(MYENGINE_PROFILE=ON)에서만 켤 수 있다. "
        "release는 측정용이라 프로파일러 코드를 넣지 않는다. cmake --preset <이름> --fresh")
endif()
message(STATUS "myengine: Tracy ${MYENGINE_TRACY}")

option(MYENGINE_BUILD_TESTS "단위 테스트(tests/)를 빌드하고 CTest에 등록" ON)

include(Dependencies)
include(Shaders)

# 수학 라이브러리는 RHI와 독립이라 따로 붙인다. myengine에 링크하는 것은 src/CMakeLists.txt의 몫이다.
add_subdirectory(src/Math)
# glTF 로더(CPU 데이터)도 RHI와 독립이다. myengine에 링크하는 것은 src/CMakeLists.txt의 몫이다 (M2-4).
add_subdirectory(src/Asset)
add_subdirectory(src/Anim)
add_subdirectory(src)

if(MYENGINE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
