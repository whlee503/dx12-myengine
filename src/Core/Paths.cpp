#include "Core/Paths.h"

#include <Windows.h>

#include <string>

namespace
{
    std::filesystem::path QueryExecutableDir()
    {
        std::wstring buffer(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
            if (length == 0)
            {
                return {};
            }
            if (length < buffer.size())
            {
                buffer.resize(length);
                return std::filesystem::path(buffer).parent_path();
            }
            buffer.resize(buffer.size() * 2);
        }
    }
}

const std::filesystem::path& Paths::ExecutableDir()
{
    static const std::filesystem::path dir = QueryExecutableDir();
    return dir;
}
