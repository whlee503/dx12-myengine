// 스킨·애니메이션 로딩과 CPU 포즈 샘플링·스키닝 기준 구현 검사 (M10-1, 결정 0068, 0069).
//
// 수제 glTF (glTF 좌표, 오른손, 버퍼는 data URI):
//   노드 0 "Armature": T (0,0,2), 자식 [1]. 관절이 아닌 부모다 (Skeleton::parentOffset).
//   노드 1 "J0": 자식 [2]. 노드 2 "J1": T (0,1,0), 자식 [3]. 노드 3 "J2": T (0,1,0).
//   노드 4 "Mesh": 메시 0, 스킨 0, T (5,0,0). glTF 규격대로 스킨드 메시는 이 T를 쓰지 않는다.
//   스킨 0: joints [3, 1, 2] (팔레트 0 = J2, 1 = J0, 2 = J1, 부모보다 자식이 먼저 오게 섞음).
//     바인드 world: J0 T(0,0,2), J1 T(0,1,2), J2 T(0,2,2). inverse bind = 그 역 (평행 이동만).
//   메시 0: 삼각형 하나, 정점 (바인드 포즈)
//     v0 (1,0,2)   노멀 (0,0,1)      JOINTS_0 [1,0,0,0] WEIGHTS_0 (1,0,0,0)        → J0
//     v1 (1,1,2)   노멀 (0,0,1)      JOINTS_0 [2,0,0,0] WEIGHTS_0 (1,0,0,0)        → J1
//     v2 (1,1.5,2) 노멀 (1,1,0)/√2   JOINTS_0 [2,0,0,0] WEIGHTS_0 (.125,.375,0,0)  → 합 0.5, 로더가 (.25 J1, .75 J2)로 정규화
//     JOINTS_0는 UNSIGNED_BYTE (Mannequiny는 UNSIGNED_SHORT라 두 형식을 모두 지난다).
//   애니메이션 0 "Bend" (0~1초):
//     J1 rotation LINEAR: 단위 → Z축 90도 (glTF 쿼터니언 (0,0,√½,√½))
//     J0 translation STEP: 키 0초 (0,0,0), 0.5초 (1,0,0)
//     J2 scale LINEAR: (1,1,1) → (1,3,1)
//     Armature translation LINEAR: 관절이 아니므로 클립에서 빠진다 (ignoredChannels 1)
//   애니메이션 1 "Cubic": J0 translation CUBICSPLINE, 키 값 (0,0,0), (0,2,0), 탄젠트 (9,9,9). 키 값만 Linear로 읽는다.
//
// t = 1에서 손으로 계산한 값 (glTF 좌표, 열 벡터. 엔진은 Z를 뒤집는다):
//   J0 world = T(1,0,2) (STEP 마지막 키). J1 world = Rz(90) T(1,1,2). J2 world = S(1,3,1) Rz(90) T(0,1,2)
//     (Rz(90): (1,0,0) → (0,1,0), (0,1,0) → (-1,0,0))
//   v0 = (1,0,2) + (1,0,0) = (2,0,2)
//   v1: J1 기준 (1,0,0) → 회전 (0,1,0) → + (1,1,2) = (1,2,2)
//   v2: J1 쪽 (1,.5,0) → (-.5,1,0) + (1,1,2) = (.5,2,2). J2 쪽 (1,-.5,0) → 스케일 (1,-1.5,0) → 회전 (1.5,1,0) + (0,1,2) = (1.5,2,2)
//       .25 * (.5,2,2) + .75 * (1.5,2,2) = (1.25,2,2)
//   v2 노멀: 블렌드 3x3 = Rz(90) diag(1, 2.5, 1). 역전치는 Rz(90) diag(1, .4, 1)이라 (1,1,0) → (1,.4,0) → (-.4,1,0)/√1.16.
//       행렬 그대로 쓰면 (1,2.5,0) → (-2.5,1,0)/√7.25 (기운 노멀).
//
// 허용 오차: 손 계산 값은 double로 정확하다. float로 TRS → 행렬 → 계층 곱 → 팔레트 → 블렌드를 거치는 여러 단계 계산이라
// 결정 0005의 TolChained(1e-5)를 쓴다. Mannequiny 검사의 기준은 에셋 자체(관절 수, 클립 길이, 가중치 합)와
// "바인드 포즈 팔레트 = 단위 행렬"이고, 허용 오차는 각 검사 옆에 적는다.

