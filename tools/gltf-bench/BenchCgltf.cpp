#include "Bench.h"

#include <cgltf.h>

ParseSummary ParseCgltf(const std::string& path, bool loadBuffers)
{
    ParseSummary s;
    cgltf_options options{};
    cgltf_data* data = nullptr;
    if (cgltf_parse_file(&options, path.c_str(), &data) != cgltf_result_success)
    {
        s.error = "cgltf_parse_file";
        return s;
    }
    if (loadBuffers && cgltf_load_buffers(&options, data, path.c_str()) != cgltf_result_success)
    {
        s.error = "cgltf_load_buffers";
        cgltf_free(data);
        return s;
    }

    s.meshes = data->meshes_count;
    s.materials = data->materials_count;
    s.textures = data->textures_count;
    s.images = data->images_count;
    s.accessors = data->accessors_count;
    for (cgltf_size m = 0; m < data->meshes_count; ++m)
    {
        const cgltf_mesh& mesh = data->meshes[m];
        s.primitives += mesh.primitives_count;
        for (cgltf_size p = 0; p < mesh.primitives_count; ++p)
        {
            const cgltf_primitive& prim = mesh.primitives[p];
            for (cgltf_size a = 0; a < prim.attributes_count; ++a)
            {
                if (prim.attributes[a].type == cgltf_attribute_type_position)
                    s.vertices += prim.attributes[a].data->count;
            }
            if (prim.indices)
                s.indices += prim.indices->count;
        }
    }
    for (cgltf_size i = 0; i < data->images_count; ++i)
        s.imageUris.push_back(data->images[i].uri ? data->images[i].uri : "");
    if (loadBuffers)
    {
        for (cgltf_size b = 0; b < data->buffers_count; ++b)
            s.bufferBytes += data->buffers[b].data ? data->buffers[b].size : 0;
    }
    cgltf_free(data);
    s.ok = true;
    return s;
}
