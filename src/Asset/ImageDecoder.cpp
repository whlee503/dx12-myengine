#include "Asset/ImageDecoder.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <limits>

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
    }

    WicImageDecoder::WicImageDecoder()
    {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(co))
        {
            m_ownsComInit = true;
        }
        else if (co != RPC_E_CHANGED_MODE)
        {
            m_initError = HrText("CoInitializeEx", co);
            return;
        }

        const HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&m_factory));
        if (FAILED(hr))
        {
            m_factory = nullptr;
            m_initError = HrText("CoCreateInstance(WICImagingFactory2)", hr);
        }
    }

    WicImageDecoder::~WicImageDecoder()
    {
        if (m_factory)
        {
            m_factory->Release();
            m_factory = nullptr;
        }
        if (m_ownsComInit)
        {
            CoUninitialize();
        }
    }

    bool WicImageDecoder::DecodeRgba8(const uint8_t* data, size_t size, DecodedImage& out, std::string& error)
    {
        if (!m_factory)
        {
            error = m_initError.empty() ? "WIC 팩터리가 없다" : m_initError;
            return false;
        }
        if (size == 0 || size > std::numeric_limits<DWORD>::max())
        {
            error = "이미지 데이터 크기가 0이거나 너무 크다";
            return false;
        }

        ComPtr<IWICStream> stream;
        HRESULT hr = m_factory->CreateStream(&stream);
        if (SUCCEEDED(hr))
            hr = stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size));
        if (FAILED(hr))
        {
            error = HrText("IWICStream::InitializeFromMemory", hr);
            return false;
        }

        ComPtr<IWICBitmapDecoder> decoder;
        hr = m_factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
        if (FAILED(hr))
        {
            error = HrText("CreateDecoderFromStream", hr);
            return false;
        }

        ComPtr<IWICBitmapFrameDecode> frame;
        hr = decoder->GetFrame(0, &frame);
        if (FAILED(hr))
        {
            error = HrText("GetFrame", hr);
            return false;
        }

        UINT width = 0;
        UINT height = 0;
        hr = frame->GetSize(&width, &height);
        if (FAILED(hr) || width == 0 || height == 0)
        {
            error = HrText("GetSize", hr);
            return false;
        }

        uint8_t channels = 0;
        WICPixelFormatGUID sourceFormat{};
        if (SUCCEEDED(frame->GetPixelFormat(&sourceFormat)))
        {
            ComPtr<IWICComponentInfo> info;
            ComPtr<IWICPixelFormatInfo> formatInfo;
            UINT count = 0;
            if (SUCCEEDED(m_factory->CreateComponentInfo(sourceFormat, &info)) && SUCCEEDED(info.As(&formatInfo)) &&
                SUCCEEDED(formatInfo->GetChannelCount(&count)))
            {
                channels = static_cast<uint8_t>(count);
            }
        }

        // 색 관리(ICC, gAMA)는 하지 않는다. 바이트를 그대로 RGBA8로 옮긴다 (glTF는 sRGB 바이트를 가정한다).
        ComPtr<IWICFormatConverter> converter;
        hr = m_factory->CreateFormatConverter(&converter);
        if (SUCCEEDED(hr))
            hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                       WICBitmapPaletteTypeCustom);
        if (FAILED(hr))
        {
            error = HrText("IWICFormatConverter::Initialize", hr);
            return false;
        }

        const uint64_t bytes = uint64_t(width) * height * 4;
        if (bytes > std::numeric_limits<UINT>::max())
        {
            error = "이미지가 너무 크다";
            return false;
        }
        out.pixels.resize(static_cast<size_t>(bytes));
        hr = converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(bytes), out.pixels.data());
        if (FAILED(hr))
        {
            error = HrText("CopyPixels", hr);
            out.pixels.clear();
            return false;
        }
        out.width = width;
        out.height = height;
        out.sourceChannels = channels;
        return true;
    }
}
