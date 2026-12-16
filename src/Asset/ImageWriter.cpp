#include "Asset/ImageWriter.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace Asset
{
    namespace
    {
        std::string HrText(const char* what, HRESULT hr)
        {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "%s 실패 (HRESULT 0x%08X)", what, static_cast<unsigned>(hr));
            return buf;
        }

        // 이 함수 안에서만 COM을 쓴다.
        struct ComScope
        {
            bool owns = false;
            HRESULT hr = S_OK;
            ComScope()
            {
                hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                owns = SUCCEEDED(hr);
                if (hr == RPC_E_CHANGED_MODE)
                {
                    hr = S_OK;
                }
            }
            ~ComScope()
            {
                if (owns)
                {
                    CoUninitialize();
                }
            }
        };
    }

    bool WritePngRgba8(const std::filesystem::path& path, const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t rowPitch,
        std::string& error)
    {
        ComScope com;
        if (FAILED(com.hr))
        {
            error = HrText("CoInitializeEx", com.hr);
            return false;
        }

        // WIC PNG 인코더는 RGBA 순서를 받지 않는다. 알파를 버리고 BGR 사본을 만든다 (행 사이 여백 없음).
        const uint32_t stride = width * 3;
        std::vector<uint8_t> bgr(static_cast<size_t>(stride) * height);
        for (uint32_t y = 0; y < height; ++y)
        {
            const uint8_t* src = pixels + static_cast<size_t>(y) * rowPitch;
            uint8_t* dst = bgr.data() + static_cast<size_t>(y) * stride;
            for (uint32_t x = 0; x < width; ++x)
            {
                dst[x * 3 + 0] = src[x * 4 + 2];
                dst[x * 3 + 1] = src[x * 4 + 1];
                dst[x * 3 + 2] = src[x * 4 + 0];
            }
        }

        ComPtr<IWICImagingFactory> factory;
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (FAILED(hr)) { error = HrText("CoCreateInstance(WICImagingFactory2)", hr); return false; }

        ComPtr<IWICStream> stream;
        hr = factory->CreateStream(&stream);
        if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
        if (FAILED(hr)) { error = HrText("IWICStream::InitializeFromFilename", hr); return false; }

        ComPtr<IWICBitmapEncoder> encoder;
        hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
        if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
        if (FAILED(hr)) { error = HrText("PNG encoder", hr); return false; }

        ComPtr<IWICBitmapFrameEncode> frame;
        hr = encoder->CreateNewFrame(&frame, nullptr);
        if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
        if (SUCCEEDED(hr)) hr = frame->SetSize(width, height);
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
        if (SUCCEEDED(hr) && format != GUID_WICPixelFormat24bppBGR)
        {
            error = "PNG 인코더가 24bppBGR을 받지 않는다";
            return false;
        }
        if (SUCCEEDED(hr)) hr = frame->WritePixels(height, stride, static_cast<UINT>(bgr.size()), bgr.data());
        if (SUCCEEDED(hr)) hr = frame->Commit();
        if (SUCCEEDED(hr)) hr = encoder->Commit();
        if (FAILED(hr)) { error = HrText("PNG write", hr); return false; }
        return true;
    }
}
