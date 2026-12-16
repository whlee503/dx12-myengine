// glTF 로더 검사. 수제 glTF(버퍼와 이미지를 data URI로 내장)를 메모리에서 읽으므로 외부 파일이 필요 없다.
// Sponza 검사는 assets/external/Sponza가 있을 때만 돈다 (tools/fetch-sponza.ps1).
//
// 수제 glTF (glTF 좌표, 오른손):
//   메시 0 "Full": 삼각형 (0,0,.5) (1,0,.5) (0,1,.5), 인덱스 [0,1,2](uint16). +Z에서 보면 반시계 = 앞면.
//     NORMAL (0,0,1), TANGENT (1,0,0,+1), TEXCOORD_0 (0,1) (1,1) (0,0) → bitangent = +Y = -dP/dv. 머티리얼 0.
//   메시 1 "Generated": 같은 삼각형, 인덱스 없음, NORMAL과 TANGENT 없음. 머티리얼 1.
//   노드 0 "Root": T (1,2,3), R Y축 90도, 자식 [1]. 노드 1 "Child": 메시 0, S (2,2,2).
//   노드 2 "Matrix": 메시 1, 열 우선 행렬로 T (4,5,6). 씬 0 = [0, 2].
//   이미지 0: PNG RGBA 2x2, 이미지 1: PNG RGB 2x1.
//   샘플러 0: NEAREST / NEAREST_MIPMAP_NEAREST, CLAMP / MIRRORED. 샘플러 1: 값 없음.
//   텍스처 0 = 이미지 0 + 샘플러 0, 텍스처 1 = 이미지 1 + 샘플러 1, 텍스처 2 = 이미지 0 (샘플러 없음).
//   머티리얼 0 "Opaque": baseColor t0, metallicRoughness t1, normal t2 (scale .5), occlusion t1 (.3), emissive t0.
//     → 이미지 0은 sRGB 슬롯(baseColor, emissive)과 선형 슬롯(normal)이 함께 참조한다 (mixed 1개).
//   머티리얼 1 "Masked": MASK, cutoff .3, doubleSided, 텍스처 없음.

