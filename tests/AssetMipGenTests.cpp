// CPU 밉 생성 검사 (src/Asset/MipGen.h). 테스트 이름은 ASCII로 쓴다 (ctest 필터가 한글 이름을 깨뜨린다).

#include "Asset/MipGen.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <vector>

TEST_CASE("Asset mipgen: mip count")
{
    CHECK(Asset::MipCount(1, 1) == 1);
    CHECK(Asset::MipCount(4, 4) == 3);
    CHECK(Asset::MipCount(1024, 1024) == 11);
    CHECK(Asset::MipCount(1024, 512) == 11);
    CHECK(Asset::MipCount(5, 3) == 3);
}

TEST_CASE("Asset mipgen: level sizes and offsets")
{
    std::vector<uint8_t> src(5 * 3 * 4, 0);
    Asset::MipChain chain;
    Asset::GenerateMipChain(src.data(), 5, 3, false, chain);
    REQUIRE(chain.levels.size() == 2);
    CHECK(chain.levels[0].width == 2);
    CHECK(chain.levels[0].height == 1);
    CHECK(chain.levels[0].offset == 0);
    CHECK(chain.levels[1].width == 1);
    CHECK(chain.levels[1].height == 1);
    CHECK(chain.levels[1].offset == 2 * 1 * 4);
    CHECK(chain.pixels.size() == (2 + 1) * 4);

    Asset::GenerateMipChain(src.data(), 5, 3, false, chain, 1);
    CHECK(chain.levels.empty());
    CHECK(chain.pixels.empty());
}

TEST_CASE("Asset mipgen: linear box filter rounds to nearest")
{
    // 2x2 → 1x1. R: 0, 255, 0, 255 → 127.5 → 128. G: 10, 11, 12, 13 → 11.5 → 12. B: 1,1,1,2 → 1.25 → 1. A: 255.
    const std::vector<uint8_t> src = {
        0, 10, 1, 255, 255, 11, 1, 255,
        0, 12, 1, 255, 255, 13, 2, 255,
    };
    Asset::MipChain chain;
    Asset::GenerateMipChain(src.data(), 2, 2, false, chain);
    REQUIRE(chain.pixels.size() == 4);
    CHECK(chain.pixels[0] == 128);
    CHECK(chain.pixels[1] == 12);
    CHECK(chain.pixels[2] == 1);
    CHECK(chain.pixels[3] == 255);
}

TEST_CASE("Asset mipgen: srgb averages in linear space, alpha stays linear")
{
    // 검정과 흰색 반반 → 선형 0.5 → sRGB 188. 알파 0과 255 → 128 (선형 평균).
    const std::vector<uint8_t> src = {
        0, 0, 0, 0, 255, 255, 255, 255,
        255, 255, 255, 255, 0, 0, 0, 0,
    };
    Asset::MipChain chain;
    Asset::GenerateMipChain(src.data(), 2, 2, true, chain);
    REQUIRE(chain.pixels.size() == 4);
    CHECK(chain.pixels[0] == 188);
    CHECK(chain.pixels[1] == 188);
    CHECK(chain.pixels[2] == 188);
    CHECK(chain.pixels[3] == 128);

    // 왕복: 모든 sRGB 값이 선형으로 갔다 돌아오면 그대로다.
    for (uint32_t v = 0; v < 256; ++v)
    {
        CHECK(Asset::LinearToSrgb(Asset::SrgbToLinear(static_cast<uint8_t>(v))) == v);
    }
}

TEST_CASE("Asset mipgen: odd width clamps the last column")
{
    // 3x1 → 1x1: 열 0과 1의 평균 (열 2는 다음 밉 크기 1에서 쓰이지 않는다). 1x1 → 끝.
    const std::vector<uint8_t> src = {
        100, 0, 0, 255, 200, 0, 0, 255, 50, 0, 0, 255,
    };
    Asset::MipChain chain;
    Asset::GenerateMipChain(src.data(), 3, 1, false, chain);
    REQUIRE(chain.levels.size() == 1);
    CHECK(chain.pixels[0] == 150);
}
