# 빌드 트리의 구성이 프리셋과 맞는지 configure 때 확인한다.
# 근거: docs/decisions/0003-build-config-guard.md
#
# 2026-11-11에 build/release가 실제로는 Debug로 configure되어 있었고, release 측정값이
# debug layer와 GPU-based validation이 켜진 채로 나왔다. 컴파일러 경로가 바뀌어 CMake가
# 캐시를 지우고 다시 configure하면 프리셋이 -D로 넘긴 값(CMAKE_BUILD_TYPE 등)이 사라지고
# MSVC 기본값 Debug가 들어간다. 그런 빌드 트리를 configure 단계에서 멈춘다.

# 프리셋 이름 -> 기대하는 CMAKE_BUILD_TYPE, MYENGINE_PROFILE
set(_myengine_preset_debug_build_type "Debug")
set(_myengine_preset_debug_profile OFF)
set(_myengine_preset_release_build_type "Release")
set(_myengine_preset_release_profile OFF)
set(_myengine_preset_profile_build_type "RelWithDebInfo")
set(_myengine_preset_profile_profile ON)

# 프리셋이 넘긴 MYENGINE_PRESET을 먼저 쓰고, 없으면 빌드 트리 이름(build/<preset>)을 본다.
# 캐시가 지워진 경우 MYENGINE_PRESET도 함께 사라지므로 빌드 트리 이름이 마지막 근거다.
if(DEFINED MYENGINE_PRESET AND NOT MYENGINE_PRESET STREQUAL "")
    set(_myengine_preset "${MYENGINE_PRESET}")
else()
    get_filename_component(_myengine_preset "${CMAKE_BINARY_DIR}" NAME)
endif()

if(DEFINED _myengine_preset_${_myengine_preset}_build_type)
    set(_expected_build_type "${_myengine_preset_${_myengine_preset}_build_type}")
    set(_expected_profile "${_myengine_preset_${_myengine_preset}_profile}")
    if(NOT CMAKE_BUILD_TYPE STREQUAL _expected_build_type)
        message(FATAL_ERROR
            "프리셋 '${_myengine_preset}'의 빌드 타입은 ${_expected_build_type}인데 이 빌드 트리는 "
            "CMAKE_BUILD_TYPE='${CMAKE_BUILD_TYPE}'이다. 캐시가 지워졌다가 다시 만들어졌을 수 있다.\n"
            "다시 만들기: cmake --preset ${_myengine_preset} --fresh")
    endif()
    if(_expected_profile AND NOT MYENGINE_PROFILE)
        message(FATAL_ERROR "프리셋 '${_myengine_preset}'은 MYENGINE_PROFILE=ON이어야 한다. cmake --preset ${_myengine_preset} --fresh")
    elseif(NOT _expected_profile AND MYENGINE_PROFILE)
        message(FATAL_ERROR "프리셋 '${_myengine_preset}'은 MYENGINE_PROFILE=OFF여야 한다. cmake --preset ${_myengine_preset} --fresh")
    endif()
elseif(DEFINED MYENGINE_PRESET)
    message(FATAL_ERROR "알 수 없는 프리셋 이름: '${MYENGINE_PRESET}'. cmake/BuildConfigCheck.cmake에 추가한다.")
endif()

# 빌드 트리에 저장된 컴파일러와 지금 환경(PATH)의 cl이 다르면 멈춘다.
# 다른 버전의 cl.exe가 지금 환경의 INCLUDE/LIB(다른 버전의 STL과 CRT)와 섞이는 것을 막는다.
# 두 MSVC(14.38, 14.44)가 함께 설치되어 있어 vcvars64와 VS IDE가 다른 버전을 고를 수 있다.
if(MSVC)
    find_program(_myengine_env_cl cl NO_CACHE NO_CMAKE_PATH NO_CMAKE_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH)
    if(_myengine_env_cl)
        file(TO_CMAKE_PATH "${_myengine_env_cl}" _env_cl)
        file(TO_CMAKE_PATH "${CMAKE_CXX_COMPILER}" _tree_cl)
        string(TOLOWER "${_env_cl}" _env_cl)
        string(TOLOWER "${_tree_cl}" _tree_cl)
        if(NOT _env_cl STREQUAL _tree_cl)
            message(FATAL_ERROR
                "이 빌드 트리는 다른 컴파일러로 configure되었다.\n"
                "  빌드 트리: ${CMAKE_CXX_COMPILER}\n"
                "  지금 환경: ${_myengine_env_cl}\n"
                "환경을 맞추거나 cmake --preset <이름> --fresh로 다시 만든다.")
        endif()
    endif()
endif()

message(STATUS "myengine: preset '${_myengine_preset}', CMAKE_BUILD_TYPE ${CMAKE_BUILD_TYPE}, "
    "MYENGINE_PROFILE ${MYENGINE_PROFILE}, MSVC ${CMAKE_CXX_COMPILER_VERSION}")
