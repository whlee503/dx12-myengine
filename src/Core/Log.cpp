#include "Core/Log.h"

#include <Windows.h>

#include <mutex>
#include <string>

namespace
{
    // WIN32 서브시스템 실행 파일은 콘솔이 없다. 명령줄에서 실행하면 출력이
    // 보이도록, 상속받은 표준 출력이 없을 때만 부모 콘솔에 붙는다.
    HANDLE AcquireStdOut()
    {
        HANDLE handle = ::GetStdHandle(STD_OUTPUT_HANDLE);
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
        {
            return handle;
        }
        if (::AttachConsole(ATTACH_PARENT_PROCESS))
        {
            handle = ::CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (handle != INVALID_HANDLE_VALUE)
            {
                return handle;
            }
        }
        return nullptr;
    }

    const char* LevelTag(Log::Level level)
    {
        switch (level)
        {
        case Log::Level::Info:    return "[info] ";
        case Log::Level::Warning: return "[warn] ";
        case Log::Level::Error:   return "[error] ";
        }
        return "";
    }
}

void Log::Write(Level level, std::string_view message)
{
    static std::mutex mutex;
    static HANDLE stdOut = AcquireStdOut();

    std::string line = LevelTag(level);
    line.append(message);
    line.push_back('\n');

    std::scoped_lock lock(mutex);
    ::OutputDebugStringA(line.c_str());
    if (stdOut != nullptr)
    {
        DWORD written = 0;
        ::WriteFile(stdOut, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    }
}

void Log::FatalWrite(std::string_view message)
{
    Write(Level::Error, message);
    if (::IsDebuggerPresent())
    {
        __debugbreak();
    }
    // D3D12 메시지 콜백 안에서도 불린다. 정상 종료 경로(ExitProcess)는 DLL detach에서
    // 런타임 잠금을 다시 잡을 수 있으므로 쓰지 않고 즉시 끝낸다.
    ::TerminateProcess(::GetCurrentProcess(), 3);
    __assume(false);
}
