#include "Bench.h"

#include <stb_image.h>

#include <cstring>

DecodedImage DecodeStb(const uint8_t* data, size_t size)
{
    DecodedImage out;
    int w = 0;
    int h = 0;
    int comp = 0;
    stbi_uc* pixels = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 4);
    if (!pixels)
        return out;
    out.width = w;
    out.height = h;
    out.sourceChannels = comp;
    out.rgba.resize(static_cast<size_t>(w) * h * 4);
    std::memcpy(out.rgba.data(), pixels, out.rgba.size());
    stbi_image_free(pixels);
    out.ok = true;
    return out;
}
