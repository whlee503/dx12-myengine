#include "RHI/Resources.h"

#include "Core/Log.h"
#include "Core/Text.h"

#include <fstream>

std::vector<uint8_t> RHI::LoadShaderBytecode(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
    {
        Log::Error("Shader not found: {} (shaders are compiled at build time into bin/shaders/)", Text::ToUtf8(path.wstring()));
        return {};
    }
    const std::streamsize size = file.tellg();
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size))
    {
        Log::Error("Failed to read shader: {}", Text::ToUtf8(path.wstring()));
        return {};
    }
    return bytes;
}
