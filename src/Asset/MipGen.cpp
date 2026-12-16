#include "Asset/MipGen.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Asset
{
    namespace
    {
        // sRGB → 선형 256칸.
        const std::array<float, 256>& DecodeTable()
        {
            static const std::array<float, 256> table = []
            {
                std::array<float, 256> t{};
                for (uint32_t i = 0; i < 256; ++i)
                {
                    const float c = static_cast<float>(i) / 255.0f;
                    t[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
                }
                return t;
            }();
            return table;
        }

        float EncodeExact(float linear)
        {
            linear = std::clamp(linear, 0.0f, 1.0f);
            return linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
        }

        // 선형 → sRGB 65536칸. 칸 간격(1/65535)은 기울기가 가장 큰 0 근처(12.92)에서도 0.05 LSB라 반올림 결과가
        // 정확한 계산과 같다 (경계 근처 몇 칸 제외). pow를 픽셀마다 부르지 않으려고 쓴다.
        constexpr uint32_t kEncodeTableSize = 65536;
        const std::vector<uint8_t>& EncodeTable()
        {
            static const std::vector<uint8_t> table = []
            {
                std::vector<uint8_t> t(kEncodeTableSize);
                for (uint32_t i = 0; i < kEncodeTableSize; ++i)
                {
                    const float linear = static_cast<float>(i) / static_cast<float>(kEncodeTableSize - 1);
                    t[i] = static_cast<uint8_t>(EncodeExact(linear) * 255.0f + 0.5f);
                }
                return t;
            }();
            return table;
        }

        void Downsample(const uint8_t* src, uint32_t srcWidth, uint32_t srcHeight, uint8_t* dst, uint32_t dstWidth, uint32_t dstHeight,
            bool srgb)
        {
            const std::array<float, 256>& decode = DecodeTable();
            const std::vector<uint8_t>& encode = EncodeTable();
            const size_t srcPitch = static_cast<size_t>(srcWidth) * 4;
            for (uint32_t y = 0; y < dstHeight; ++y)
            {
                const uint32_t y0 = std::min(2 * y, srcHeight - 1);
                const uint32_t y1 = std::min(2 * y + 1, srcHeight - 1);
                const uint8_t* row0 = src + y0 * srcPitch;
                const uint8_t* row1 = src + y1 * srcPitch;
                uint8_t* out = dst + static_cast<size_t>(y) * dstWidth * 4;
                for (uint32_t x = 0; x < dstWidth; ++x)
                {
                    const size_t x0 = static_cast<size_t>(std::min(2 * x, srcWidth - 1)) * 4;
                    const size_t x1 = static_cast<size_t>(std::min(2 * x + 1, srcWidth - 1)) * 4;
                    for (uint32_t c = 0; c < 4; ++c)
                    {
                        const uint8_t a = row0[x0 + c];
                        const uint8_t b = row0[x1 + c];
                        const uint8_t d = row1[x0 + c];
                        const uint8_t e = row1[x1 + c];
                        if (srgb && c < 3)
                        {
                            const float linear = 0.25f * (decode[a] + decode[b] + decode[d] + decode[e]);
                            out[x * 4 + c] = encode[static_cast<uint32_t>(linear * static_cast<float>(kEncodeTableSize - 1) + 0.5f)];
                        }
                        else
                        {
                            // (합 + 2) / 4: 가장 가까운 값, .5는 올림. GPU의 float → UNORM 변환(가장 가까운 짝수)과 .5에서만 다르다.
                            out[x * 4 + c] = static_cast<uint8_t>((static_cast<uint32_t>(a) + b + d + e + 2) / 4);
                        }
                    }
                }
            }
        }
    }

    uint32_t MipCount(uint32_t width, uint32_t height)
    {
        uint32_t size = std::max(width, height);
        uint32_t count = 1;
        while (size > 1)
        {
            size /= 2;
            ++count;
        }
        return count;
    }

    void GenerateMipChain(const uint8_t* src, uint32_t width, uint32_t height, bool srgb, MipChain& out, uint32_t mipCount)
    {
        out.levels.clear();
        out.pixels.clear();
        const uint32_t fullCount = MipCount(width, height);
        const uint32_t count = mipCount == 0 ? fullCount : std::min(mipCount, fullCount);
        if (count <= 1)
        {
            return;
        }

        uint64_t total = 0;
        uint32_t w = width;
        uint32_t h = height;
        for (uint32_t level = 1; level < count; ++level)
        {
            w = std::max(1u, w / 2);
            h = std::max(1u, h / 2);
            out.levels.push_back({ w, h, total });
            total += static_cast<uint64_t>(w) * h * 4;
        }
        out.pixels.resize(total);

        const uint8_t* previous = src;
        uint32_t previousWidth = width;
        uint32_t previousHeight = height;
        for (const MipLevel& level : out.levels)
        {
            uint8_t* dst = out.pixels.data() + level.offset;
            Downsample(previous, previousWidth, previousHeight, dst, level.width, level.height, srgb);
            previous = dst;
            previousWidth = level.width;
            previousHeight = level.height;
        }
    }

    float SrgbToLinear(uint8_t value)
    {
        return DecodeTable()[value];
    }

    uint8_t LinearToSrgb(float linear)
    {
        return static_cast<uint8_t>(EncodeExact(linear) * 255.0f + 0.5f);
    }
}
