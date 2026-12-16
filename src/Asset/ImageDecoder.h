#pragma once

// WIC(Windows Imaging Component)로 PNG, JPEG 등을 RGBA8로 디코드한다.
// 근거: docs/decisions/0016-gltf-parser-and-image-decoder.md (stb_image 대비 단일 스레드 28% 빠르고 의존성이 없다)
//
// 스레드 하나에 디코더 하나를 만든다. 생성자가 그 스레드의 COM을 MTA로 초기화하고 소멸자가 해제한다.
// 이미 STA로 초기화된 스레드에서도 동작한다 (그 경우 COM 초기화는 건드리지 않는다).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct IWICImagingFactory;

namespace Asset
{
    struct DecodedImage
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint8_t sourceChannels = 0;  // 원본 픽셀 형식의 채널 수
        std::vector<uint8_t> pixels; // RGBA8, rowPitch = width * 4
    };

    class WicImageDecoder
    {
    public:
        WicImageDecoder();
        ~WicImageDecoder();
        WicImageDecoder(const WicImageDecoder&) = delete;
        WicImageDecoder& operator=(const WicImageDecoder&) = delete;

        bool IsValid() const { return m_factory != nullptr; }
        const std::string& InitError() const { return m_initError; }

        // 실패하면 false를 돌려주고 error에 이유를 적는다.
        bool DecodeRgba8(const uint8_t* data, size_t size, DecodedImage& out, std::string& error);

    private:
        IWICImagingFactory* m_factory = nullptr;
        bool m_ownsComInit = false;
        std::string m_initError;
    };
}
