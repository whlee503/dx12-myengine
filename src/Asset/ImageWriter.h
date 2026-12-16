#pragma once

// RGBA8 픽셀을 PNG로 쓴다 (WIC). 화면 캡처(--capture, docs/captures/)에 쓴다.
// 부르는 스레드의 COM 초기화는 WicImageDecoder와 같은 규칙이다 (MTA로 초기화, 이미 STA면 그대로).

#include <cstdint>
#include <filesystem>
#include <string>

namespace Asset
{
    // pixels는 rowPitch 간격의 행 height개. 알파는 버린다 (back buffer 알파는 의미가 없다). 24비트 PNG.
    bool WritePngRgba8(const std::filesystem::path& path, const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t rowPitch,
        std::string& error);
}
