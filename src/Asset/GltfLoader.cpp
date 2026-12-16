// glTF 로더 본체: 파싱, 버퍼, primitive(정점·인덱스·스킨 정점 호출), 머티리얼, 이미지 읽기·디코드, 노드, 단계 시간.
// 스킨·애니메이션 읽기는 GltfLoaderSkin.cpp, 같이 쓰는 선언은 GltfLoaderInternal.h (결정 0068).

#include "Asset/GltfLoader.h"

#include "Asset/CoordinateConversion.h"
#include "Asset/GltfLoaderInternal.h"
#include "Asset/ImageDecoder.h"
#include "Asset/MeshUtil.h"
#include "Math/Transform.h"

#include <cgltf.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <thread>

namespace Asset
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        double MsBetween(Clock::time_point a, Clock::time_point b)
        {
            return std::chrono::duration<double, std::milli>(b - a).count();
        }

        std::string ToUtf8(const std::filesystem::path& p)
        {
            const std::u8string s = p.u8string();
            return std::string(reinterpret_cast<const char*>(s.data()), s.size());
        }

        std::filesystem::path FromUtf8(const char* s)
        {
            return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s)));
        }

        bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out)
        {
            std::ifstream f(path, std::ios::binary | std::ios::ate);
            if (!f)
                return false;
            const std::streamoff size = f.tellg();
            if (size < 0)
                return false;
            out.resize(static_cast<size_t>(size));
            f.seekg(0);
            return size == 0 || static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), size));
        }

        // cgltf의 파일 콜백. cgltf는 경로를 UTF-8 char*로 넘기고 기본 구현은 fopen(ANSI 코드 페이지)을 쓴다.
        // 한글 등 비ASCII 경로를 읽으려고 UTF-8 → wide 경로로 바꿔 읽는다.
        cgltf_result ReadFileCallback(const cgltf_memory_options*, const cgltf_file_options*, const char* path, cgltf_size* size,
                                      void** data)
        {
            std::ifstream f(FromUtf8(path), std::ios::binary | std::ios::ate);
            if (!f)
                return cgltf_result_file_not_found;
            const std::streamoff bytes = f.tellg();
            if (bytes < 0)
                return cgltf_result_io_error;
            // cgltf가 cgltf_free에서 ReleaseFileCallback으로 돌려준다. 중간 복사 없이 바로 읽는다.
            void* mem = std::malloc(bytes == 0 ? 1 : static_cast<size_t>(bytes));
            if (!mem)
                return cgltf_result_out_of_memory;
            f.seekg(0);
            if (bytes > 0 && !f.read(static_cast<char*>(mem), bytes))
            {
                std::free(mem);
                return cgltf_result_io_error;
            }
            *size = static_cast<cgltf_size>(bytes);
            *data = mem;
            return cgltf_result_success;
        }

        void ReleaseFileCallback(const cgltf_memory_options*, const cgltf_file_options*, void* data)
        {
            std::free(data);
        }

        const char* ResultText(cgltf_result r)
        {
            switch (r)
            {
            case cgltf_result_success: return "success";
            case cgltf_result_data_too_short: return "data_too_short";
            case cgltf_result_unknown_format: return "unknown_format";
            case cgltf_result_invalid_json: return "invalid_json";
            case cgltf_result_invalid_gltf: return "invalid_gltf";
            case cgltf_result_invalid_options: return "invalid_options";
            case cgltf_result_file_not_found: return "file_not_found";
            case cgltf_result_io_error: return "io_error";
            case cgltf_result_out_of_memory: return "out_of_memory";
            case cgltf_result_legacy_gltf: return "legacy_gltf";
            default: return "unknown";
            }
        }

        struct CgltfDataDeleter
        {
            void operator()(cgltf_data* d) const { cgltf_free(d); }
        };
        using CgltfDataPtr = std::unique_ptr<cgltf_data, CgltfDataDeleter>;

        // 스킨·애니메이션 읽기(GltfLoaderSkin.cpp)와 같이 쓰는 것. 본문의 이름을 바꾸지 않도록 가져온다 (결정 0048의 4번).
        using GltfLoaderInternal::IndexOf;
        using GltfLoaderInternal::LoadAnimations;
        using GltfLoaderInternal::LoadSkins;
        using GltfLoaderInternal::PrimitiveNotes;
        using GltfLoaderInternal::ReadSkinVertices;
        using GltfLoaderInternal::UnpackFloats;

        TextureRef ToTextureRef(const cgltf_data* data, const cgltf_texture_view& view, GltfLoadStats& stats,
                                const char* materialName, const char* slot)
        {
            TextureRef ref;
            ref.texture = IndexOf(data->textures, view.texture);
            ref.texCoord = static_cast<uint32_t>(std::max(0, view.texcoord));
            if (ref.texture >= 0 && ref.texCoord != 0)
            {
                stats.warnings.push_back(std::string("머티리얼 '") + materialName + "'의 " + slot +
                                         "가 TEXCOORD_" + std::to_string(ref.texCoord) + "를 쓴다. TEXCOORD_0만 읽는다");
            }
            if (ref.texture >= 0 && view.has_transform)
            {
                stats.warnings.push_back(std::string("머티리얼 '") + materialName + "'의 " + slot +
                                         "에 KHR_texture_transform이 있다. 무시한다");
            }
            return ref;
        }

        Filter ToFilter(cgltf_filter_type f)
        {
            switch (f)
            {
            case cgltf_filter_type_nearest:
            case cgltf_filter_type_nearest_mipmap_nearest:
            case cgltf_filter_type_nearest_mipmap_linear: return Filter::Nearest;
            default: return Filter::Linear;
            }
        }

        Wrap ToWrap(cgltf_wrap_mode w)
        {
            switch (w)
            {
            case cgltf_wrap_mode_mirrored_repeat: return Wrap::MirroredRepeat;
            case cgltf_wrap_mode_clamp_to_edge: return Wrap::ClampToEdge;
            default: return Wrap::Repeat;
            }
        }

        Sampler ToSampler(const cgltf_sampler& s)
        {
            Sampler out;
            out.magFilter = ToFilter(s.mag_filter);
            out.minFilter = ToFilter(s.min_filter);
            switch (s.min_filter)
            {
            case cgltf_filter_type_nearest:
            case cgltf_filter_type_linear: out.useMips = false; break;
            case cgltf_filter_type_nearest_mipmap_nearest:
            case cgltf_filter_type_linear_mipmap_nearest: out.mipFilter = Filter::Nearest; break;
            default: out.mipFilter = Filter::Linear; break;
            }
            out.wrapU = ToWrap(s.wrap_s);
            out.wrapV = ToWrap(s.wrap_t);
            return out;
        }

        const cgltf_accessor* FindAttribute(const cgltf_primitive& prim, cgltf_attribute_type type, cgltf_int index)
        {
            for (cgltf_size i = 0; i < prim.attributes_count; ++i)
            {
                if (prim.attributes[i].type == type && prim.attributes[i].index == index)
                    return prim.attributes[i].data;
            }
            return nullptr;
        }

        // 메시 하나의 primitive를 변환해 scene에 붙인다. 실패(필수 데이터 없음)면 건너뛰고 경고를 남긴다.
        void AppendPrimitive(const cgltf_data* data, const cgltf_mesh& mesh, const cgltf_primitive& prim, size_t primIndex,
                             const GltfLoadOptions& options, Scene& scene, GltfLoadStats& stats, PrimitiveNotes& notes)
        {
            const std::string where = std::string("메시 '") + (mesh.name ? mesh.name : "") + "' primitive " +
                                      std::to_string(primIndex);
            if (prim.type != cgltf_primitive_type_triangles)
            {
                stats.warnings.push_back(where + ": 삼각형 목록이 아니다 (mode " + std::to_string(int(prim.type)) + "). 건너뛴다");
                ++stats.skippedPrimitives;
                return;
            }
            const cgltf_accessor* posAcc = FindAttribute(prim, cgltf_attribute_type_position, 0);
            if (!posAcc || posAcc->count == 0)
            {
                stats.warnings.push_back(where + ": POSITION이 없다. 건너뛴다");
                ++stats.skippedPrimitives;
                return;
            }

            const size_t vertexCount = posAcc->count;
            std::vector<float> pos;
            std::vector<float> nrm;
            std::vector<float> tan;
            std::vector<float> uv;
            if (!UnpackFloats(posAcc, 3, vertexCount, pos))
            {
                stats.warnings.push_back(where + ": POSITION을 읽지 못했다. 건너뛴다");
                ++stats.skippedPrimitives;
                return;
            }
            const bool hasNormal = UnpackFloats(FindAttribute(prim, cgltf_attribute_type_normal, 0), 3, vertexCount, nrm);
            const bool hasTangent = UnpackFloats(FindAttribute(prim, cgltf_attribute_type_tangent, 0), 4, vertexCount, tan);
            const bool hasUv = UnpackFloats(FindAttribute(prim, cgltf_attribute_type_texcoord, 0), 2, vertexCount, uv);

            // 인덱스: 없으면 0, 1, 2, ... (glTF 명세의 비인덱스 그리기).
            std::vector<uint32_t> indices;
            if (prim.indices)
            {
                indices.resize(prim.indices->count);
                if (cgltf_accessor_unpack_indices(prim.indices, indices.data(), sizeof(uint32_t), indices.size()) !=
                    indices.size())
                {
                    stats.warnings.push_back(where + ": 인덱스를 읽지 못했다. 건너뛴다");
                    ++stats.skippedPrimitives;
                    return;
                }
            }
            else
            {
                indices.resize(vertexCount);
                for (size_t i = 0; i < vertexCount; ++i)
                    indices[i] = static_cast<uint32_t>(i);
            }
            if (indices.size() % 3 != 0)
            {
                stats.warnings.push_back(where + ": 인덱스 수가 3의 배수가 아니다. 남는 것을 버린다");
                indices.resize(indices.size() - indices.size() % 3);
            }
            for (uint32_t idx : indices)
            {
                if (idx >= vertexCount)
                {
                    stats.warnings.push_back(where + ": 인덱스가 정점 수를 넘는다. 건너뛴다");
                    ++stats.skippedPrimitives;
                    return;
                }
            }
            // 감기 순서: glTF는 바깥에서 반시계가 앞면, 엔진은 시계가 앞면이다. 좌표를 뒤집은 뒤
            // 같은 물리 삼각형이 화면에 반시계로 보이므로 두 번째와 세 번째 인덱스를 바꾼다.
            for (size_t t = 0; t < indices.size(); t += 3)
                std::swap(indices[t + 1], indices[t + 2]);

            Primitive out;
            out.baseVertex = static_cast<uint32_t>(scene.vertices.size());
            out.vertexCount = static_cast<uint32_t>(vertexCount);
            out.firstIndex = static_cast<uint32_t>(scene.indices.size());
            out.indexCount = static_cast<uint32_t>(indices.size());
            out.material = IndexOf(data->materials, prim.material);

            scene.vertices.resize(scene.vertices.size() + vertexCount);
            const std::span<Vertex> verts(scene.vertices.data() + out.baseVertex, vertexCount);
            for (size_t i = 0; i < vertexCount; ++i)
            {
                Vertex& v = verts[i];
                const Math::Vec3 p = ToEnginePoint(pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]);
                v.position[0] = p.x;
                v.position[1] = p.y;
                v.position[2] = p.z;
                out.bounds.Add(p);

                const Math::Vec3 n = hasNormal ? Math::Normalize(ToEnginePoint(nrm[i * 3], nrm[i * 3 + 1], nrm[i * 3 + 2]))
                                               : Math::Vec3::UnitY();
                v.normal[0] = n.x;
                v.normal[1] = n.y;
                v.normal[2] = n.z;

                const Math::Vec4 t = hasTangent ? ToEngineTangent(tan[i * 4], tan[i * 4 + 1], tan[i * 4 + 2], tan[i * 4 + 3])
                                                : Math::Vec4(1.0f, 0.0f, 0.0f, 1.0f);
                v.tangent[0] = t.x;
                v.tangent[1] = t.y;
                v.tangent[2] = t.z;
                v.tangent[3] = t.w < 0.0f ? -1.0f : 1.0f;

                v.uv[0] = hasUv ? uv[i * 2] : 0.0f;
                v.uv[1] = hasUv ? uv[i * 2 + 1] : 0.0f;
            }

            if (!hasNormal)
            {
                GenerateNormals(verts, indices);
                out.generatedNormals = true;
                ++stats.generatedNormalPrimitives;
            }
            if (!hasTangent && options.generateMissingTangents)
            {
                GenerateTangents(verts, indices);
                out.generatedTangents = true;
                ++stats.generatedTangentPrimitives;
            }

            // 스킨 정점 (별도 스트림). 실패하면 스킨 없는 primitive로 남기고 경고한다.
            if (FindAttribute(prim, cgltf_attribute_type_color, 0))
                ++notes.colorPrimitives;
            const cgltf_accessor* jointsAcc = FindAttribute(prim, cgltf_attribute_type_joints, 0);
            const cgltf_accessor* weightsAcc = FindAttribute(prim, cgltf_attribute_type_weights, 0);
            if (jointsAcc || weightsAcc)
            {
                std::vector<SkinVertex> skin;
                std::string why;
                if (ReadSkinVertices(jointsAcc, weightsAcc, vertexCount, skin, notes, why))
                {
                    out.firstSkinVertex = static_cast<int32_t>(scene.skinVertices.size());
                    scene.skinVertices.insert(scene.skinVertices.end(), skin.begin(), skin.end());
                    ++stats.skinnedPrimitives;
                }
                else
                {
                    stats.warnings.push_back(where + ": " + why + ". 스킨 없이 읽는다");
                }
            }
            if (FindAttribute(prim, cgltf_attribute_type_joints, 1) || FindAttribute(prim, cgltf_attribute_type_weights, 1))
                stats.warnings.push_back(where + ": JOINTS_1/WEIGHTS_1이 있다. 영향 4개(JOINTS_0/WEIGHTS_0)만 읽는다");

            scene.indices.insert(scene.indices.end(), indices.begin(), indices.end());
            scene.primitives.push_back(out);
        }

        // 노드의 TRS 필드 (없는 성분은 기본값). matrix 노드에는 쓰지 않는다.
        Math::Transform NodeTrs(const cgltf_node& node)
        {
            Math::Transform t;
            if (node.has_scale)
                t.scale = {node.scale[0], node.scale[1], node.scale[2]};
            if (node.has_rotation)
                t.rotation = ToEngineRotation(node.rotation[0], node.rotation[1], node.rotation[2], node.rotation[3]);
            if (node.has_translation)
                t.translation = ToEnginePoint(node.translation[0], node.translation[1], node.translation[2]);
            return t;
        }

        Math::Transform RestTransform(const cgltf_node& node, const Math::Mat4& local)
        {
            return node.has_matrix ? Math::Transform::FromMatrix(local) : NodeTrs(node);
        }

        Math::Mat4 LocalMatrix(const cgltf_node& node)
        {
            return node.has_matrix ? ToEngineMatrix(node.matrix) : NodeTrs(node).ToMatrix();
        }

        // 이미지 바이트를 메모리로 가져온다 (외부 파일, data URI, bufferView).
        bool GetImageBytes(const cgltf_options& cgOptions, const cgltf_image& image,
                           const std::filesystem::path& baseDir, std::vector<uint8_t>& out, std::string& error)
        {
            if (image.buffer_view)
            {
                const uint8_t* ptr = cgltf_buffer_view_data(image.buffer_view);
                if (!ptr)
                {
                    error = "bufferView 데이터가 없다";
                    return false;
                }
                out.assign(ptr, ptr + image.buffer_view->size);
                return true;
            }
            if (!image.uri)
            {
                error = "uri도 bufferView도 없다";
                return false;
            }
            if (std::strncmp(image.uri, "data:", 5) == 0)
            {
                const char* comma = std::strchr(image.uri, ',');
                if (!comma || comma - image.uri < 7 || std::strncmp(comma - 7, ";base64", 7) != 0)
                {
                    error = "base64가 아닌 data URI";
                    return false;
                }
                const char* b64 = comma + 1;
                const size_t len = std::strlen(b64);
                size_t padding = 0;
                if (len > 0 && b64[len - 1] == '=')
                    ++padding;
                if (len > 1 && b64[len - 2] == '=')
                    ++padding;
                const size_t size = len / 4 * 3 - padding;
                void* decoded = nullptr;
                if (cgltf_load_buffer_base64(&cgOptions, size, b64, &decoded) != cgltf_result_success)
                {
                    error = "data URI base64 디코드 실패";
                    return false;
                }
                out.assign(static_cast<uint8_t*>(decoded), static_cast<uint8_t*>(decoded) + size);
                std::free(decoded);
                return true;
            }
            std::string uri = image.uri;
            uri.resize(cgltf_decode_uri(uri.data())); // %20 등 퍼센트 인코딩을 푼다
            if (!ReadWholeFile(baseDir / FromUtf8(uri.c_str()), out))
            {
                error = "파일을 읽지 못했다: " + uri;
                return false;
            }
            return true;
        }

        bool LoadParsed(cgltf_data* data, const cgltf_options& cgOptions, const std::string& gltfPathUtf8,
                        const std::filesystem::path& baseDir, const GltfLoadOptions& options, Scene& scene,
                        GltfLoadStats& stats, std::string& error, Clock::time_point& phaseStart)
        {
            // --- 버퍼 -----------------------------------------------------------------
            cgltf_result r = cgltf_load_buffers(&cgOptions, data, gltfPathUtf8.c_str());
            if (r != cgltf_result_success)
            {
                error = std::string("cgltf_load_buffers: ") + ResultText(r);
                return false;
            }
            r = cgltf_validate(data);
            if (r != cgltf_result_success)
            {
                error = std::string("cgltf_validate: ") + ResultText(r);
                return false;
            }
            Clock::time_point now = Clock::now();
            stats.timings.buffersMs = MsBetween(phaseStart, now);
            phaseStart = now;

            // --- 메시 -----------------------------------------------------------------
            PrimitiveNotes notes;
            scene.meshes.resize(data->meshes_count);
            for (cgltf_size m = 0; m < data->meshes_count; ++m)
            {
                const cgltf_mesh& mesh = data->meshes[m];
                Mesh& out = scene.meshes[m];
                out.name = mesh.name ? mesh.name : "";
                out.firstPrimitive = static_cast<uint32_t>(scene.primitives.size());
                for (cgltf_size p = 0; p < mesh.primitives_count; ++p)
                    AppendPrimitive(data, mesh, mesh.primitives[p], p, options, scene, stats, notes);
                out.primitiveCount = static_cast<uint32_t>(scene.primitives.size()) - out.firstPrimitive;
            }
            if (notes.colorPrimitives)
                stats.warnings.push_back("COLOR_0이 있는 primitive " + std::to_string(notes.colorPrimitives) +
                                         "개. 정점 색은 읽지 않는다 (머티리얼 색에 곱하지 않음)");
            if (notes.renormalizedSkinVertices)
                stats.warnings.push_back("WEIGHTS_0 합이 1에서 1e-3 넘게 벗어난 정점 " +
                                         std::to_string(notes.renormalizedSkinVertices) + "개. 합 1로 다시 나눴다");
            if (notes.zeroWeightSkinVertices)
                stats.warnings.push_back("WEIGHTS_0가 모두 0인 정점 " + std::to_string(notes.zeroWeightSkinVertices) +
                                         "개. 첫 관절에 가중치 1을 줬다");

            // --- 샘플러, 텍스처 ------------------------------------------------------------
            scene.samplers.resize(data->samplers_count);
            for (cgltf_size i = 0; i < data->samplers_count; ++i)
                scene.samplers[i] = ToSampler(data->samplers[i]);

            scene.textures.resize(data->textures_count);
            for (cgltf_size i = 0; i < data->textures_count; ++i)
            {
                const cgltf_texture& t = data->textures[i];
                scene.textures[i].image = IndexOf(data->images, t.image);
                scene.textures[i].sampler = IndexOf(data->samplers, t.sampler);
                if (!t.image)
                    stats.warnings.push_back("텍스처 " + std::to_string(i) + "에 source 이미지가 없다 (확장 전용 이미지는 읽지 않는다)");
            }

            scene.images.resize(data->images_count);
            for (cgltf_size i = 0; i < data->images_count; ++i)
            {
                const cgltf_image& img = data->images[i];
                Image& out = scene.images[i];
                out.uri = (img.uri && std::strncmp(img.uri, "data:", 5) != 0) ? img.uri : "";
                out.name = img.name ? img.name : out.uri;
            }

            // --- 머티리얼 -------------------------------------------------------------------
            scene.materials.resize(data->materials_count);
            auto markUsage = [&](const TextureRef& ref, uint32_t usage) {
                if (ref.texture < 0)
                    return;
                const int32_t image = scene.textures[static_cast<size_t>(ref.texture)].image;
                if (image >= 0)
                    scene.images[static_cast<size_t>(image)].usage |= usage;
            };
            for (cgltf_size i = 0; i < data->materials_count; ++i)
            {
                const cgltf_material& src = data->materials[i];
                Material& mat = scene.materials[i];
                const char* name = src.name ? src.name : "";
                mat.name = name;
                if (src.has_pbr_metallic_roughness)
                {
                    const cgltf_pbr_metallic_roughness& pbr = src.pbr_metallic_roughness;
                    std::copy(pbr.base_color_factor, pbr.base_color_factor + 4, mat.baseColorFactor);
                    mat.metallicFactor = pbr.metallic_factor;
                    mat.roughnessFactor = pbr.roughness_factor;
                    mat.baseColorTexture = ToTextureRef(data, pbr.base_color_texture, stats, name, "baseColorTexture");
                    mat.metallicRoughnessTexture =
                        ToTextureRef(data, pbr.metallic_roughness_texture, stats, name, "metallicRoughnessTexture");
                }
                mat.normalTexture = ToTextureRef(data, src.normal_texture, stats, name, "normalTexture");
                mat.normalScale = src.normal_texture.texture ? src.normal_texture.scale : 1.0f;
                mat.occlusionTexture = ToTextureRef(data, src.occlusion_texture, stats, name, "occlusionTexture");
                mat.occlusionStrength = src.occlusion_texture.texture ? src.occlusion_texture.scale : 1.0f;
                mat.emissiveTexture = ToTextureRef(data, src.emissive_texture, stats, name, "emissiveTexture");
                std::copy(src.emissive_factor, src.emissive_factor + 3, mat.emissiveFactor);
                switch (src.alpha_mode)
                {
                case cgltf_alpha_mode_mask: mat.alphaMode = AlphaMode::Mask; break;
                case cgltf_alpha_mode_blend: mat.alphaMode = AlphaMode::Blend; break;
                default: mat.alphaMode = AlphaMode::Opaque; break;
                }
                mat.alphaCutoff = src.alpha_cutoff;
                mat.doubleSided = src.double_sided != 0;

                markUsage(mat.baseColorTexture, ImageUsage_BaseColor);
                markUsage(mat.emissiveTexture, ImageUsage_Emissive);
                markUsage(mat.normalTexture, ImageUsage_Normal);
                markUsage(mat.metallicRoughnessTexture, ImageUsage_MetallicRoughness);
                markUsage(mat.occlusionTexture, ImageUsage_Occlusion);
            }
            for (Image& img : scene.images)
            {
                const uint32_t srgbUsage = ImageUsage_BaseColor | ImageUsage_Emissive;
                const uint32_t linearUsage = ImageUsage_Normal | ImageUsage_MetallicRoughness | ImageUsage_Occlusion;
                img.srgb = (img.usage & srgbUsage) != 0;
                if ((img.usage & srgbUsage) && (img.usage & linearUsage))
                {
                    ++stats.mixedColorSpaceImages;
                    stats.warnings.push_back("이미지 '" + img.name + "'를 sRGB 슬롯과 선형 슬롯이 함께 참조한다");
                }
            }

            // --- 노드 -----------------------------------------------------------------------
            scene.nodes.resize(data->nodes_count);
            for (cgltf_size i = 0; i < data->nodes_count; ++i)
            {
                const cgltf_node& src = data->nodes[i];
                Node& node = scene.nodes[i];
                node.name = src.name ? src.name : "";
                node.parent = IndexOf(data->nodes, src.parent);
                node.mesh = IndexOf(data->meshes, src.mesh);
                node.skin = IndexOf(data->skins, src.skin);
                node.local = LocalMatrix(src);
                node.rest = RestTransform(src, node.local);
                node.hasMatrix = src.has_matrix != 0;
            }
            // 루트부터 내려가며 world = local * parent.world (행 벡터: local을 먼저 적용).
            std::vector<uint32_t> stack;
            for (cgltf_size i = 0; i < data->nodes_count; ++i)
            {
                if (data->nodes[i].parent)
                    continue;
                scene.nodes[i].world = scene.nodes[i].local;
                stack.push_back(static_cast<uint32_t>(i));
                while (!stack.empty())
                {
                    const uint32_t n = stack.back();
                    stack.pop_back();
                    const cgltf_node& src = data->nodes[n];
                    for (cgltf_size c = 0; c < src.children_count; ++c)
                    {
                        const uint32_t child = static_cast<uint32_t>(IndexOf(data->nodes, src.children[c]));
                        scene.nodes[child].world = scene.nodes[child].local * scene.nodes[n].world;
                        stack.push_back(child);
                    }
                }
            }

            LoadSkins(data, scene, stats);
            LoadAnimations(data, scene, stats);

            // 기본 씬(scene, 없으면 scenes[0], 씬이 없으면 모든 루트)에 속한 메시 노드.
            const cgltf_scene* defaultScene = data->scene ? data->scene : (data->scenes_count ? &data->scenes[0] : nullptr);
            std::vector<uint32_t> roots;
            if (defaultScene)
            {
                for (cgltf_size i = 0; i < defaultScene->nodes_count; ++i)
                    roots.push_back(static_cast<uint32_t>(IndexOf(data->nodes, defaultScene->nodes[i])));
            }
            else
            {
                for (cgltf_size i = 0; i < data->nodes_count; ++i)
                    if (!data->nodes[i].parent)
                        roots.push_back(static_cast<uint32_t>(i));
            }
            stack = roots;
            std::reverse(stack.begin(), stack.end());
            while (!stack.empty())
            {
                const uint32_t n = stack.back();
                stack.pop_back();
                const Node& node = scene.nodes[n];
                if (node.mesh >= 0)
                {
                    scene.meshNodes.push_back(n);
                    const Mesh& mesh = scene.meshes[static_cast<size_t>(node.mesh)];
                    for (uint32_t p = 0; p < mesh.primitiveCount; ++p)
                    {
                        const Bounds& b = scene.primitives[mesh.firstPrimitive + p].bounds;
                        if (!b.IsValid())
                            continue;
                        for (int corner = 0; corner < 8; ++corner)
                        {
                            const Math::Vec3 c{(corner & 1) ? b.max.x : b.min.x, (corner & 2) ? b.max.y : b.min.y,
                                               (corner & 4) ? b.max.z : b.min.z};
                            scene.worldBounds.Add(node.world.TransformPoint(c));
                        }
                    }
                }
                const cgltf_node& src = data->nodes[n];
                for (cgltf_size c = src.children_count; c > 0; --c)
                    stack.push_back(static_cast<uint32_t>(IndexOf(data->nodes, src.children[c - 1])));
            }

            now = Clock::now();
            stats.timings.sceneMs = MsBetween(phaseStart, now);
            phaseStart = now;

            // --- 이미지 읽기 ------------------------------------------------------------------
            std::vector<std::vector<uint8_t>> encoded(data->images_count);
            for (cgltf_size i = 0; i < data->images_count; ++i)
            {
                std::string imgError;
                if (!GetImageBytes(cgOptions, data->images[i], baseDir, encoded[i], imgError))
                {
                    error = "이미지 " + std::to_string(i) + " ('" + scene.images[i].name + "'): " + imgError;
                    return false;
                }
                scene.images[i].encodedBytes = encoded[i].size();
            }
            now = Clock::now();
            stats.timings.imageReadMs = MsBetween(phaseStart, now);
            phaseStart = now;

            // --- 이미지 디코드 ---------------------------------------------------------------
            // 스레드마다 WIC 디코더 하나. 이미지 인덱스를 원자 카운터로 나눠 가진다. 결과는 스레드 수와 관계없이 같다.
            const size_t imageCount = encoded.size();
            uint32_t threads = options.decodeThreads ? options.decodeThreads : std::max(1u, std::thread::hardware_concurrency());
            threads = static_cast<uint32_t>(std::min<size_t>(threads, std::max<size_t>(imageCount, 1)));
            stats.decodeThreads = options.decodeImages ? threads : 0;
            if (options.decodeImages && imageCount > 0)
            {
                std::atomic<size_t> next{0};
                std::vector<std::string> errors(imageCount);
                auto worker = [&] {
                    WicImageDecoder decoder;
                    for (size_t i = next++; i < imageCount; i = next++)
                    {
                        if (!decoder.IsValid())
                        {
                            errors[i] = decoder.InitError();
                            continue;
                        }
                        DecodedImage decoded;
                        if (!decoder.DecodeRgba8(encoded[i].data(), encoded[i].size(), decoded, errors[i]))
                            continue;
                        Image& img = scene.images[i];
                        img.width = decoded.width;
                        img.height = decoded.height;
                        img.sourceChannels = decoded.sourceChannels;
                        img.format = PixelFormat::RGBA8;
                        img.pixels = std::move(decoded.pixels);
                    }
                };
                std::vector<std::thread> pool;
                for (uint32_t t = 0; t < threads; ++t)
                    pool.emplace_back(worker);
                for (auto& t : pool)
                    t.join();
                for (size_t i = 0; i < imageCount; ++i)
                {
                    if (!errors[i].empty())
                    {
                        error = "이미지 " + std::to_string(i) + " ('" + scene.images[i].name + "') 디코드: " + errors[i];
                        return false;
                    }
                }
            }
            now = Clock::now();
            stats.timings.imageDecodeMs = MsBetween(phaseStart, now);
            phaseStart = now;
            return true;
        }

        void FillCounts(const Scene& scene, GltfLoadStats& stats)
        {
            stats.meshes = static_cast<uint32_t>(scene.meshes.size());
            stats.primitives = static_cast<uint32_t>(scene.primitives.size());
            stats.materials = static_cast<uint32_t>(scene.materials.size());
            stats.textures = static_cast<uint32_t>(scene.textures.size());
            stats.samplers = static_cast<uint32_t>(scene.samplers.size());
            stats.images = static_cast<uint32_t>(scene.images.size());
            stats.nodes = static_cast<uint32_t>(scene.nodes.size());
            stats.skins = static_cast<uint32_t>(scene.skins.size());
            stats.animations = static_cast<uint32_t>(scene.animations.size());
            stats.skinVertices = scene.skinVertices.size();
            stats.skinVertexBytes = scene.skinVertices.size() * sizeof(SkinVertex);
            stats.animationKeyBytes = 0;
            for (const Animation& a : scene.animations)
                for (const AnimationChannel& c : a.channels)
                    stats.animationKeyBytes += (c.times.size() + c.values.size()) * sizeof(float);
            stats.vertices = scene.vertices.size();
            stats.indices = scene.indices.size();
            stats.vertexBytes = scene.vertices.size() * sizeof(Vertex);
            stats.indexBytes = scene.indices.size() * sizeof(uint32_t);
            stats.imageEncodedBytes = 0;
            stats.imagePixelBytes = 0;
            for (const Image& img : scene.images)
            {
                stats.imageEncodedBytes += img.encodedBytes;
                stats.imagePixelBytes += img.pixels.size();
            }
        }

        cgltf_options MakeCgltfOptions()
        {
            cgltf_options o{};
            o.file.read = ReadFileCallback;
            o.file.release = ReleaseFileCallback;
            return o;
        }

        bool LoadCommon(const void* bytes, size_t size, const std::filesystem::path* filePath, const std::filesystem::path& baseDir,
                        const GltfLoadOptions& options, Scene& out, GltfLoadStats& stats, std::string& error)
        {
            out = Scene{};
            stats = GltfLoadStats{};
            const Clock::time_point start = Clock::now();
            Clock::time_point phaseStart = start;

            const cgltf_options cgOptions = MakeCgltfOptions();
            cgltf_data* raw = nullptr;
            std::string gltfPathUtf8;
            cgltf_result r;
            if (filePath)
            {
                gltfPathUtf8 = ToUtf8(*filePath);
                r = cgltf_parse_file(&cgOptions, gltfPathUtf8.c_str(), &raw);
            }
            else
            {
                // cgltf_load_buffers는 이 경로의 폴더를 상대 URI의 기준으로 쓴다. 파일 이름은 쓰지 않는다.
                gltfPathUtf8 = ToUtf8(baseDir / "memory.gltf");
                r = cgltf_parse(&cgOptions, bytes, size, &raw);
            }
            CgltfDataPtr data(raw);
            if (r != cgltf_result_success)
            {
                error = std::string("cgltf_parse: ") + ResultText(r);
                return false;
            }
            Clock::time_point now = Clock::now();
            stats.timings.parseMs = MsBetween(phaseStart, now);
            phaseStart = now;

            const bool ok = LoadParsed(data.get(), cgOptions, gltfPathUtf8, baseDir, options, out, stats, error, phaseStart);
            FillCounts(out, stats);
            stats.timings.totalMs = MsBetween(start, Clock::now());
            return ok;
        }
    }

    bool LoadGltfFile(const std::filesystem::path& path, const GltfLoadOptions& options, Scene& out, GltfLoadStats& stats,
                      std::string& error)
    {
        return LoadCommon(nullptr, 0, &path, path.parent_path(), options, out, stats, error);
    }

    bool LoadGltfMemory(const void* data, size_t size, const std::filesystem::path& baseDir, const GltfLoadOptions& options,
                        Scene& out, GltfLoadStats& stats, std::string& error)
    {
        return LoadCommon(data, size, nullptr, baseDir, options, out, stats, error);
    }
}
