#pragma once

#include <atomic>
#include <cstdint>

// 소유 스레드 검사 (M3-2, 결정 0023).
//
// 렌더 쪽 객체(Renderer의 렌더 쪽 함수, RHI::DeferredReleaseQueue, RHI::DescriptorHeap)는 동기화하지 않는다. 한 스레드(소유
// 스레드)만 쓴다는 전제다. 단일 스레드 모드에서는 메인 스레드, 렌더 스레드 모드에서는 렌더 스레드가 소유한다.
// 이 전제가 깨지면(다른 스레드가 부르면) 위반을 세고 처음 몇 번은 오류 로그를 남긴다. 종료 때 App이 위반 수를 남기고
// 0이 아니면 종료 코드 2로 끝낸다.
//
// - 검사는 debug와 profile 빌드에서만 한다 (MYENGINE_THREAD_CHECKS). release에서는 THREAD_CHECK가 빈 문장이다.
// - 소유자는 Bind로 정한다. 객체를 만든 스레드가 처음 소유자이고, 렌더 스레드는 시작할 때 Bind로 소유를 넘겨받는다.
//   Bind 자체는 검사하지 않는다. 넘겨받는 시점은 스레드 시작과 join처럼 두 스레드가 이미 동기화된 자리여야 한다.
// - 소유자가 없으면(0) 검사하지 않는다 (Initialize 전, Shutdown 뒤).
#if defined(MYENGINE_DEBUG) || defined(MYENGINE_PROFILE)
#define MYENGINE_THREAD_CHECKS 1
#endif

namespace ThreadCheck
{
    constexpr bool kEnabled =
#if defined(MYENGINE_THREAD_CHECKS)
        true;
#else
        false;
#endif

    uint32_t CurrentThreadId();

    // 위반 하나를 센다. 처음 몇 번만 로그를 남긴다 (what은 함수 이름 같은 문자열 리터럴).
    void ReportViolation(const char* what, uint32_t owner, uint32_t caller);

    // 지금까지 센 위반 수 (프로세스 전체).
    uint64_t Violations();
    // 지금까지 한 검사 수 (검사가 실제로 돌았는지 확인용).
    uint64_t Checks();

    void CountCheck();

    class Owner
    {
    public:
        // 지금 스레드를 소유자로 정한다.
        void Bind() { m_thread.store(CurrentThreadId(), std::memory_order_relaxed); }
        void Unbind() { m_thread.store(0, std::memory_order_relaxed); }
        uint32_t Thread() const { return m_thread.load(std::memory_order_relaxed); }

        void Check(const char* what) const
        {
            const uint32_t owner = m_thread.load(std::memory_order_relaxed);
            if (owner == 0)
            {
                return;
            }
            CountCheck();
            const uint32_t caller = CurrentThreadId();
            if (caller != owner)
            {
                ReportViolation(what, owner, caller);
            }
        }

    private:
        std::atomic<uint32_t> m_thread{ 0 };
    };
}

#if defined(MYENGINE_THREAD_CHECKS)
#define THREAD_CHECK(owner, what) (owner).Check(what)
#else
#define THREAD_CHECK(owner, what) ((void)0)
#endif
