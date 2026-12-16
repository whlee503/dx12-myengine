# 이 프로젝트의 코드(외부 라이브러리 제외)에 적용하는 컴파일 옵션.

option(MYENGINE_WARNINGS_AS_ERRORS "경고를 오류로 처리" ON)
option(MYENGINE_PROFILE "프로파일 빌드 (PIX 마커와 Tracy 켬)" OFF)

function(myengine_set_target_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)

    target_compile_options(${target} PRIVATE
        /W4
        /permissive-
        /utf-8
        /Zc:__cplusplus
        /Zc:preprocessor
        $<$<BOOL:${MYENGINE_WARNINGS_AS_ERRORS}>:/WX>
    )

    target_compile_definitions(${target} PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        $<$<CONFIG:Debug>:MYENGINE_DEBUG=1>
        $<$<BOOL:${MYENGINE_PROFILE}>:MYENGINE_PROFILE=1>
        # 시작 로그에 남기는 빌드 구성 이름 (Debug, Release, RelWithDebInfo)
        MYENGINE_BUILD_CONFIG="$<CONFIG>"
    )
endfunction()
