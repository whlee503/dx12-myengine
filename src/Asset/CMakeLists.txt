# glTF 로더 (CPU 데이터: 메시, 머티리얼, 디코드한 텍스처, 노드). GPU와 무관하다.
# 파서와 디코더 선택 근거: docs/decisions/0016-gltf-parser-and-image-decoder.md
# 좌표 변환 규약: SceneData.h 머리말 (결정 0005)
#
# 쓰는 쪽은 target_link_libraries(<target> PRIVATE myengine_asset)로 붙이고
# #include "Asset/GltfLoader.h"처럼 src/ 기준 경로로 포함한다.

include(AssetDependencies)

add_library(myengine_asset STATIC
    CoordinateConversion.h
    GltfLoader.cpp
    GltfLoader.h
    GltfLoaderInternal.h
    GltfLoaderSkin.cpp
    ImageDecoder.cpp
    ImageDecoder.h
    ImageWriter.cpp
    ImageWriter.h
    MeshUtil.cpp
    MeshUtil.h
    MipGen.cpp
    MipGen.h
    SceneData.cpp
    SceneData.h
)

# src/를 include 경로로 내보낸다. "Asset/...", "Math/..." 형태로 포함한다.
target_include_directories(myengine_asset PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
# 공개 헤더(SceneData.h)가 Math 타입을 쓰므로 PUBLIC이다. cgltf는 구현에서만 쓴다.
target_link_libraries(myengine_asset
    PUBLIC myengine_math
    PRIVATE cgltf::cgltf windowscodecs ole32
)

myengine_set_target_options(myengine_asset)

# 로드 확인용 콘솔 도구: 통계와 단계별 로드 시간 (myengine 실행 파일과 무관).
# 스킨·애니메이션 요약과 CPU 스키닝 측정(--skin-bench)은 myengine_anim(src/Anim)을 쓴다.
add_executable(myengine_asset_info AssetInfo.cpp AssetInfoAnim.cpp AssetInfoSkin.cpp AssetInfoSkin.h)
target_link_libraries(myengine_asset_info PRIVATE myengine_asset myengine_anim)
myengine_set_target_options(myengine_asset_info)
