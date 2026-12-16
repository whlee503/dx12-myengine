#include "Anim/Skinning.h"

#include "Math/Vector.h"

#include <cmath>

namespace Anim
{
    namespace
    {
        // 블렌드한 관절 행렬의 위 3개 행(3x3)과 평행 이동 행. 4번째 열은 쓰지 않는다 (아핀).
        struct Blended
        {
            Math::Vec3 r0, r1, r2, t;
        };

        Blended Blend(const Asset::SkinVertex& s, std::span<const Math::Mat4> palette)
        {
            Blended b{Math::Vec3::Zero(), Math::Vec3::Zero(), Math::Vec3::Zero(), Math::Vec3::Zero()};
            for (int k = 0; k < 4; ++k)
            {
                const float w = s.weights[k];
                if (w == 0.0f)
                    continue;
                const Math::Mat4& m = palette[s.joints[k]];
                b.r0 += Math::Vec3{m.m[0][0], m.m[0][1], m.m[0][2]} * w;
                b.r1 += Math::Vec3{m.m[1][0], m.m[1][1], m.m[1][2]} * w;
                b.r2 += Math::Vec3{m.m[2][0], m.m[2][1], m.m[2][2]} * w;
                b.t += Math::Vec3{m.m[3][0], m.m[3][1], m.m[3][2]} * w;
            }
            return b;
        }
    }

    void SkinVertices(std::span<const Asset::Vertex> bind, std::span<const Asset::SkinVertex> influences,
                      std::span<const Math::Mat4> palette, std::span<Asset::Vertex> out, NormalTransform normals)
    {
        const size_t count = bind.size();
        for (size_t i = 0; i < count; ++i)
        {
            const Asset::Vertex& v = bind[i];
            const Blended b = Blend(influences[i], palette);

            // 행 벡터: v * B = v.x * r0 + v.y * r1 + v.z * r2 (+ t)
            const Math::Vec3 p = b.r0 * v.position[0] + b.r1 * v.position[1] + b.r2 * v.position[2] + b.t;

            // cof(B)의 행: r1 x r2, r2 x r0, r0 x r1. B * cof(B)^T = det(B) I라서 n * cof(B) / det(B) = n * B^-T다.
            const Math::Vec3 c0 = Math::Cross(b.r1, b.r2);
            const float det = Math::Dot(b.r0, c0);
            const float handed = det < 0.0f ? -1.0f : 1.0f;
            Math::Vec3 n;
            if (normals == NormalTransform::InverseTranspose)
            {
                const Math::Vec3 c1 = Math::Cross(b.r2, b.r0);
                const Math::Vec3 c2 = Math::Cross(b.r0, b.r1);
                n = (c0 * v.normal[0] + c1 * v.normal[1] + c2 * v.normal[2]) * handed;
            }
            else
            {
                n = b.r0 * v.normal[0] + b.r1 * v.normal[1] + b.r2 * v.normal[2];
            }
            n = Math::Normalize(n);
            const Math::Vec3 t = Math::Normalize(b.r0 * v.tangent[0] + b.r1 * v.tangent[1] + b.r2 * v.tangent[2]);

            Asset::Vertex& o = out[i];
            o.position[0] = p.x;
            o.position[1] = p.y;
            o.position[2] = p.z;
            o.normal[0] = n.x;
            o.normal[1] = n.y;
            o.normal[2] = n.z;
            o.tangent[0] = t.x;
            o.tangent[1] = t.y;
            o.tangent[2] = t.z;
            o.tangent[3] = v.tangent[3] * handed;
            o.uv[0] = v.uv[0];
            o.uv[1] = v.uv[1];
        }
    }

    uint64_t SkinMesh(const Asset::Scene& scene, uint32_t mesh, std::span<const Math::Mat4> palette, std::span<Asset::Vertex> out,
                      NormalTransform normals)
    {
        uint64_t skinned = 0;
        const Asset::Mesh& m = scene.meshes[mesh];
        for (uint32_t p = 0; p < m.primitiveCount; ++p)
        {
            const Asset::Primitive& prim = scene.primitives[m.firstPrimitive + p];
            if (prim.firstSkinVertex < 0)
                continue;
            const std::span<const Asset::Vertex> bind(scene.vertices.data() + prim.baseVertex, prim.vertexCount);
            const std::span<const Asset::SkinVertex> skin(scene.skinVertices.data() + prim.firstSkinVertex, prim.vertexCount);
            SkinVertices(bind, skin, palette, out.subspan(prim.baseVertex, prim.vertexCount), normals);
            skinned += prim.vertexCount;
        }
        return skinned;
    }
}
