# glTF 파서와 이미지 디코더 후보 비교 벤치 (결정 0016의 근거).
# 본 빌드(루트 CMakeLists.txt)와 분리된 독립 프로젝트다. 후보 라이브러리는 이 벤치에서만 받는다.
#
# 실행 (x64 개발자 명령 프롬프트, 저장소 루트에서):
#   cmake -S tools/gltf-bench -B build/gltf-bench -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build/gltf-bench -j 1
#   build\gltf-bench\gltf_bench.exe assets\external\Sponza\glTF\Sponza.gltf docs\measurements\M2
#
# 빌드 비용은 -j 1로 빌드한 뒤 build/gltf-bench/.ninja_log에서 번역 단위별 시간을 읽는다.

cmake_minimum_required(VERSION 3.28)
project(gltf_bench LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

include(FetchContent)

# 버전과 SHA256은 2026-11-16에 고정했다. 다운로드 크기는 결정 0016에 적었다.
FetchContent_Declare(cgltf
    URL https://github.com/jkuhlmann/cgltf/archive/refs/tags/v1.15.tar.gz
    URL_HASH SHA256=84e352092e5cd6aab7f66de62ddb66beb5e6f18d412ca9d12950d7a55bfef25a
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)
FetchContent_Declare(tinygltf
    URL https://github.com/syoyo/tinygltf/archive/refs/tags/v2.9.7.tar.gz
    URL_HASH SHA256=bf92fe53b86302f9415e77504ecd81a58659292ed04dffec873f5c71665046a0
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)
FetchContent_Declare(stb
    URL https://github.com/nothings/stb/archive/9600522de53973336fa033a289858a4354cbb04c.tar.gz
    URL_HASH SHA256=8546b1281cf61e4b5229e9eb05055d765f1b076f6ba03aab377df09a20fb613b
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)
# fastgltf는 configure 때 simdjson, simdutf 단일 파일판을 자기 SHA256으로 받는다.
set(FASTGLTF_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(fastgltf
    URL https://github.com/spnda/fastgltf/archive/refs/tags/v1.0.1.tar.gz
    URL_HASH SHA256=8399c5ed2cd90d0aef0704e65c02be59f866a9baf56bdc310cb647a6744ead94
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM
)
FetchContent_MakeAvailable(cgltf tinygltf stb fastgltf)

add_executable(gltf_bench
    Bench.h
    Main.cpp
    BenchCgltf.cpp
    BenchFastgltf.cpp
    BenchTinygltf.cpp
    BenchStb.cpp
    BenchWic.cpp
    CgltfImpl.cpp
    TinygltfImpl.cpp
    StbImpl.cpp
)
target_include_directories(gltf_bench SYSTEM PRIVATE
    "${cgltf_SOURCE_DIR}"
    "${tinygltf_SOURCE_DIR}"
    "${stb_SOURCE_DIR}"
)
target_compile_definitions(gltf_bench PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    # tinygltf는 이미지 디코드를 벤치에서 따로 잰다. 내장 stb_image를 끄고 빈 로더 콜백을 쓴다.
    TINYGLTF_NO_STB_IMAGE TINYGLTF_NO_STB_IMAGE_WRITE TINYGLTF_NO_INCLUDE_STB_IMAGE TINYGLTF_NO_INCLUDE_STB_IMAGE_WRITE
)
target_compile_options(gltf_bench PRIVATE /utf-8 /EHsc /W3)
target_link_libraries(gltf_bench PRIVATE fastgltf::fastgltf windowscodecs ole32)
