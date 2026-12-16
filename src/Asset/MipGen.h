#pragma once

// CPU 밉 생성 (RGBA8). 텍스처 업로드 경로 비교(결정 0019)의 CPU 쪽이다. GPU 쪽은 shaders/MipGen.hlsl이고 같은 필터를 쓴다.
//
// 필터: 2x2 박스. 다음 밉 크기는 max(1, 크기 / 2)다. 홀수 크기에서는 마지막 행·열을 한 번 더 읽는다 (가장자리 고정).
//   2의 거듭제곱이 아닌 크기에서는 정확한 박스 필터가 아니다 (Sponza는 모두 2의 거듭제곱이다).
// 색 공간: srgb면 RGB를 선형으로 풀어 평균한 뒤 다시 sRGB로 인코딩한다. 알파는 언제나 선형 평균이다.
//   반올림은 가장 가까운 값이다. GPU 쪽(UNORM UAV 쓰기)도 가장 가까운 값으로 반올림하므로 결과는 같거나 1 차이다.
// 알파 테스트 텍스처의 커버리지 보존은 하지 않는다 (먼 밉에서 잎이 얇아진다).

#include <cstdint>
#include <vector>

namespace Asset
{
    // 밉 0을 포함한 밉 수. floor(log2(max(width, height))) + 1.
    uint32_t MipCount(uint32_t width, uint32_t height);

    struct MipLevel
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t offset = 0; // MipChain::pixels 안의 바이트 오프셋. 행 사이 여백 없음 (rowPitch = width * 4)
    };

    // 밉 1부터 끝까지 (밉 0은 원본 이미지 그대로 쓴다). levels[i]는 밉 i + 1이다.
    struct MipChain
    {
        std::vector<MipLevel> levels;
        std::vector<uint8_t> pixels;
    };

    // src는 width * height * 4바이트 RGBA8 (행 사이 여백 없음). out은 먼저 비운다.
    // mipCount가 0이면 끝까지 만든다. 1이면 아무것도 만들지 않는다.
    void GenerateMipChain(const uint8_t* src, uint32_t width, uint32_t height, bool srgb, MipChain& out, uint32_t mipCount = 0);

    // sRGB 인코딩 값 ↔ 선형 값 (IEC 61966-2-1). 테스트와 GPU 결과 비교에 쓴다.
    float SrgbToLinear(uint8_t value);
    uint8_t LinearToSrgb(float linear);
}