#include "Asset/GltfLoader.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
    std::string Base64(const std::vector<uint8_t>& bytes)
    {
        static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        for (size_t i = 0; i < bytes.size(); i += 3)
        {
            const uint32_t b0 = bytes[i];
            const uint32_t b1 = i + 1 < bytes.size() ? bytes[i + 1] : 0;
            const uint32_t b2 = i + 2 < bytes.size() ? bytes[i + 2] : 0;
            const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
            out += table[(v >> 18) & 63];
            out += table[(v >> 12) & 63];
            out += i + 1 < bytes.size() ? table[(v >> 6) & 63] : '=';
            out += i + 2 < bytes.size() ? table[v & 63] : '=';
        }
        return out;
    }

    template <typename T>
    void Append(std::vector<uint8_t>& buf, std::initializer_list<T> values)
    {
        for (T v : values)
        {
            const size_t at = buf.size();
            buf.resize(at + sizeof(T));
            std::memcpy(buf.data() + at, &v, sizeof(T));
        }
    }

    void Replace(std::string& s, const std::string& from, const std::string& to)
    {
        s.replace(s.find(from), from.size(), to);
    }

    // 2x2 RGBA: (255,0,0,255) (0,255,0,128) / (0,0,255,0) (10,20,30,40)
    const char* PngRgba2x2 =
        "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAFklEQVR42mP4z8DwHwgbGEA0l4icBgA2qQThZNtNfgAAAABJRU5ErkJggg==";
    // 2x1 RGB: (1,2,3) (250,251,252)
    const char* PngRgb2x1 = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAIAAAB7QOjdAAAAD0lEQVR42mNgZGL+9fsPAAYDAvj37RHxAAAAAElFTkSuQmCC";

    std::string MakeTestGltf()
    {
        std::vector<uint8_t> bin;
        // 0: 위치 A (36), 36: 노멀 A (36), 72: 탄젠트 A (48), 120: UV A (24), 144: 인덱스 A (6 + 패딩 2),
        // 152: 위치 B (36), 188: UV B (24). 합 212.
        Append<float>(bin, {0, 0, 0.5f, 1, 0, 0.5f, 0, 1, 0.5f});
        Append<float>(bin, {0, 0, 1, 0, 0, 1, 0, 0, 1});
        Append<float>(bin, {1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1});
        Append<float>(bin, {0, 1, 1, 1, 0, 0});
        Append<uint16_t>(bin, {0, 1, 2, 0});
        Append<float>(bin, {0, 0, 0.5f, 1, 0, 0.5f, 0, 1, 0.5f});
        Append<float>(bin, {0, 1, 1, 1, 0, 0});
        REQUIRE(bin.size() == 212);

        std::string json = R"({
  "asset": {"version": "2.0"},
  "scene": 0,
  "scenes": [{"nodes": [0, 2]}],
  "nodes": [
    {"name": "Root", "translation": [1, 2, 3], "rotation": [0, 0.70710678, 0, 0.70710678], "children": [1]},
    {"name": "Child", "mesh": 0, "scale": [2, 2, 2]},
    {"name": "Matrix", "mesh": 1, "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 4,5,6,1]}
  ],
  "meshes": [
    {"name": "Full", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TANGENT": 2, "TEXCOORD_0": 3}, "indices": 4, "material": 0}]},
    {"name": "Generated", "primitives": [{"attributes": {"POSITION": 5, "TEXCOORD_0": 6}, "material": 1}]}
  ],
  "materials": [
    {"name": "Opaque",
     "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.6, 0.7, 1.0], "baseColorTexture": {"index": 0},
                              "metallicFactor": 0.25, "roughnessFactor": 0.75, "metallicRoughnessTexture": {"index": 1}},
     "normalTexture": {"index": 2, "scale": 0.5},
     "occlusionTexture": {"index": 1, "strength": 0.3},
     "emissiveTexture": {"index": 0}, "emissiveFactor": [1.0, 0.5, 0.0]},
    {"name": "Masked", "alphaMode": "MASK", "alphaCutoff": 0.3, "doubleSided": true}
  ],
  "textures": [{"source": 0, "sampler": 0}, {"source": 1, "sampler": 1}, {"source": 0}],
  "samplers": [{"magFilter": 9728, "minFilter": 9984, "wrapS": 33071, "wrapT": 33648}, {}],
  "images": [
    {"name": "rgba", "uri": "data:image/png;base64,@PNG0@"},
    {"name": "rgb", "uri": "data:image/png;base64,@PNG1@"}
  ],
  "buffers": [{"byteLength": 212, "uri": "data:application/octet-stream;base64,@BIN@"}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 36},
    {"buffer": 0, "byteOffset": 72, "byteLength": 48},
    {"buffer": 0, "byteOffset": 120, "byteLength": 24},
    {"buffer": 0, "byteOffset": 144, "byteLength": 6},
    {"buffer": 0, "byteOffset": 152, "byteLength": 36},
    {"buffer": 0, "byteOffset": 188, "byteLength": 24}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0.5], "max": [1, 1, 0.5]},
    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC4"},
    {"bufferView": 3, "componentType": 5126, "count": 3, "type": "VEC2"},
    {"bufferView": 4, "componentType": 5123, "count": 3, "type": "SCALAR"},
    {"bufferView": 5, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0.5], "max": [1, 1, 0.5]},
    {"bufferView": 6, "componentType": 5126, "count": 3, "type": "VEC2"}
  ]
})";
        Replace(json, "@BIN@", Base64(bin));
        Replace(json, "@PNG0@", PngRgba2x2);
        Replace(json, "@PNG1@", PngRgb2x1);
        return json;
    }

    struct Loaded
    {
        Asset::Scene scene;
        Asset::GltfLoadStats stats;
        bool ok = false;
        std::string error;
    };

    Loaded LoadTestGltf(uint32_t decodeThreads = 0)
    {
        const std::string json = MakeTestGltf();
        Loaded l;
        Asset::GltfLoadOptions options;
        options.decodeThreads = decodeThreads;
        l.ok = Asset::LoadGltfMemory(json.data(), json.size(), {}, options, l.scene, l.stats, l.error);
        return l;
    }

    Math::Vec3 V3(const float v[3]) { return {v[0], v[1], v[2]}; }

    bool Near(const Math::Vec3& a, const Math::Vec3& b, float tol = 1e-5f)
    {
        return std::fabs(a.x - b.x) <= tol && std::fabs(a.y - b.y) <= tol && std::fabs(a.z - b.z) <= tol;
    }
}

