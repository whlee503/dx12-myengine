#include "Bench.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace
{
    ComPtr<IWICImagingFactory> g_factory;
}

bool WicInit()
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        return false;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_factory)));
}

void WicShutdown()
{
    g_factory.Reset();
    CoUninitialize();
}

void WicThreadInit()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
}

void WicThreadShutdown()
{
    CoUninitialize();
}

DecodedImage DecodeWic(const uint8_t* data, size_t size)
{
    DecodedImage out;
    ComPtr<IWICStream> stream;
    if (FAILED(g_factory->CreateStream(&stream)))
        return out;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size))))
        return out;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(g_factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
        return out;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)))
        return out;
    UINT w = 0;
    UINT h = 0;
    frame->GetSize(&w, &h);

    WICPixelFormatGUID format{};
    frame->GetPixelFormat(&format);
    ComPtr<IWICComponentInfo> info;
    if (SUCCEEDED(g_factory->CreateComponentInfo(format, &info)))
    {
        ComPtr<IWICPixelFormatInfo> pfInfo;
        UINT channels = 0;
        if (SUCCEEDED(info.As(&pfInfo)) && SUCCEEDED(pfInfo->GetChannelCount(&channels)))
            out.sourceChannels = static_cast<int>(channels);
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(g_factory->CreateFormatConverter(&converter)))
        return out;
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)))
        return out;
    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    out.rgba.resize(static_cast<size_t>(w) * h * 4);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.rgba.size()), out.rgba.data())))
        return out;
    out.ok = true;
    return out;
}
