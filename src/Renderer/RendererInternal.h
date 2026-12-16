#pragma once

// Renderer의 멤버 정의를 책임별 .cpp로 나눈 파일들(결정 0048)이 둘 이상에서 함께 쓰는 내부 상수와 함수.
// Renderer*.cpp만 포함한다. 한 파일만 쓰는 상수와 헬퍼는 그 파일의 익명 namespace에 둔다.

#include "Renderer/RenderFeatures.h"

#include <cstdint>

namespace RendererInternal
{
    // 지연 삭제 시험 버퍼에 복사하는 바이트 (GPU가 실제로 그 버퍼에 쓰게 한다).
    // PrepareReleaseTest(RendererDiagnostics.cpp)가 업로드 링에 쓰고, "ReleaseTest" 패스(RendererFrameGraph.cpp)가 복사한다.
    inline constexpr uint64_t kReleaseTestCopyBytes = 256;

    // RT 반사와 디노이즈 설정을 로그 두 줄로 남긴다 (RendererSettings.cpp).
    // 시작(CreateSceneResources, Renderer.cpp)과 기능 변경(SetRenderFeatures, RendererSettings.cpp)에서 부른다.
    void LogRtReflectionSettings(const RenderFeatures& features);
}