TEST_CASE("Asset gltf: loads handmade scene")
{
    const Loaded l = LoadTestGltf();
    REQUIRE_MESSAGE(l.ok, l.error);
    CHECK(l.stats.meshes == 2);
    CHECK(l.stats.primitives == 2);
    CHECK(l.stats.materials == 2);
    CHECK(l.stats.textures == 3);
    CHECK(l.stats.samplers == 2);
    CHECK(l.stats.images == 2);
    CHECK(l.stats.nodes == 3);
    CHECK(l.stats.vertices == 6);
    CHECK(l.stats.indices == 6);
    CHECK(l.stats.skippedPrimitives == 0);
}

TEST_CASE("Asset gltf: positions, normals, tangents flip to left-handed")
{
    const Loaded l = LoadTestGltf();
    REQUIRE_MESSAGE(l.ok, l.error);
    const Asset::Primitive& p = l.scene.primitives[0];
    CHECK_FALSE(p.generatedNormals);
    CHECK_FALSE(p.generatedTangents);
    const Asset::Vertex* v = &l.scene.vertices[p.baseVertex];

    CHECK(Near(V3(v[0].position), {0, 0, -0.5f}));
    CHECK(Near(V3(v[1].position), {1, 0, -0.5f}));
    CHECK(Near(V3(v[2].position), {0, 1, -0.5f}));
    for (int i = 0; i < 3; ++i)
    {
        CHECK(Near(V3(v[i].normal), {0, 0, -1}));
        CHECK(Near(V3(v[i].tangent), {1, 0, 0}));
        CHECK(v[i].tangent[3] == -1.0f);
    }
    CHECK(v[0].uv[0] == 0.0f);
    CHECK(v[0].uv[1] == 1.0f);

    // bitangent = cross(n, t) * w가 glTF bitangent(+Y)를 옮긴 것(+Y)과 같아야 한다.
    const Math::Vec3 b = Math::Cross(V3(v[0].normal), V3(v[0].tangent)) * v[0].tangent[3];
    CHECK(Near(b, {0, 1, 0}));

    CHECK(Near(p.bounds.min, {0, 0, -0.5f}));
    CHECK(Near(p.bounds.max, {1, 1, -0.5f}));
}

TEST_CASE("Asset gltf: triangle winding becomes clockwise-front")
{
    const Loaded l = LoadTestGltf();
    REQUIRE_MESSAGE(l.ok, l.error);
    for (const Asset::Primitive& p : l.scene.primitives)
    {
        REQUIRE(p.indexCount == 3);
        const uint32_t* idx = &l.scene.indices[p.firstIndex];
        // glTF [0, 1, 2] → 엔진 [0, 2, 1]
        CHECK(idx[0] == 0);
        CHECK(idx[1] == 2);
        CHECK(idx[2] == 1);

        // 엔진 규약: 앞면 삼각형의 Cross(p1 - p0, p2 - p0)는 바깥(노멀 쪽)을 향한다.
        const Asset::Vertex* v = &l.scene.vertices[p.baseVertex];
        const Math::Vec3 p0 = V3(v[idx[0]].position);
        const Math::Vec3 face = Math::Cross(V3(v[idx[1]].position) - p0, V3(v[idx[2]].position) - p0);
        CHECK(Math::Dot(face, V3(v[idx[0]].normal)) > 0.0f);

        // 화면에서 시계 방향: 카메라가 -Z 쪽에서 +Z를 볼 때(이 면의 바깥), x 오른쪽 y 위 평면에서 부호 있는 면적이 음수다.
        const Math::Vec3 a = V3(v[idx[0]].position);
        const Math::Vec3 b = V3(v[idx[1]].position);
        const Math::Vec3 c = V3(v[idx[2]].position);
        const float signedArea = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
        CHECK(signedArea < 0.0f);
    }
}

TEST_CASE("Asset gltf: generated normals and tangents match converted glTF data")
{
    const Loaded l = LoadTestGltf();
    REQUIRE_MESSAGE(l.ok, l.error);
    const Asset::Primitive& full = l.scene.primitives[0];
    const Asset::Primitive& gen = l.scene.primitives[1];
    CHECK(gen.generatedNormals);
    CHECK(gen.generatedTangents);
    CHECK(l.stats.generatedNormalPrimitives == 1);
    CHECK(l.stats.generatedTangentPrimitives == 1);
    // 같은 삼각형, 같은 UV이므로 생성한 값이 glTF에 적힌 값을 변환한 것과 같아야 한다.
    for (uint32_t i = 0; i < 3; ++i)
    {
        const Asset::Vertex& a = l.scene.vertices[full.baseVertex + i];
        const Asset::Vertex& b = l.scene.vertices[gen.baseVertex + i];
        CHECK(Near(V3(b.normal), V3(a.normal)));
        CHECK(Near(V3(b.tangent), V3(a.tangent)));
        CHECK(b.tangent[3] == a.tangent[3]);
    }
}

