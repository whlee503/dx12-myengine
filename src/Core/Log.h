#pragma once

#include <format>
#include <string_view>

namespace Log
{
    enum class Level
    {
        Info,
        Warning,
        Error,
    };

    // 표준 출력(리디렉션되었거나 부모 콘솔이 있을 때)과 OutputDebugString에 쓴다.
    void Write(Level level, std::string_view message);

    template <typename... Args>
    void Info(std::format_string<Args...> fmt, Args&&... args)
    {
        Write(Level::Info, std::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    void Warning(std::format_string<Args...> fmt, Args&&... args)
    {
        Write(Level::Warning, std::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    void Error(std::format_string<Args...> fmt, Args&&... args)
    {
        Write(Level::Error, std::format(fmt, std::forward<Args>(args)...));
    }

    // 오류를 남기고 프로세스를 즉시 끝낸다 (종료 코드 3).
    // 디버거가 붙어 있으면 먼저 중단점에서 멈춘다. 소멸자와 DLL 정리를 거치지 않는다.
    [[noreturn]] void FatalWrite(std::string_view message);

    template <typename... Args>
    [[noreturn]] void Fatal(std::format_string<Args...> fmt, Args&&... args)
    {
        FatalWrite(std::format(fmt, std::forward<Args>(args)...));
    }
}
