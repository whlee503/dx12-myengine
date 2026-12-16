# 직접 구현한 수학 라이브러리 (벡터, 4x4 행렬, 쿼터니언, TRS 트랜스폼, 카메라 행렬).
# 규약: docs/decisions/0005-math-conventions.md
# 검증: tests/ (DirectXMath 대조, ctest)
#
# 쓰는 쪽은 target_link_libraries(<target> PRIVATE myengine_math)로 붙이고
# #include "Math/Transform.h"처럼 src/ 기준 경로로 포함한다.

add_library(myengine_math STATIC
    MathCommon.h
    Matrix.cpp
    Matrix.h
    Quat.cpp
    Quat.h
    Transform.cpp
    Transform.h
    Vector.h
)

# src/를 include 경로로 내보낸다. myengine 타깃과 같은 "Math/..." 형태로 포함하게 한다.
target_include_directories(myengine_math PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")

myengine_set_target_options(myengine_math)
