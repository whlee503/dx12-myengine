# 에셋 로더(myengine_asset)가 쓰는 외부 라이브러리. src/Asset/CMakeLists.txt가 include한다.
# 근거: docs/decisions/0016-gltf-parser-and-image-decoder.md
#
# - glTF 파서: cgltf (헤더 하나, C99). FetchContent + 버전 + SHA256 (결정 0001).
# - 이미지 디코더: WIC (Windows 구성 요소, windowscodecs.lib). 받을 것이 없다.
#
# 버전을 올릴 때는 버전 문자열과 SHA256을 함께 바꾼다.

include(FetchContent)

set(MYENGINE_CGLTF_VERSION "1.15")
set(MYENGINE_CGLTF_SHA256 "84e352092e5cd6aab7f66de62ddb66beb5e6f18d412ca9d12950d7a55bfef25a")

FetchContent_Declare(
    cgltf
    URL https://github.com/jkuhlmann/cgltf/archive/refs/tags/v${MYENGINE_CGLTF_VERSION}.tar.gz
    URL_HASH SHA256=${MYENGINE_CGLTF_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    # cgltf의 CMakeLists.txt(테스트 빌드)는 쓰지 않는다. 받기만 한다.
    SOURCE_SUBDIR _no_cmake
)
FetchContent_MakeAvailable(cgltf)

# cgltf 구현부를 별도 정적 라이브러리로 빌드한다. 우리 경고 옵션(/W4 /WX)을 적용하지 않는다.
# 구현 번역 단위는 빌드 트리에 만든다 (내용이 같으면 다시 쓰지 않는다).
file(CONFIGURE
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cgltf/cgltf_impl.cpp"
    CONTENT "// 생성된 파일 (cmake/AssetDependencies.cmake). cgltf 구현부.\n#define CGLTF_IMPLEMENTATION\n#include <cgltf.h>\n"
)
add_library(cgltf STATIC "${CMAKE_CURRENT_BINARY_DIR}/cgltf/cgltf_impl.cpp")
add_library(cgltf::cgltf ALIAS cgltf)
# SYSTEM: 우리 번역 단위가 cgltf.h를 포함해도 우리 경고 옵션이 헤더에 적용되지 않는다.
target_include_directories(cgltf SYSTEM PUBLIC "${cgltf_SOURCE_DIR}")
# cgltf는 fopen 등을 쓴다. MSVC의 _CRT_SECURE_NO_WARNINGS는 구현 번역 단위에만 준다.
target_compile_definitions(cgltf PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(cgltf PRIVATE /utf-8)
