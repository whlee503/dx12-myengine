# HLSL 셰이더를 빌드할 때 dxc.exe로 컴파일한다. 결과(.cso)는 실행 파일 옆 shaders/에 둔다.
# 근거: docs/decisions/0007-shader-compile-and-root-signature.md
#
# 사용
#   myengine_add_shader(<target> SOURCE shaders/Mesh.hlsl ENTRY VSMain PROFILE vs_6_6)
#   -> build/<preset>/bin/shaders/Mesh.VSMain.cso
#
# - 모든 셰이더에 -Zpr(행 우선 행렬 패킹)을 준다. C++의 Mat4를 전치하지 않고 올린다 (결정 0005).
# - 경고를 오류로 처리한다(-WX). 오류는 "파일:줄:열: error: ..." 형태로 빌드 출력에 나온다.
# - include 의존성은 dxc가 만드는 depfile(-MD -MF)로 Ninja가 추적한다. -MD만 주면 dxc는 컴파일하지 않으므로
#   컴파일과 의존성 출력을 두 번 부른다.
# - debug: 최적화 끔 + 디버그 정보 포함, profile: 최적화 + 디버그 정보 포함 (PIX 셰이더 디버깅),
#   release: 최적화 + 디버그 정보와 reflection 제거.

set(MYENGINE_SHADER_SOURCE_DIR "${PROJECT_SOURCE_DIR}/shaders")
set(MYENGINE_SHADER_OUTPUT_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/shaders")

set(MYENGINE_DXC_COMMON_FLAGS -HV 2021 -Zpr -WX -I "${MYENGINE_SHADER_SOURCE_DIR}")
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(MYENGINE_DXC_CONFIG_FLAGS -Od -Zi -Qembed_debug)
elseif(MYENGINE_PROFILE)
    set(MYENGINE_DXC_CONFIG_FLAGS -O3 -Zi -Qembed_debug)
else()
    set(MYENGINE_DXC_CONFIG_FLAGS -O3 -Qstrip_debug -Qstrip_reflect)
endif()

function(myengine_add_shader target)
    cmake_parse_arguments(ARG "" "SOURCE;ENTRY;PROFILE" "" ${ARGN})
    if(NOT ARG_SOURCE OR NOT ARG_ENTRY OR NOT ARG_PROFILE)
        message(FATAL_ERROR "myengine_add_shader: SOURCE, ENTRY, PROFILE이 모두 필요하다")
    endif()

    cmake_path(ABSOLUTE_PATH ARG_SOURCE BASE_DIRECTORY "${PROJECT_SOURCE_DIR}" OUTPUT_VARIABLE source)
    cmake_path(GET source STEM stem)
    set(output "${MYENGINE_SHADER_OUTPUT_DIR}/${stem}.${ARG_ENTRY}.cso")
    set(depfile "${CMAKE_CURRENT_BINARY_DIR}/shaders/${stem}.${ARG_ENTRY}.d")

    add_custom_command(
        OUTPUT "${output}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${MYENGINE_SHADER_OUTPUT_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/shaders"
        COMMAND "${MYENGINE_DXC_EXECUTABLE}"
            -T ${ARG_PROFILE} -E ${ARG_ENTRY}
            ${MYENGINE_DXC_COMMON_FLAGS} ${MYENGINE_DXC_CONFIG_FLAGS}
            -Fo "${output}"
            "${source}"
        # dxc의 -MD는 clang과 달리 의존성 파일만 쓰고 컴파일하지 않는다. 그래서 따로 한 번 더 부른다.
        # 셰이더당 약 53ms가 더 든다 (컴파일 약 60ms, 대부분 프로세스 시작). 결정 0007의 근거.
        COMMAND "${MYENGINE_DXC_EXECUTABLE}"
            -T ${ARG_PROFILE} -E ${ARG_ENTRY}
            ${MYENGINE_DXC_COMMON_FLAGS}
            -MD -MF "${depfile}"
            "${source}"
        MAIN_DEPENDENCY "${source}"
        DEPENDS "${MYENGINE_DXC_EXECUTABLE}"
        DEPFILE "${depfile}"
        COMMENT "HLSL ${stem}.hlsl ${ARG_ENTRY} (${ARG_PROFILE})"
        VERBATIM
    )

    set(shader_target "${target}_shaders")
    if(NOT TARGET ${shader_target})
        add_custom_target(${shader_target})
        add_dependencies(${target} ${shader_target})
    endif()
    # 출력 파일을 custom target의 소스로 붙여 그 target이 위 명령을 실행하게 한다.
    target_sources(${shader_target} PRIVATE "${output}")
endfunction()
