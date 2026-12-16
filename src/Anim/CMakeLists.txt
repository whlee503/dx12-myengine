# CPU 스켈레탈 애니메이션 기준 구현 (M10-1): 관절 계층, 클립, 포즈 샘플링, 관절 행렬 팔레트, 선형 블렌드 스키닝.
# GPU와 무관하다. 입력은 glTF 로더 출력(Asset::Scene)이다.
# 근거: docs/decisions/0069-cpu-pose-sampling-and-skinning.md
#
# 쓰는 쪽은 target_link_libraries(<target> PRIVATE myengine_anim)로 붙이고
# #include "Anim/Skeleton.h"처럼 src/ 기준 경로로 포함한다.

add_library(myengine_anim STATIC
    AnimBlend.cpp
    AnimBlend.h
    Skeleton.cpp
    Skeleton.h
    Skinning.cpp
    Skinning.h
)

target_include_directories(myengine_anim PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
# 공개 헤더가 Asset::Scene과 Math 타입을 쓰므로 PUBLIC이다.
target_link_libraries(myengine_anim PUBLIC myengine_asset myengine_math)

myengine_set_target_options(myengine_anim)
