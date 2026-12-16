#include "Bench.h"

#include <fastgltf/core.hpp>
#include <fastgltf/types.hpp>

#include <variant>

ParseSummary ParseFastgltf(const std::string& path, bool loadBuffers)
{
    ParseSummary s;
    std::filesystem::path p(path);

    auto file = fastgltf::GltfDataBuffer::FromPath(p);
    if (file.error() != fastgltf::Error::None)
    {
        s.error = "GltfDataBuffer::FromPath";
        return s;
    }

    fastgltf::Parser parser;
    fastgltf::Options options = fastgltf::Options::None;
    if (loadBuffers)
        options |= fastgltf::Options::LoadExternalBuffers;

    auto asset = parser.loadGltf(file.get(), p.parent_path(), options);
    if (asset.error() != fastgltf::Error::None)
    {
        s.error = std::string(fastgltf::getErrorMessage(asset.error()));
        return s;
    }

    const fastgltf::Asset& a = asset.get();
    s.meshes = a.meshes.size();
    s.materials = a.materials.size();
    s.textures = a.textures.size();
    s.images = a.images.size();
    s.accessors = a.accessors.size();
    for (const auto& mesh : a.meshes)
    {
        s.primitives += mesh.primitives.size();
        for (const auto& prim : mesh.primitives)
        {
            if (auto it = prim.findAttribute("POSITION"); it != prim.attributes.end())
                s.vertices += a.accessors[it->accessorIndex].count;
            if (prim.indicesAccessor)
                s.indices += a.accessors[*prim.indicesAccessor].count;
        }
    }
    for (const auto& image : a.images)
    {
        if (const auto* uri = std::get_if<fastgltf::sources::URI>(&image.data))
            s.imageUris.push_back(std::string(uri->uri->string()));
        else
            s.imageUris.push_back("");
    }
    if (loadBuffers)
    {
        for (const auto& buffer : a.buffers)
        {
            if (std::holds_alternative<fastgltf::sources::Array>(buffer.data))
                s.bufferBytes += buffer.byteLength;
        }
    }
    s.ok = true;
    return s;
}
