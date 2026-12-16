#pragma once

// PIX 이벤트 마커 (WinPixEventRuntime).
//
// MYENGINE_PIX는 debug와 profile(MYENGINE_PROFILE) 빌드에서만 정의된다 (CMakeLists.txt, cmake/Dependencies.cmake).
// 정의되지 않은 빌드(release)에서는 pix3.h를 포함하지 않고, 아래 매크로는 인자를 평가하지 않는 빈 문장이 된다.
// 실행 파일도 WinPixEventRuntime.dll을 import하지 않는다.
//
// 사용법 (스코프가 끝날 때 이벤트가 닫힌다)
//   PIX_CPU_SCOPE(PixColor::Frame, "Frame %llu", frameIndex);   // CPU 타임라인 (timing capture)
//   PIX_GPU_SCOPE(commandList, PixColor::Clear, "Clear");       // command list 또는 command queue (GPU capture)

#include "RHI/RHICommon.h" // d3d12.h를 pix3.h보다 먼저 포함해야 command list/queue 오버로드가 생긴다.

#if defined(MYENGINE_PIX)

#if !defined(USE_PIX)
#error "MYENGINE_PIX 빌드는 USE_PIX를 함께 정의해야 한다 (myengine_use_pix_events)."
#endif

#pragma warning(push, 0)
#include <pix3.h>
#pragma warning(pop)

namespace RHI::PixColor
{
    inline const UINT32 Frame = PIX_COLOR(0x4C, 0x8B, 0xF5);
    inline const UINT32 Clear = PIX_COLOR(0x5F, 0xC3, 0x7A);
    inline const UINT32 Present = PIX_COLOR(0xF2, 0xB1, 0x3A);
    inline const UINT32 Wait = PIX_COLOR(0x9A, 0x9A, 0x9A);
    inline const UINT32 Mesh = PIX_COLOR(0xD9, 0x5C, 0x8A);
    inline const UINT32 Upload = PIX_COLOR(0x8E, 0x6C, 0xE0);
    inline const UINT32 Ui = PIX_COLOR(0x3A, 0xC8, 0xC8);
    inline const UINT32 Load = PIX_COLOR(0xE0, 0x4A, 0x3A);
}

#define PIX_CPU_SCOPE(color, ...) PIXScopedEvent(static_cast<UINT64>(color), __VA_ARGS__)
#define PIX_GPU_SCOPE(context, color, ...) PIXScopedEvent(context, static_cast<UINT64>(color), __VA_ARGS__)

#else

#define PIX_CPU_SCOPE(color, ...) ((void)0)
#define PIX_GPU_SCOPE(context, color, ...) ((void)0)

#endif
