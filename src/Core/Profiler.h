#pragma once

// Tracy CPU 계측.
//
// MYENGINE_TRACY는 profile 빌드에서만 정의된다 (CMakeLists.txt, cmake/Dependencies.cmake의 myengine_use_tracy).
// 정의되지 않은 빌드(debug, release)에서는 Tracy 헤더를 포함하지 않고, 아래 매크로는 빈 문장이 된다.
// 근거: docs/decisions/0006-gpu-timing-and-frame-measurement.md
//
// 사용법
//   PROFILE_SCOPE("Present");      // 스코프가 끝날 때 zone이 닫힌다. 이름은 문자열 리터럴만 쓴다.
//   PROFILE_SCOPE_DYNAMIC(name);   // 실행 중에 정해지는 이름 (null 종료 문자열). render graph 패스 이름에 쓴다 (M4-2).
//                                  // Tracy가 zone마다 소스 위치를 할당하므로 프레임당 몇 개에만 쓴다
//   PROFILE_FRAME_MARK();          // present 직후 한 번
//   PROFILE_FRAME_MARK_NAMED("Game"); // 이름 있는 프레임 (게임 스레드가 프레임을 넘길 때, M3-2). 이름은 문자열 리터럴만 쓴다
//   PROFILE_THREAD_NAME("Render");  // 스레드 이름. 렌더 스레드는 "Render"다 (M3-2). 메인(게임) 스레드는 Tracy가
//                                   // 늘 "Main thread"로 보내므로 이름을 붙여도 효과가 없다 (M4-0)
//
// Tracy 캡처는 tools/tracy-capture.ps1로 한다. 앱 출력을 파일로 받는다. 파이프로 받고 읽지 않으면 로그가 4 KiB를 넘는
// 순간 Log::Write가 막혀 Tracy에 데이터가 끊긴 것처럼 보인다 (M4-0, 결정 0030).

#if defined(MYENGINE_TRACY)

#pragma warning(push, 0)
#include <tracy/Tracy.hpp>
#pragma warning(pop)

#define PROFILE_SCOPE(name) ZoneScopedN(name)
#define PROFILE_SCOPE_DYNAMIC(name) ZoneTransientN(myengineDynamicZone, name, true)
#define PROFILE_FRAME_MARK() FrameMark
#define PROFILE_FRAME_MARK_NAMED(name) FrameMarkNamed(name)
#define PROFILE_THREAD_NAME(name) tracy::SetThreadName(name)

#else

#define PROFILE_SCOPE(name) ((void)0)
#define PROFILE_SCOPE_DYNAMIC(name) ((void)0)
#define PROFILE_FRAME_MARK() ((void)0)
#define PROFILE_FRAME_MARK_NAMED(name) ((void)0)
#define PROFILE_THREAD_NAME(name) ((void)0)

#endif
