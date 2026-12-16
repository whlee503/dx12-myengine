#pragma once

// RHI 계층 공통 include. Windows SDK의 d3d12.h가 아니라 DirectX-Headers(Agility SDK와
// 같은 버전)의 헤더를 쓰므로, d3d12 계열 헤더는 이 파일을 통해서만 include한다.
#include <directx/d3d12.h>
#include <directx/d3dx12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <string>

namespace RHI
{
    using Microsoft::WRL::ComPtr;

    // "0x887A0005 (DXGI_ERROR_DEVICE_REMOVED)" 형태. 모르는 값은 16진수만.
    std::string HResultToString(HRESULT hr);

    // 실패하면 로그를 남기고 프로세스를 끝낸다. 실패를 복구할 방법이 없는 호출에만 쓴다.
    [[noreturn]] void FatalHResult(HRESULT hr, const char* expression, const char* file, int line);
}

#define RHI_CHECK(expression)                                                   \
    do                                                                          \
    {                                                                           \
        const HRESULT rhiCheckHr_ = (expression);                               \
        if (FAILED(rhiCheckHr_))                                                \
        {                                                                       \
            ::RHI::FatalHResult(rhiCheckHr_, #expression, __FILE__, __LINE__);  \
        }                                                                       \
    } while (false)
