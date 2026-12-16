#include "Core/ThreadCheck.h"

#include "Core/Log.h"

#include <Windows.h>

namespace
{
    // 위반 로그는 처음 몇 번만 남긴다 (같은 잘못이 매 프레임 반복되어도 로그가 넘치지 않게).
    constexpr uint64_t kMaxViolationLogs = 8;

    std::atomic<uint64_t> g_violations{ 0 };
    std::atomic<uint64_t> g_checks{ 0 };
}

uint32_t ThreadCheck::CurrentThreadId()
{
    return static_cast<uint32_t>(::GetCurrentThreadId());
}

void ThreadCheck::ReportViolation(const char* what, uint32_t owner, uint32_t caller)
{
    const uint64_t count = g_violations.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count <= kMaxViolationLogs)
    {
        Log::Error("Thread ownership violation #{}: {} called on thread {}, owner is thread {}", count, what, caller, owner);
    }
}

uint64_t ThreadCheck::Violations()
{
    return g_violations.load(std::memory_order_relaxed);
}

uint64_t ThreadCheck::Checks()
{
    return g_checks.load(std::memory_order_relaxed);
}

void ThreadCheck::CountCheck()
{
    g_checks.fetch_add(1, std::memory_order_relaxed);
}
