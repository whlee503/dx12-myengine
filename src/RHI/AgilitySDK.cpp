#include "RHI/AgilitySDK.h"

#include "Core/Log.h"
#include "Core/Paths.h"
#include "Core/Text.h"
#include "RHI/RHICommon.h"

#include <filesystem>
#include <string>
#include <vector>

// Agility SDK 런타임 선택.
// D3D12SDKVersion은 DirectX-Headers의 D3D12_SDK_VERSION이고, CMake가 같은 버전의
// D3D12Core.dll을 실행 파일 옆 D3D12/ 폴더에 복사한다 (cmake/Dependencies.cmake).
// D3D12SDKPath는 실행 파일 위치를 기준으로 한 상대 경로다.
extern "C"
{
    __declspec(dllexport) extern const UINT D3D12SDKVersion = D3D12_SDK_VERSION;
    __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

namespace
{
    std::filesystem::path SdkDir()
    {
        return Paths::ExecutableDir() / "D3D12";
    }

    std::filesystem::path LoadedModulePath(const wchar_t* moduleName)
    {
        const HMODULE module = ::GetModuleHandleW(moduleName);
        if (module == nullptr)
        {
            return {};
        }
        std::wstring buffer(MAX_PATH, L'\0');
        const DWORD length = ::GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
        buffer.resize(length);
        return buffer;
    }

    std::string FileVersion(const std::filesystem::path& file)
    {
        DWORD handle = 0;
        const DWORD size = ::GetFileVersionInfoSizeW(file.c_str(), &handle);
        if (size == 0)
        {
            return "unknown";
        }
        std::vector<std::byte> data(size);
        VS_FIXEDFILEINFO* info = nullptr;
        UINT infoSize = 0;
        if (!::GetFileVersionInfoW(file.c_str(), 0, size, data.data()) ||
            !::VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &infoSize) || info == nullptr)
        {
            return "unknown";
        }
        return std::format("{}.{}.{}.{}",
            HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
            HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    }
}

bool AgilitySDK::CheckRuntimeFiles()
{
    const std::filesystem::path sdkDir = SdkDir();
    Log::Info("Agility SDK requested: D3D12SDKVersion={}, D3D12SDKPath=\"{}\"", D3D12SDKVersion, D3D12SDKPath);
    Log::Info("Agility SDK directory: {}", Text::ToUtf8(sdkDir.native()));

    if (!std::filesystem::exists(sdkDir / "D3D12Core.dll"))
    {
        Log::Error("D3D12Core.dll not found in {}", Text::ToUtf8(sdkDir.native()));
        return false;
    }
    return true;
}

bool AgilitySDK::VerifyLoadedRuntime(ID3D12Device* device)
{
    RHI::ComPtr<ID3D12DeviceConfiguration> configuration;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&configuration))))
    {
        Log::Error("ID3D12DeviceConfiguration is not available (Agility SDK runtime not loaded)");
        return false;
    }
    const D3D12_DEVICE_CONFIGURATION_DESC desc = configuration->GetDesc();

    const std::filesystem::path corePath = LoadedModulePath(L"D3D12Core.dll");
    Log::Info("Loaded D3D12Core.dll: {} (file version {})", Text::ToUtf8(corePath.native()), FileVersion(corePath));
    Log::Info("Runtime SDKVersion: {}", desc.SDKVersion);

    std::error_code ec;
    const bool loadedFromSdkDir = !corePath.empty() && std::filesystem::equivalent(corePath.parent_path(), SdkDir(), ec);
    const bool versionMatches = desc.SDKVersion == D3D12SDKVersion;
    if (!loadedFromSdkDir || !versionMatches)
    {
        Log::Error("Agility SDK runtime mismatch: loadedFromSdkDir={}, versionMatches={}", loadedFromSdkDir, versionMatches);
        return false;
    }

    Log::Info("Agility SDK {} loaded", desc.SDKVersion);
    return true;
}