TEST_CASE("Asset gltf: node transforms")
{
    const Loaded l = LoadTestGltf();
    REQUIRE_MESSAGE(l.ok, l.error);
    REQUIRE(l.scene.nodes.size() == 3);
    CHECK(l.scene.nodes[0].name == "Root");
    CHECK(l.scene.nodes[1].parent == 0);
    CHECK(l.scene.nodes[1].mesh == 0);
    CHECK(l.scene.nodes[2].mesh == 1);
    REQUIRE(l.scene.meshNodes.size() == 2);
    CHECK(l.scene.meshNodes[0] == 1);
    CHECK(l.scene.meshNodes[1] == 2);

    // 노드 1의 정점 (1, 0, .5): glTF에서 S(2) → (2, 0, 1), R_y(90) → (1, 0, -2), T → (2, 2, 1). 엔진 (2, 2, -1).
    const Math::Vec3 child = l.scene.nodes[1].world.TransformPoint({1.0f, 0.0f, -0.5f});
    CHECK(Near(child, {2.0f, 2.0f, -1.0f}));
    // 노드 2 (행렬): glTF (0, 1, .5) + (4, 5, 6) = (4, 6, 6.5). 엔진 (4, 6, -6.5).
    const Math::Vec3 matrixNode = l.scene.nodes[2].world.TransformPoint({0.0f, 1.0f, -0.5f});
    CHECK(Near(matrixNode, {4.0f, 6.0f, -6.5f}));

    // 월드 AABB: 노드 1 삼각형 (1,2,3)+... 와 노드 2 삼각형을 모두 포함한다.
    CHECK(l.scene.worldBounds.IsValid());
    CHECK(l.scene.worldBounds.max.x == doctest::Approx(5.0f));
    CHECK(l.scene.worldBounds.min.z == doctest::Approx(-6.5f));
}

TEST_CASE("Asset gltf: material and texture mapping")
{
    const Loaded l = LoadTestGltf();
    REQUIRE_MESSAGE(l.ok, l.error);
    const Asset::Material& m0 = l.scene.materials[0];
    CHECK(m0.name == "Opaque");
    CHECK(m0.baseColorFactor[1] == doctest::Approx(0.6f));
    CHECK(m0.baseColorTexture.texture == 0);
    CHECK(m0.metallicFactor == doctest::Approx(0.25f));
    CHECK(m0.roughnessFactor == doctest::Approx(0.75f));
    CHECK(m0.metallicRoughnessTexture.texture == 1);
    CHECK(m0.normalTexture.texture == 2);
    CHECK(m0.normalScale == doctest::Approx(0.5f));
    CHECK(m0.occlusionTexture.texture == 1);
    CHECK(m0.occlusionStrength == doctest::Approx(0.3f));
    CHECK(m0.emissiveTexture.texture == 0);
    CHECK(m0.emissiveFactor[1] == doctest::Approx(0.5f));
    CHECK(m0.alphaMode == Asset::AlphaMode::Opaque);
    CHECK_FALSE(m0.doubleSided);
    CHECK(l.scene.primitives[0].material == 0);

    const Asset::Material& m1 = l.scene.materials[1];
    CHECK(m1.alphaMode == Asset::AlphaMode::Mask);
    CHECK(m1.alphaCutoff == doctest::Approx(0.3f));
    CHECK(m1.doubleSided);
    CHECK(m1.baseColorTexture.texture == -1);
    CHECK(m1.metallicFactor == 1.0f); // glTF 기본값
    CHECK(l.scene.primitives[1].material == 1);

    CHECK(l.scene.textures[0].image == 0);
    CHECK(l.scene.textures[0].sampler == 0);
    CHECK(l.scene.textures[1].image == 1);
    CHECK(l.scene.textures[1].sampler == 1);
    CHECK(l.scene.textures[2].image == 0);
    CHECK(l.scene.textures[2].sampler == -1);

    const Asset::Sampler& s0 = l.scene.samplers[0];
    CHECK(s0.magFilter == Asset::Filter::Nearest);
    CHECK(s0.minFilter == Asset::Filter::Nearest);
    CHECK(s0.mipFilter == Asset::Filter::Nearest);
    CHECK(s0.useMips);
    CHECK(s0.wrapU == Asset::Wrap::ClampToEdge);
    CHECK(s0.wrapV == Asset::Wrap::MirroredRepeat);
    const Asset::Sampler& s1 = l.scene.samplers[1];
    CHECK(s1.magFilter == Asset::Filter::Linear);
    CHECK(s1.wrapU == Asset::Wrap::Repeat);

    // 색 공간: 이미지 0은 baseColor, emissive(sRGB)와 normal(선형)이 함께 참조한다. 이미지 1은 선형만.
    const Asset::Image& i0 = l.scene.images[0];
    const Asset::Image& i1 = l.scene.images[1];
    CHECK(i0.srgb);
    CHECK(i0.usage == (Asset::ImageUsage_BaseColor | Asset::ImageUsage_Emissive | Asset::ImageUsage_Normal));
    CHECK_FALSE(i1.srgb);
    CHECK(i1.usage == (Asset::ImageUsage_MetallicRoughness | Asset::ImageUsage_Occlusion));
    CHECK(l.stats.mixedColorSpaceImages == 1);
}

