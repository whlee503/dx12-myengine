#include "Bench.h"

#include <tiny_gltf.h>

namespace
{
    // 이미지 바이트는 받기만 하고 디코드하지 않는다 (디코드는 BenchStb, BenchWic에서 따로 잰다).
    bool SkipImage(tinygltf::Image*, const int, std::string*, std::string*, int, int, const unsigned char*, int, void*)
    {
        return true;
    }
}

ParseSummary ParseTinygltf(const std::string& path)
{
    ParseSummary s;
    tinygltf::TinyGLTF loader;
    loader.SetImageLoader(SkipImage, nullptr);
    tinygltf::Model model;
    std::string err;
    std::string warn;
    if (!loader.LoadASCIIFromFile(&model, &err, &warn, path))
    {
        s.error = err;
        return s;
    }

    s.meshes = model.meshes.size();
    s.materials = model.materials.size();
    s.textures = model.textures.size();
    s.images = model.images.size();
    s.accessors = model.accessors.size();
    for (const auto& mesh : model.meshes)
    {
        s.primitives += mesh.primitives.size();
        for (const auto& prim : mesh.primitives)
        {
            if (auto it = prim.attributes.find("POSITION"); it != prim.attributes.end())
                s.vertices += model.accessors[it->second].count;
            if (prim.indices >= 0)
                s.indices += model.accessors[prim.indices].count;
        }
    }
    for (const auto& image : model.images)
        s.imageUris.push_back(image.uri);
    for (const auto& buffer : model.buffers)
        s.bufferBytes += buffer.data.size();
    s.ok = true;
    return s;
}
