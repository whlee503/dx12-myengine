// glTF 로더의 스킨·애니메이션 부분 (M10-1, 결정 0068): ReadSkinVertices, LoadSkins, LoadAnimations.
// 파싱, primitive, 머티리얼, 이미지, 노드는 GltfLoader.cpp에 있다. 같이 쓰는 선언은 GltfLoaderInternal.h.

#include "Asset/GltfLoaderInternal.h"

#include "Asset/CoordinateConversion.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Asset::GltfLoaderInternal
{
    bool ReadSkinVertices(const cgltf_accessor* jointsAcc, const cgltf_accessor* weightsAcc, size_t vertexCount,
                          std::vector<SkinVertex>& out, PrimitiveNotes& notes, std::string& why)
    {
        if (!jointsAcc || !weightsAcc)
        {
            why = "JOINTS_0와 WEIGHTS_0 중 하나만 있다";
            return false;
        }
        if (jointsAcc->type != cgltf_type_vec4 || jointsAcc->count != vertexCount)
        {
            why = "JOINTS_0가 정점 수만큼의 VEC4가 아니다";
            return false;
        }
        std::vector<float> w;
        if (!UnpackFloats(weightsAcc, 4, vertexCount, w))
        {
            why = "WEIGHTS_0를 읽지 못했다";
            return false;
        }
        out.resize(vertexCount);
        for (size_t i = 0; i < vertexCount; ++i)
        {
            cgltf_uint j[4] = {};
            if (!cgltf_accessor_read_uint(jointsAcc, i, j, 4))
            {
                why = "JOINTS_0를 읽지 못했다";
                return false;
            }
            float wk[4];
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
            {
                if (j[k] > 0xFFFFu)
                {
                    why = "JOINTS_0 값이 65535를 넘는다";
                    return false;
                }
                wk[k] = std::max(0.0f, w[i * 4 + k]);
                sum += wk[k];
            }
            SkinVertex& s = out[i];
            if (sum <= 1e-8f)
            {
                ++notes.zeroWeightSkinVertices;
                s = SkinVertex{{static_cast<uint16_t>(j[0]), 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f}};
                continue;
            }
            if (std::fabs(sum - 1.0f) > 1e-3f)
                ++notes.renormalizedSkinVertices;
            for (int k = 0; k < 4; ++k)
            {
                s.weights[k] = wk[k] / sum;
                s.joints[k] = s.weights[k] > 0.0f ? static_cast<uint16_t>(j[k]) : uint16_t{0};
            }
        }
        return true;
    }

    void LoadSkins(const cgltf_data* data, Scene& scene, GltfLoadStats& stats)
    {
        scene.skins.resize(data->skins_count);
        for (cgltf_size i = 0; i < data->skins_count; ++i)
        {
            const cgltf_skin& src = data->skins[i];
            Skin& skin = scene.skins[i];
            skin.name = src.name ? src.name : "";
            skin.skeleton = IndexOf(data->nodes, src.skeleton);
            skin.joints.resize(src.joints_count);
            skin.inverseBind.assign(src.joints_count, Math::Mat4::Identity());
            for (cgltf_size j = 0; j < src.joints_count; ++j)
            {
                skin.joints[j] = static_cast<uint32_t>(IndexOf(data->nodes, src.joints[j]));
                float m[16];
                if (src.inverse_bind_matrices && cgltf_accessor_read_float(src.inverse_bind_matrices, j, m, 16))
                    skin.inverseBind[j] = ToEngineMatrix(m);
            }
            stats.joints += static_cast<uint32_t>(src.joints_count);
        }

        // 스킨드 노드의 메시가 그 스킨의 관절 수를 넘는 인덱스를 쓰면 그 영향을 0으로 두고 다시 나눈다.
        for (cgltf_size n = 0; n < data->nodes_count; ++n)
        {
            const Node& node = scene.nodes[n];
            if (node.skin < 0 || node.mesh < 0)
                continue;
            const size_t jointCount = scene.skins[static_cast<size_t>(node.skin)].joints.size();
            const Mesh& mesh = scene.meshes[static_cast<size_t>(node.mesh)];
            uint64_t fixed = 0;
            for (uint32_t p = 0; p < mesh.primitiveCount; ++p)
            {
                const Primitive& prim = scene.primitives[mesh.firstPrimitive + p];
                if (prim.firstSkinVertex < 0)
                    continue;
                for (uint32_t v = 0; v < prim.vertexCount; ++v)
                {
                    SkinVertex& s = scene.skinVertices[static_cast<size_t>(prim.firstSkinVertex) + v];
                    bool bad = false;
                    float sum = 0.0f;
                    for (int k = 0; k < 4; ++k)
                    {
                        if (s.joints[k] >= jointCount)
                        {
                            s.joints[k] = 0;
                            s.weights[k] = 0.0f;
                            bad = true;
                        }
                        sum += s.weights[k];
                    }
                    if (!bad)
                        continue;
                    ++fixed;
                    for (int k = 0; k < 4; ++k)
                        s.weights[k] = sum > 0.0f ? s.weights[k] / sum : (k == 0 ? 1.0f : 0.0f);
                }
            }
            if (fixed)
                stats.warnings.push_back("노드 '" + node.name + "': 스킨 관절 수(" + std::to_string(jointCount) +
                                         ")를 넘는 JOINTS_0 값이 있는 정점 " + std::to_string(fixed) + "개. 그 영향을 버렸다");
        }
    }

    void LoadAnimations(const cgltf_data* data, Scene& scene, GltfLoadStats& stats)
    {
        scene.animations.resize(data->animations_count);
        for (cgltf_size a = 0; a < data->animations_count; ++a)
        {
            const cgltf_animation& src = data->animations[a];
            Animation& anim = scene.animations[a];
            anim.name = src.name ? src.name : ("animation " + std::to_string(a));
            uint32_t cubic = 0;
            uint32_t weightsChannels = 0;
            uint32_t badChannels = 0;
            float start = std::numeric_limits<float>::max();
            float end = std::numeric_limits<float>::lowest();
            for (cgltf_size c = 0; c < src.channels_count; ++c)
            {
                const cgltf_animation_channel& ch = src.channels[c];
                AnimationChannel out;
                switch (ch.target_path)
                {
                case cgltf_animation_path_type_translation: out.path = AnimationPath::Translation; break;
                case cgltf_animation_path_type_rotation: out.path = AnimationPath::Rotation; break;
                case cgltf_animation_path_type_scale: out.path = AnimationPath::Scale; break;
                case cgltf_animation_path_type_weights:
                    ++weightsChannels;
                    ++stats.skippedAnimationChannels;
                    continue;
                default:
                    ++badChannels;
                    ++stats.skippedAnimationChannels;
                    continue;
                }
                const cgltf_animation_sampler* sampler = ch.sampler;
                if (!ch.target_node || !sampler || !sampler->input || !sampler->output || sampler->input->count == 0)
                {
                    ++badChannels;
                    ++stats.skippedAnimationChannels;
                    continue;
                }
                out.node = static_cast<uint32_t>(IndexOf(data->nodes, ch.target_node));
                const size_t keys = sampler->input->count;
                const size_t comps = out.path == AnimationPath::Rotation ? 4 : 3;
                const bool isCubic = sampler->interpolation == cgltf_interpolation_type_cubic_spline;
                out.interpolation = sampler->interpolation == cgltf_interpolation_type_step ? AnimationInterpolation::Step
                                                                                             : AnimationInterpolation::Linear;
                std::vector<float> raw;
                if (!UnpackFloats(sampler->input, 1, keys, out.times) ||
                    !UnpackFloats(sampler->output, comps, isCubic ? keys * 3 : keys, raw))
                {
                    ++badChannels;
                    ++stats.skippedAnimationChannels;
                    continue;
                }
                bool increasing = true;
                for (size_t k = 1; k < keys; ++k)
                    increasing = increasing && out.times[k] > out.times[k - 1];
                if (!increasing)
                {
                    ++badChannels;
                    ++stats.skippedAnimationChannels;
                    continue;
                }
                cubic += isCubic ? 1 : 0;
                out.values.resize(keys * comps);
                for (size_t k = 0; k < keys; ++k)
                {
                    // CUBICSPLINE은 키마다 (in-tangent, 값, out-tangent)다. 값만 쓴다.
                    const float* v = raw.data() + (isCubic ? (k * 3 + 1) : k) * comps;
                    float* o = out.values.data() + k * comps;
                    if (out.path == AnimationPath::Translation)
                    {
                        const Math::Vec3 p = ToEnginePoint(v[0], v[1], v[2]);
                        o[0] = p.x;
                        o[1] = p.y;
                        o[2] = p.z;
                    }
                    else if (out.path == AnimationPath::Rotation)
                    {
                        const Math::Quat q = ToEngineRotation(v[0], v[1], v[2], v[3]).Normalized();
                        o[0] = q.x;
                        o[1] = q.y;
                        o[2] = q.z;
                        o[3] = q.w;
                    }
                    else
                    {
                        o[0] = v[0];
                        o[1] = v[1];
                        o[2] = v[2];
                    }
                }
                start = std::min(start, out.times.front());
                end = std::max(end, out.times.back());
                anim.channels.push_back(std::move(out));
                ++stats.animationChannels;
            }
            if (!anim.channels.empty())
            {
                anim.startTime = start;
                anim.endTime = end;
            }
            const std::string where = "애니메이션 '" + anim.name + "': ";
            if (cubic)
                stats.warnings.push_back(where + "CUBICSPLINE 채널 " + std::to_string(cubic) + "개를 키 값만 Linear로 읽었다");
            if (weightsChannels)
                stats.warnings.push_back(where + "morph target weights 채널 " + std::to_string(weightsChannels) + "개를 건너뛰었다");
            if (badChannels)
                stats.warnings.push_back(where + "읽지 못한 채널 " + std::to_string(badChannels) +
                                         "개를 건너뛰었다 (대상 노드나 키가 없거나, 시간이 증가하지 않거나, 값 수가 맞지 않음)");
        }
    }
}