TEST_CASE("Asset gltf: image decode to RGBA8")
{
    for (uint32_t threads : {1u, 2u})
    {
        CAPTURE(threads);
        const Loaded l = LoadTestGltf(threads);
        REQUIRE_MESSAGE(l.ok, l.error);
        const Asset::Image& i0 = l.scene.images[0];
        CHECK(i0.name == "rgba");
        CHECK(i0.uri.empty());
        CHECK(i0.format == Asset::PixelFormat::RGBA8);
        CHECK(i0.width == 2);
        CHECK(i0.height == 2);
        CHECK(i0.sourceChannels == 4);
        const std::vector<uint8_t> expected0 = {255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 0, 10, 20, 30, 40};
        CHECK(i0.pixels == expected0);

        const Asset::Image& i1 = l.scene.images[1];
        CHECK(i1.width == 2);
        CHECK(i1.height == 1);
        CHECK(i1.sourceChannels == 3);
        const std::vector<uint8_t> expected1 = {1, 2, 3, 255, 250, 251, 252, 255}; // 알파는 255로 채운다
        CHECK(i1.pixels == expected1);
        CHECK(l.stats.imagePixelBytes == 24);
    }
}

TEST_CASE("Asset gltf: reports errors")
{
    Asset::Scene scene;
    Asset::GltfLoadStats stats;
    std::string error;
    const std::string bad = "{ not json";
    CHECK_FALSE(Asset::LoadGltfMemory(bad.data(), bad.size(), {}, {}, scene, stats, error));
    CHECK_FALSE(error.empty());

    error.clear();
    CHECK_FALSE(Asset::LoadGltfFile("does/not/exist.gltf", {}, scene, stats, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Asset gltf: Sponza counts (skipped without assets/external/Sponza)")
{
    const std::filesystem::path path = std::filesystem::path(MYENGINE_SOURCE_DIR) / "assets/external/Sponza/glTF/Sponza.gltf";
    if (!std::filesystem::exists(path))
    {
        MESSAGE("Sponza가 없어 건너뛴다: tools/fetch-sponza.ps1");
        return;
    }
    Asset::Scene scene;
    Asset::GltfLoadStats stats;
    std::string error;
    Asset::GltfLoadOptions options;
    options.decodeImages = false; // 디코드는 시간이 걸리고 수제 데이터로 검사한다
    REQUIRE_MESSAGE(Asset::LoadGltfFile(path, options, scene, stats, error), error);
    CHECK(stats.meshes == 1);
    CHECK(stats.primitives == 103);
    CHECK(stats.materials == 25);
    CHECK(stats.textures == 69);
    CHECK(stats.images == 69);
    CHECK(stats.vertices == 192496);
    CHECK(stats.indices == 786801);
    CHECK(stats.generatedTangentPrimitives == 1);
    CHECK(stats.skippedPrimitives == 0);
    CHECK(stats.mixedColorSpaceImages == 0);
}
