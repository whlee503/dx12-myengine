#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// 파서가 같은 데이터를 읽었는지 확인하는 요약. 각 파서가 같은 값을 내야 한다.
struct ParseSummary
{
    size_t meshes = 0;
    size_t primitives = 0;
    size_t materials = 0;
    size_t textures = 0;
    size_t images = 0;
    size_t accessors = 0;
    size_t vertices = 0;   // POSITION accessor count 합
    size_t indices = 0;    // indices accessor count 합
    size_t bufferBytes = 0;
    std::vector<std::string> imageUris;

    bool ok = false;
    std::string error;
};

// loadBuffers = false: JSON 파싱만. true: 외부 .bin까지 읽는다 (이미지 파일은 읽지 않는다).
ParseSummary ParseCgltf(const std::string& path, bool loadBuffers);
ParseSummary ParseFastgltf(const std::string& path, bool loadBuffers);
ParseSummary ParseTinygltf(const std::string& path); // tinygltf는 버퍼를 항상 읽는다

struct DecodedImage
{
    int width = 0;
    int height = 0;
    int sourceChannels = 0;
    std::vector<uint8_t> rgba; // RGBA8
    bool ok = false;
};

DecodedImage DecodeStb(const uint8_t* data, size_t size);

bool WicInit();
void WicShutdown();
// WIC는 스레드마다 CoInitializeEx(MTA)가 필요하다. 워커 스레드는 WicThreadInit/WicThreadShutdown을 부른다.
void WicThreadInit();
void WicThreadShutdown();
DecodedImage DecodeWic(const uint8_t* data, size_t size);