#include "Anim/Skeleton.h"
#include "Anim/Skinning.h"
#include "Asset/GltfLoader.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
    constexpr float kTol = 1e-5f; // 결정 0005 TolChained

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

    std::vector<float> TranslationColumnMajor(float x, float y, float z)
    {
        return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1};
    }

    std::string MakeSkinGltf()
    {
        const float h = 0.70710678f;
        std::vector<uint8_t> bin;
        // 0 위치 (36), 36 노멀 (36), 72 관절 u8 (12), 84 가중치 (48), 132 인덱스 (6 + 패딩 2), 140 inverse bind (192),
        // 332 시간 A [0,1] (8), 340 시간 B [0,.5] (8), 348 회전 (32), 380 STEP 이동 (24), 404 스케일 (24),
        // 428 Armature 이동 (24), 452 CUBICSPLINE (72). 합 524.
        Append<float>(bin, {1, 0, 2, 1, 1, 2, 1, 1.5f, 2});
        Append<float>(bin, {0, 0, 1, 0, 0, 1, h, h, 0});
        Append<uint8_t>(bin, {1, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0});
        Append<float>(bin, {1, 0, 0, 0, 1, 0, 0, 0, 0.125f, 0.375f, 0, 0});
        Append<uint16_t>(bin, {0, 1, 2, 0});
        for (const auto& m : {TranslationColumnMajor(0, -2, -2), TranslationColumnMajor(0, 0, -2), TranslationColumnMajor(0, -1, -2)})
            for (float f : m)
                Append<float>(bin, {f});
        Append<float>(bin, {0, 1});
        Append<float>(bin, {0, 0.5f});
        Append<float>(bin, {0, 0, 0, 1, 0, 0, h, h});
        Append<float>(bin, {0, 0, 0, 1, 0, 0});
        Append<float>(bin, {1, 1, 1, 1, 3, 1});
        Append<float>(bin, {0, 0, 2, 0, 0, 7});
        Append<float>(bin, {9, 9, 9, 0, 0, 0, 9, 9, 9, 9, 9, 9, 0, 2, 0, 9, 9, 9});
        REQUIRE(bin.size() == 524);

        std::string json = R"({
  "asset": {"version": "2.0"},
  "scene": 0,
  "scenes": [{"nodes": [0, 4]}],
  "nodes": [
    {"name": "Armature", "translation": [0, 0, 2], "children": [1]},
    {"name": "J0", "children": [2]},
    {"name": "J1", "translation": [0, 1, 0], "children": [3]},
    {"name": "J2", "translation": [0, 1, 0]},
    {"name": "Mesh", "mesh": 0, "skin": 0, "translation": [5, 0, 0]}
  ],
  "skins": [{"name": "Rig", "joints": [3, 1, 2], "inverseBindMatrices": 5, "skeleton": 1}],
  "meshes": [{"name": "Strip", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "JOINTS_0": 2, "WEIGHTS_0": 3}, "indices": 4}]}],
  "animations": [
    {"name": "Bend",
     "samplers": [{"input": 6, "output": 8}, {"input": 7, "output": 9, "interpolation": "STEP"},
                  {"input": 6, "output": 10, "interpolation": "LINEAR"}, {"input": 6, "output": 11}],
     "channels": [{"sampler": 0, "target": {"node": 2, "path": "rotation"}},
                  {"sampler": 1, "target": {"node": 1, "path": "translation"}},
                  {"sampler": 2, "target": {"node": 3, "path": "scale"}},
                  {"sampler": 3, "target": {"node": 0, "path": "translation"}}]},
    {"name": "Cubic",
     "samplers": [{"input": 6, "output": 12, "interpolation": "CUBICSPLINE"}],
     "channels": [{"sampler": 0, "target": {"node": 1, "path": "translation"}}]}
  ],
  "buffers": [{"byteLength": 524, "uri": "data:application/octet-stream;base64,@BIN@"}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 36},
    {"buffer": 0, "byteOffset": 72, "byteLength": 12},
    {"buffer": 0, "byteOffset": 84, "byteLength": 48},
    {"buffer": 0, "byteOffset": 132, "byteLength": 6},
    {"buffer": 0, "byteOffset": 140, "byteLength": 192},
    {"buffer": 0, "byteOffset": 332, "byteLength": 8},
    {"buffer": 0, "byteOffset": 340, "byteLength": 8},
    {"buffer": 0, "byteOffset": 348, "byteLength": 32},
    {"buffer": 0, "byteOffset": 380, "byteLength": 24},
    {"buffer": 0, "byteOffset": 404, "byteLength": 24},
    {"buffer": 0, "byteOffset": 428, "byteLength": 24},
    {"buffer": 0, "byteOffset": 452, "byteLength": 72}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [1, 0, 2], "max": [1, 1.5, 2]},
    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5121, "count": 3, "type": "VEC4"},
    {"bufferView": 3, "componentType": 5126, "count": 3, "type": "VEC4"},
    {"bufferView": 4, "componentType": 5123, "count": 3, "type": "SCALAR"},
    {"bufferView": 5, "componentType": 5126, "count": 3, "type": "MAT4"},
    {"bufferView": 6, "componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [1]},
    {"bufferView": 7, "componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [0.5]},
    {"bufferView": 8, "componentType": 5126, "count": 2, "type": "VEC4"},
    {"bufferView": 9, "componentType": 5126, "count": 2, "type": "VEC3"},
    {"bufferView": 10, "componentType": 5126, "count": 2, "type": "VEC3"},
    {"bufferView": 11, "componentType": 5126, "count": 2, "type": "VEC3"},
    {"bufferView": 12, "componentType": 5126, "count": 6, "type": "VEC3"}
  ]
})";
        Replace(json, "@BIN@", Base64(bin));
        return json;
    }

    struct Loaded
    {
        Asset::Scene scene;
        Asset::GltfLoadStats stats;
        std::string error;
        bool ok = false;
    };

    Loaded LoadSkinGltf()
    {
        const std::string json = MakeSkinGltf();
        Loaded l;
        l.ok = Asset::LoadGltfMemory(json.data(), json.size(), {}, {}, l.scene, l.stats, l.error);
        return l;
    }

    bool HasWarning(const Asset::GltfLoadStats& stats, const char* part)
    {
        for (const std::string& w : stats.warnings)
            if (w.find(part) != std::string::npos)
                return true;
        return false;
    }

    bool Near(const Math::Vec3& a, const Math::Vec3& b, float tol = kTol)
    {
        return std::fabs(a.x - b.x) <= tol && std::fabs(a.y - b.y) <= tol && std::fabs(a.z - b.z) <= tol;
    }

    bool NearQ(const Math::Quat& a, const Math::Quat& b, float tol = kTol)
    {
        // q와 -q는 같은 회전이다.
        const float d = std::fabs(Math::Dot(a, b));
        return std::fabs(d - 1.0f) <= tol;
    }

    Math::Vec3 P(const Asset::Vertex& v) { return {v.position[0], v.position[1], v.position[2]}; }
    Math::Vec3 N(const Asset::Vertex& v) { return {v.normal[0], v.normal[1], v.normal[2]}; }

    struct Rig
    {
        Loaded l;
        Anim::Skeleton skeleton;
        std::vector<Anim::Clip> clips;
    };

    Rig MakeRig()
    {
        Rig r;
        r.l = LoadSkinGltf();
        REQUIRE_MESSAGE(r.l.ok, r.l.error);
        std::string error;
        REQUIRE_MESSAGE(Anim::BuildSkeleton(r.l.scene, 0, r.skeleton, error), error);
        for (const Asset::Animation& a : r.l.scene.animations)
            r.clips.push_back(Anim::BuildClip(r.l.scene, a, r.skeleton));
        return r;
    }

    // 클립 시간 t의 스킨드 정점 (스켈레톤 공간, 엔진 좌표).
    std::vector<Asset::Vertex> SkinAt(const Rig& r, const Anim::Clip& clip, float t,
                                      Anim::NormalTransform normals = Anim::NormalTransform::InverseTranspose)
    {
        const size_t n = r.skeleton.JointCount();
        std::vector<Math::Transform> local(n);
        std::vector<Math::Mat4> world(n);
        std::vector<Math::Mat4> palette(n);
        Anim::SampleClip(r.skeleton, clip, t, local);
        Anim::ComputeJointWorlds(r.skeleton, local, world);
        Anim::ComputeSkinPalette(r.skeleton, world, palette);
        std::vector<Asset::Vertex> out(r.l.scene.vertices.size());
        CHECK(Anim::SkinMesh(r.l.scene, 0, palette, out, normals) == 3);
        return out;
    }

    // glTF 좌표(오른손, 열 벡터)에서 double로 따로 계산한 기준. 엔진 코드를 쓰지 않는다.
    struct D3
    {
        double x, y, z;
    };
    D3 Add(D3 a, D3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    D3 Sub(D3 a, D3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    D3 Mul(D3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
    D3 RotZ(D3 v, double angle) { return {v.x * std::cos(angle) - v.y * std::sin(angle), v.x * std::sin(angle) + v.y * std::cos(angle), v.z}; }

    // "Bend"의 시간 t에서 바인드 위치 p(관절 J1/J2 가중치 w1, w2와 J0 가중치 w0)의 스킨드 위치.
    // J1 회전각 = 90도 * t (slerp는 같은 축 위의 각을 선형으로 보간), J0 이동 = t >= .5 ? (1,0,0) : 0, J2 스케일 y = 1 + 2t.
    D3 ReferenceSkin(D3 p, double w0, double w1, double w2, double t)
    {
        const double tc = std::clamp(t, 0.0, 1.0);
        const double angle = 1.5707963267948966 * tc;
        const D3 j0Move = tc >= 0.5 ? D3{1, 0, 0} : D3{0, 0, 0};
        const D3 j0 = Add(D3{0, 0, 2}, j0Move);                      // J0 world 위치 (회전 없음)
        const D3 j1 = Add(j0, D3{0, 1, 0});                          // J1 world 위치
        const D3 j2 = Add(j1, RotZ(D3{0, 1, 0}, angle));             // J2 world 위치
        const D3 by0 = Add(Sub(p, D3{0, 0, 2}), j0);                 // J0: 이동만
        const D3 by1 = Add(RotZ(Sub(p, D3{0, 1, 2}), angle), j1);    // J1: 회전 + 이동
        D3 local2 = Sub(p, D3{0, 2, 2});
        local2.y *= 1.0 + 2.0 * tc;                                  // J2: 스케일 → 회전 → 이동
        const D3 by2 = Add(RotZ(local2, angle), j2);
        return Add(Add(Mul(by0, w0), Mul(by1, w1)), Mul(by2, w2));
    }
}

TEST_CASE("Anim gltf: skin, joints, inverse bind and skin vertices")
{
    const Loaded l = LoadSkinGltf();
    REQUIRE_MESSAGE(l.ok, l.error);
    CHECK(l.stats.skins == 1);
    CHECK(l.stats.joints == 3);
    CHECK(l.stats.skinnedPrimitives == 1);
    CHECK(l.stats.skinVertices == 3);
    CHECK(l.stats.skinVertexBytes == 3 * 24);

    REQUIRE(l.scene.skins.size() == 1);
    const Asset::Skin& skin = l.scene.skins[0];
    CHECK(skin.name == "Rig");
    CHECK(skin.skeleton == 1);
    REQUIRE(skin.joints == std::vector<uint32_t>{3, 1, 2});
    // glTF inverse bind T(0,0,-2)(J0)를 S M S로 옮기면 평행 이동 z가 +2다.
    CHECK(Near({skin.inverseBind[1].m[3][0], skin.inverseBind[1].m[3][1], skin.inverseBind[1].m[3][2]}, {0, 0, 2}));
    CHECK(Near({skin.inverseBind[0].m[3][0], skin.inverseBind[0].m[3][1], skin.inverseBind[0].m[3][2]}, {0, -2, 2}));

    CHECK(l.scene.nodes[4].skin == 0);
    CHECK(l.scene.nodes[1].skin == -1);
    CHECK(Near(l.scene.nodes[0].rest.translation, {0, 0, -2}));
    CHECK(Near(l.scene.nodes[2].rest.translation, {0, 1, 0}));
    CHECK_FALSE(l.scene.nodes[0].hasMatrix);

    // 정점 스트림: Vertex 48 B는 그대로, 스킨 영향은 primitive 정점 순서대로 따로 둔다.
    REQUIRE(l.scene.primitives.size() == 1);
    CHECK(l.scene.primitives[0].firstSkinVertex == 0);
    REQUIRE(l.scene.skinVertices.size() == 3);
    const Asset::SkinVertex& s0 = l.scene.skinVertices[0];
    CHECK(s0.joints[0] == 1);
    CHECK(s0.weights[0] == doctest::Approx(1.0f));
    // v2: 합 0.5인 가중치를 정규화. 0인 칸의 관절은 0이다.
    const Asset::SkinVertex& s2 = l.scene.skinVertices[2];
    CHECK(s2.joints[0] == 2);
    CHECK(s2.joints[1] == 0);
    CHECK(s2.weights[0] == doctest::Approx(0.25f));
    CHECK(s2.weights[1] == doctest::Approx(0.75f));
    CHECK(s2.weights[2] == 0.0f);
    CHECK(s2.joints[2] == 0);
    CHECK(HasWarning(l.stats, "WEIGHTS_0 합"));
}

TEST_CASE("Anim gltf: animation channels convert to engine coordinates")
{
    const Loaded l = LoadSkinGltf();
    REQUIRE_MESSAGE(l.ok, l.error);
    CHECK(l.stats.animations == 2);
    CHECK(l.stats.animationChannels == 5);
    CHECK(l.stats.skippedAnimationChannels == 0);
    REQUIRE(l.scene.animations.size() == 2);

    const Asset::Animation& bend = l.scene.animations[0];
    CHECK(bend.name == "Bend");
    CHECK(bend.startTime == 0.0f);
    CHECK(bend.endTime == 1.0f);
    REQUIRE(bend.channels.size() == 4);
    const Asset::AnimationChannel& rot = bend.channels[0];
    CHECK(rot.node == 2);
    CHECK(rot.path == Asset::AnimationPath::Rotation);
    CHECK(rot.interpolation == Asset::AnimationInterpolation::Linear);
    REQUIRE(rot.values.size() == 8);
    // glTF (x, y, z, w) → (-x, -y, z, w): Z축 회전은 성분이 그대로다.
    CHECK(NearQ({rot.values[4], rot.values[5], rot.values[6], rot.values[7]}, Math::Quat{0, 0, 0.70710678f, 0.70710678f}));
    CHECK(bend.channels[1].interpolation == Asset::AnimationInterpolation::Step);
    CHECK(bend.channels[2].path == Asset::AnimationPath::Scale);
    CHECK(bend.channels[2].values[4] == 3.0f); // 스케일은 바꾸지 않는다
    const Asset::AnimationChannel& arm = bend.channels[3];
    CHECK(arm.node == 0);
    CHECK(Near({arm.values[3], arm.values[4], arm.values[5]}, {0, 0, -7})); // 이동은 Z를 뒤집는다

    const Asset::Animation& cubic = l.scene.animations[1];
    REQUIRE(cubic.channels.size() == 1);
    CHECK(cubic.channels[0].interpolation == Asset::AnimationInterpolation::Linear);
    REQUIRE(cubic.channels[0].values.size() == 6);
    CHECK(Near({cubic.channels[0].values[3], cubic.channels[0].values[4], cubic.channels[0].values[5]}, {0, 2, 0}));
    CHECK(HasWarning(l.stats, "CUBICSPLINE"));
}

TEST_CASE("Anim skeleton: parents, non-joint parent offset, evaluation order")
{
    const Rig r = MakeRig();
    const Anim::Skeleton& s = r.skeleton;
    REQUIRE(s.JointCount() == 3);
    CHECK(s.names[0] == "J2");
    CHECK(s.parents == std::vector<int32_t>{2, -1, 1});
    // J0의 부모는 관절이 아닌 Armature(엔진 T(0,0,-2))다.
    CHECK(Near({s.parentOffset[1].m[3][0], s.parentOffset[1].m[3][1], s.parentOffset[1].m[3][2]}, {0, 0, -2}));
    CHECK(s.evalOrder == std::vector<uint32_t>{1, 2, 0});

    // Armature를 움직이는 채널은 관절이 아니라 빠진다.
    REQUIRE(r.clips.size() == 2);
    CHECK(r.clips[0].tracks.size() == 3);
    CHECK(r.clips[0].ignoredChannels == 1);
    CHECK(r.clips[0].Duration() == doctest::Approx(1.0f));
}

TEST_CASE("Anim sample: step, linear, slerp, clamp, loop")
{
    const Rig r = MakeRig();
    const Anim::Clip& bend = r.clips[0];
    std::vector<Math::Transform> local(3);

    // STEP: 0.5초 키 앞은 첫 값, 0.5초부터 둘째 값.
    Anim::SampleClip(r.skeleton, bend, 0.49f, local);
    CHECK(Near(local[1].translation, {0, 0, 0}));
    Anim::SampleClip(r.skeleton, bend, 0.5f, local);
    CHECK(Near(local[1].translation, {1, 0, 0}));

    // LINEAR: 0.5초에 회전 45도(slerp), 스케일 (1,2,1). 채널 없는 성분은 노드 휴지 값.
    const float s = std::sin(0.39269908f);
    const float c = std::cos(0.39269908f);
    CHECK(NearQ(local[2].rotation, Math::Quat{0, 0, s, c}));
    CHECK(Near(local[0].scale, {1, 2, 1}));
    CHECK(Near(local[2].translation, {0, 1, 0}));
    CHECK(Near(local[0].translation, {0, 1, 0}));

    // nlerp도 같은 축 위의 중간점은 slerp와 같다 (각이 달라지는 것은 그 사이 비율에서다).
    Anim::SampleClip(r.skeleton, bend, 0.5f, local, Anim::RotationLerp::Nlerp);
    CHECK(NearQ(local[2].rotation, Math::Quat{0, 0, s, c}));
    Anim::SampleClip(r.skeleton, bend, 0.25f, local, Anim::RotationLerp::Nlerp);
    const float nlerpAngle = 2.0f * std::atan2(local[2].rotation.z, local[2].rotation.w);
    Anim::SampleClip(r.skeleton, bend, 0.25f, local);
    const float slerpAngle = 2.0f * std::atan2(local[2].rotation.z, local[2].rotation.w);
    CHECK(slerpAngle == doctest::Approx(0.39269908f).epsilon(1e-5));
    CHECK(std::fabs(nlerpAngle - slerpAngle) > 1e-3f); // nlerp는 각속도가 고르지 않다

    // 첫 키 앞, 마지막 키 뒤는 끝 키로 자른다.
    Anim::SampleClip(r.skeleton, bend, -1.0f, local);
    CHECK(NearQ(local[2].rotation, Math::Quat::Identity()));
    CHECK(Near(local[0].scale, {1, 1, 1}));
    Anim::SampleClip(r.skeleton, bend, 5.0f, local);
    CHECK(NearQ(local[2].rotation, Math::Quat{0, 0, 0.70710678f, 0.70710678f}));
    CHECK(Near(local[0].scale, {1, 3, 1}));

    // CUBICSPLINE을 Linear로 읽은 클립: 탄젠트(9,9,9)가 섞이지 않는다.
    Anim::SampleClip(r.skeleton, r.clips[1], 0.5f, local);
    CHECK(Near(local[1].translation, {0, 1, 0}));

    // 반복 재생 시간 접기.
    CHECK(Anim::LoopClipTime(bend, 2.25) == doctest::Approx(0.25f));
    CHECK(Anim::LoopClipTime(bend, -0.25) == doctest::Approx(0.75f));
    CHECK(Anim::LoopClipTime(bend, 1.0) == doctest::Approx(0.0f));
}

TEST_CASE("Anim skin: hand-computed positions and normals at t = 1")
{
    const Rig r = MakeRig();
    const std::vector<Asset::Vertex> v = SkinAt(r, r.clips[0], 1.0f);
    // 머리말의 손 계산 값을 엔진 좌표(Z 반전)로. 메시 노드의 T(5,0,0)는 들어가지 않는다.
    CHECK(Near(P(v[0]), {2, 0, -2}));
    CHECK(Near(P(v[1]), {1, 2, -2}));
    CHECK(Near(P(v[2]), {1.25f, 2, -2}));
    CHECK(Near(N(v[0]), {0, 0, -1}));
    CHECK(Near(N(v[1]), {0, 0, -1}));
    const float k = 1.0f / std::sqrt(1.16f);
    CHECK(Near(N(v[2]), {-0.4f * k, 1.0f * k, 0}));

    // 행렬을 그대로 쓰면 비균등 스케일에서 노멀이 기운다 (비교용 경로).
    const std::vector<Asset::Vertex> m = SkinAt(r, r.clips[0], 1.0f, Anim::NormalTransform::Matrix);
    const float km = 1.0f / std::sqrt(7.25f);
    CHECK(Near(N(m[2]), {-2.5f * km, 1.0f * km, 0}));
    CHECK(Near(P(m[2]), P(v[2]))); // 위치는 같다

    // 탄젠트는 로더가 만든 것(TANGENT 없음)을 같은 3x3으로 돌린다. 단위 길이, 노멀과 수직.
    for (const Asset::Vertex& x : v)
    {
        const Math::Vec3 t{x.tangent[0], x.tangent[1], x.tangent[2]};
        CHECK(Math::Length(t) == doctest::Approx(1.0f).epsilon(1e-5));
        CHECK(std::fabs(x.tangent[3]) == 1.0f);
    }
}

TEST_CASE("Anim skin: engine result equals glTF-space reference with Z flipped")
{
    // 좌표 변환(0005)을 inverse bind, 노드 TRS, 애니메이션 키에 똑같이 적용했는지 본다: 엔진 결과의 Z를 뒤집으면
    // glTF 좌표에서 따로 계산한 스킨드 위치와 같아야 한다. 범위 밖 시각(클램프)도 넣는다.
    const Rig r = MakeRig();
    const D3 bind[3] = {{1, 0, 2}, {1, 1, 2}, {1, 1.5, 2}};
    const double weights[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0.25, 0.75}}; // (J0, J1, J2)
    for (const float t : {-0.5f, 0.0f, 0.2f, 0.4999f, 0.5f, 0.8f, 1.0f, 1.5f})
    {
        CAPTURE(t);
        const std::vector<Asset::Vertex> v = SkinAt(r, r.clips[0], t);
        for (int i = 0; i < 3; ++i)
        {
            CAPTURE(i);
            const D3 ref = ReferenceSkin(bind[i], weights[i][0], weights[i][1], weights[i][2], t);
            CHECK(Near({v[i].position[0], v[i].position[1], -v[i].position[2]},
                       {static_cast<float>(ref.x), static_cast<float>(ref.y), static_cast<float>(ref.z)}));
        }
    }
}

TEST_CASE("Anim skin: bind pose palette is identity")
{
    const Rig r = MakeRig();
    std::vector<Math::Transform> local(3);
    Anim::BindPoseLocal(r.skeleton, local);
    std::vector<Math::Mat4> world(3);
    std::vector<Math::Mat4> palette(3);
    Anim::ComputeJointWorlds(r.skeleton, local, world);
    Anim::ComputeSkinPalette(r.skeleton, world, palette);
    for (const Math::Mat4& m : palette)
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                CHECK(m.m[i][j] == doctest::Approx(i == j ? 1.0f : 0.0f).epsilon(kTol));
    // 이 수제 에셋은 노드 휴지 TRS가 바인드 포즈와 같다.
    CHECK(Near(local[2].translation, r.skeleton.restLocal[2].translation));
}

TEST_CASE("Anim Mannequiny: skin, clips, weights, bind pose (skipped without assets/external/Mannequiny)")
{
    const std::filesystem::path path =
        std::filesystem::path(MYENGINE_SOURCE_DIR) / "assets/external/Mannequiny/mannequiny-0.3.0.glb";
    if (!std::filesystem::exists(path))
    {
        MESSAGE("Mannequiny가 없어 건너뛴다: tools/fetch-mannequiny.ps1");
        return;
    }
    Asset::Scene scene;
    Asset::GltfLoadStats stats;
    std::string error;
    REQUIRE_MESSAGE(Asset::LoadGltfFile(path, {}, scene, stats, error), error);

    // 기준: 에셋 자체 (M10 문서 "에셋" 절에서 glTF JSON을 직접 읽어 확인한 값).
    CHECK(stats.primitives == 3);
    CHECK(stats.skinnedPrimitives == 3);
    CHECK(stats.vertices == 10366);
    CHECK(stats.skinVertices == 10366);
    CHECK(stats.skins == 1);
    CHECK(stats.joints == 45);
    CHECK(stats.animations == 10);
    CHECK(stats.animationChannels == 10 * 135);
    CHECK(stats.skippedAnimationChannels == 0);

    // 가중치 합: 원본이 float이고 합 오차가 5e-8 이하다. 정규화 뒤 float 반올림만 남는다 (1e-6).
    double maxSumErr = 0.0;
    for (const Asset::SkinVertex& s : scene.skinVertices)
    {
        double sum = 0.0;
        for (int k = 0; k < 4; ++k)
        {
            sum += s.weights[k];
            CHECK(s.joints[k] < 45);
        }
        maxSumErr = std::max(maxSumErr, std::fabs(sum - 1.0));
    }
    CHECK(maxSumErr < 1e-6);

    Anim::Skeleton skeleton;
    REQUIRE_MESSAGE(Anim::BuildSkeleton(scene, 0, skeleton, error), error);
    CHECK(skeleton.JointCount() == 45);
    int roots = 0;
    for (const int32_t p : skeleton.parents)
        roots += p < 0 ? 1 : 0;
    CHECK(roots == 1);
    CHECK(skeleton.names[skeleton.evalOrder[0]] == "pelvis");

    // 클립 이름과 길이 (키 시간 1/30초 ~ 마지막 키, 30 fps).
    struct Expected
    {
        const char* name;
        float length;
    };
    const Expected expected[] = {
        {"air_jump_anticipation", 7 / 30.0f}, {"dash", 20 / 30.0f},        {"fight_kick", 36 / 30.0f}, {"idle", 40 / 30.0f},
        {"air_land", 36 / 30.0f},             {"fight_idle", 44 / 30.0f},  {"air_jump", 7 / 30.0f},    {"fight_punch", 14 / 30.0f},
        {"idle_to_fight", 14 / 30.0f},        {"run", 18 / 30.0f},
    };
    REQUIRE(scene.animations.size() == 10);
    for (size_t i = 0; i < 10; ++i)
    {
        CAPTURE(expected[i].name);
        CHECK(scene.animations[i].name == expected[i].name);
        CHECK(scene.animations[i].startTime == doctest::Approx(1 / 30.0f).epsilon(1e-5));
        CHECK(scene.animations[i].endTime - scene.animations[i].startTime == doctest::Approx(expected[i].length).epsilon(1e-5));
        CHECK(Anim::BuildClip(scene, scene.animations[i], skeleton).ignoredChannels == 0);
    }

    // 바인드 포즈(inverseBind로 만든 local)의 팔레트는 단위 행렬이고, 그 팔레트로 스키닝하면 바인드 정점이 그대로 나온다.
    // 오차는 inverse bind 역행렬 → TRS 분해 → 다시 합성하는 float 왕복이다 (관측 2.9e-6, 허용 1e-4).
    std::vector<Math::Transform> local(45);
    std::vector<Math::Mat4> world(45);
    std::vector<Math::Mat4> palette(45);
    Anim::BindPoseLocal(skeleton, local);
    Anim::ComputeJointWorlds(skeleton, local, world);
    Anim::ComputeSkinPalette(skeleton, world, palette);
    float maxPal = 0.0f;
    for (const Math::Mat4& m : palette)
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                maxPal = std::max(maxPal, std::fabs(m.m[i][j] - (i == j ? 1.0f : 0.0f)));
    CHECK(maxPal < 1e-4f);
    std::vector<Asset::Vertex> skinned(scene.vertices.size());
    CHECK(Anim::SkinMesh(scene, 0, palette, skinned) == 10366);
    float maxPos = 0.0f;
    for (size_t i = 0; i < skinned.size(); ++i)
        maxPos = std::max(maxPos, Math::Length(P(skinned[i]) - P(scene.vertices[i])));
    CHECK(maxPos < 1e-4f);

    // 노드 휴지 TRS는 바인드 포즈가 아니다 (Mannequiny의 특성, 결정 0069).
    Anim::ComputeJointWorlds(skeleton, skeleton.restLocal, world);
    Anim::ComputeSkinPalette(skeleton, world, palette);
    float maxRest = 0.0f;
    for (const Math::Mat4& m : palette)
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                maxRest = std::max(maxRest, std::fabs(m.m[i][j] - (i == j ? 1.0f : 0.0f)));
    CHECK(maxRest > 1.0f);

    // run 클립을 돌리면 키 1.79 m 캐릭터가 바닥 근처에 서 있다: 스킨드 정점이 높이 -0.2~2.0 m, 수평 ±1.5 m 안에 있다.
    const Anim::Clip run = Anim::BuildClip(scene, scene.animations[9], skeleton);
    for (const float phase : {0.0f, 0.25f, 0.5f, 0.75f})
    {
        CAPTURE(phase);
        Anim::SampleClip(skeleton, run, run.startTime + run.Duration() * phase, local);
        Anim::ComputeJointWorlds(skeleton, local, world);
        Anim::ComputeSkinPalette(skeleton, world, palette);
        Anim::SkinMesh(scene, 0, palette, skinned);
        Asset::Bounds b;
        for (const Asset::Vertex& x : skinned)
            b.Add(P(x));
        CHECK(b.min.y > -0.2f);
        CHECK(b.max.y < 2.0f);
        CHECK(b.max.y > 1.2f);
        CHECK(b.min.x > -1.5f);
        CHECK(b.max.x < 1.5f);
        CHECK(b.min.z > -1.5f);
        CHECK(b.max.z < 1.5f);
    }
}
