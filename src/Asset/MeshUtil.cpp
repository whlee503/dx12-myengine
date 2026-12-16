#include "Asset/MeshUtil.h"

#include <cmath>
#include <vector>

namespace Asset
{
    namespace
    {
        Math::Vec3 Load3(const float v[3]) { return {v[0], v[1], v[2]}; }

        void Store3(float out[3], const Math::Vec3& v)
        {
            out[0] = v.x;
            out[1] = v.y;
            out[2] = v.z;
        }

        // n에 수직인 임의의 단위 벡터.
        Math::Vec3 AnyPerpendicular(const Math::Vec3& n)
        {
            const Math::Vec3 axis = std::fabs(n.x) < 0.9f ? Math::Vec3::UnitX() : Math::Vec3::UnitY();
            return Math::Normalize(Math::Cross(n, axis));
        }
    }

    void GenerateNormals(std::span<Vertex> vertices, std::span<const uint32_t> indices)
    {
        std::vector<Math::Vec3> sum(vertices.size(), Math::Vec3::Zero());
        for (size_t t = 0; t + 2 < indices.size(); t += 3)
        {
            const uint32_t i0 = indices[t];
            const uint32_t i1 = indices[t + 1];
            const uint32_t i2 = indices[t + 2];
            const Math::Vec3 p0 = Load3(vertices[i0].position);
            const Math::Vec3 face = Math::Cross(Load3(vertices[i1].position) - p0, Load3(vertices[i2].position) - p0);
            // 정규화하지 않고 더한다: 길이가 삼각형 면적의 2배라 면적 가중이 된다.
            sum[i0] += face;
            sum[i1] += face;
            sum[i2] += face;
        }
        for (size_t i = 0; i < vertices.size(); ++i)
        {
            Math::Vec3 n = Math::Normalize(sum[i]);
            if (Math::LengthSquared(n) == 0.0f)
                n = Math::Vec3::UnitY();
            Store3(vertices[i].normal, n);
        }
    }

    void GenerateTangents(std::span<Vertex> vertices, std::span<const uint32_t> indices)
    {
        std::vector<Math::Vec3> dPdu(vertices.size(), Math::Vec3::Zero());
        std::vector<Math::Vec3> dPdv(vertices.size(), Math::Vec3::Zero());

        for (size_t t = 0; t + 2 < indices.size(); t += 3)
        {
            const uint32_t i0 = indices[t];
            const uint32_t i1 = indices[t + 1];
            const uint32_t i2 = indices[t + 2];
            const Vertex& v0 = vertices[i0];
            const Vertex& v1 = vertices[i1];
            const Vertex& v2 = vertices[i2];

            const Math::Vec3 e1 = Load3(v1.position) - Load3(v0.position);
            const Math::Vec3 e2 = Load3(v2.position) - Load3(v0.position);
            const float du1 = v1.uv[0] - v0.uv[0];
            const float dv1 = v1.uv[1] - v0.uv[1];
            const float du2 = v2.uv[0] - v0.uv[0];
            const float dv2 = v2.uv[1] - v0.uv[1];

            const float det = du1 * dv2 - du2 * dv1;
            if (std::fabs(det) < 1e-12f)
                continue;
            const float inv = 1.0f / det;
            // [e1; e2] = [du1 dv1; du2 dv2] * [dP/du; dP/dv]를 푼다.
            const Math::Vec3 u = (e1 * dv2 - e2 * dv1) * inv;
            const Math::Vec3 v = (e2 * du1 - e1 * du2) * inv;
            dPdu[i0] += u;
            dPdu[i1] += u;
            dPdu[i2] += u;
            dPdv[i0] += v;
            dPdv[i1] += v;
            dPdv[i2] += v;
        }

        for (size_t i = 0; i < vertices.size(); ++i)
        {
            const Math::Vec3 n = Load3(vertices[i].normal);
            Math::Vec3 t = Math::Normalize(dPdu[i] - n * Math::Dot(n, dPdu[i]));
            float w = 1.0f;
            if (Math::LengthSquared(t) == 0.0f)
            {
                t = AnyPerpendicular(n);
            }
            else
            {
                // bitangent(cross(n, t) * w)가 -dP/dv 쪽을 향하게 한다. 위 머리말 참조.
                w = Math::Dot(Math::Cross(n, t), dPdv[i]) > 0.0f ? -1.0f : 1.0f;
            }
            vertices[i].tangent[0] = t.x;
            vertices[i].tangent[1] = t.y;
            vertices[i].tangent[2] = t.z;
            vertices[i].tangent[3] = w;
        }
    }
}
