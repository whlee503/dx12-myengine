#include "RHI/RHICommon.h"

#include "Core/Log.h"

#include <format>

namespace
{
    const char* KnownHResultName(HRESULT hr)
    {
        switch (hr)
        {
        case E_FAIL:                             return "E_FAIL";
        case E_INVALIDARG:                       return "E_INVALIDARG";
        case E_OUTOFMEMORY:                      return "E_OUTOFMEMORY";
        case E_NOINTERFACE:                      return "E_NOINTERFACE";
        case DXGI_ERROR_DEVICE_REMOVED:          return "DXGI_ERROR_DEVICE_REMOVED";
        case DXGI_ERROR_DEVICE_HUNG:             return "DXGI_ERROR_DEVICE_HUNG";
        case DXGI_ERROR_DEVICE_RESET:            return "DXGI_ERROR_DEVICE_RESET";
        case DXGI_ERROR_DRIVER_INTERNAL_ERROR:   return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
        case DXGI_ERROR_INVALID_CALL:            return "DXGI_ERROR_INVALID_CALL";
        case DXGI_ERROR_UNSUPPORTED:             return "DXGI_ERROR_UNSUPPORTED";
        case DXGI_ERROR_NOT_FOUND:               return "DXGI_ERROR_NOT_FOUND";
        case DXGI_ERROR_SDK_COMPONENT_MISSING:   return "DXGI_ERROR_SDK_COMPONENT_MISSING";
        default:                                 return nullptr;
        }
    }
}

std::string RHI::HResultToString(HRESULT hr)
{
    const char* name = KnownHResultName(hr);
    if (name != nullptr)
    {
        return std::format("0x{:08X} ({})", static_cast<unsigned>(hr), name);
    }
    return std::format("0x{:08X}", static_cast<unsigned>(hr));
}

void RHI::FatalHResult(HRESULT hr, const char* expression, const char* file, int line)
{
    Log::Fatal("{} failed: hr={} at {}:{}", expression, HResultToString(hr), file, line);
}
