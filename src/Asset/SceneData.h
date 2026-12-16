#pragma once

// glTF 로더의 출력. GPU와 무관한 CPU 데이터다 (M2-4가 이것을 GPU 리소스로 올린다).
//
// 좌표계: 로더가 glTF(오른손, +Y 위, +Z 앞)를 엔진 규약(왼손, +Y 위, +Z 앞, 결정 0005)으로 바꿔 둔다.
//   - 위치, 노멀, 탄젠트 xyz, 노드 평행 이동: Z 성분을 뒤집는다.
//   - 탄젠트 w: 부호를 뒤집는다. 셰이더는 bitangent = cross(normal, tangent.xyz) * tangent.w로 그대로 쓴다.
//   - 노드 회전 쿼터니언 (x, y, z, w) → (-x, -y, z, w). 행렬은 S * M * S (S = diag(1, 1, -1, 1)).
//   - 삼각형 감기: 인덱스 (i0, i1, i2) → (i0, i2, i1). 바깥에서 볼 때 시계 방향이 앞면이다
//     (D3D 기본 FrontCounterClockwise = FALSE, src/Renderer/Mesh.h와 같다).
//   - UV는 바꾸지 않는다. glTF와 D3D 모두 (0, 0)이 이미지 왼쪽 위다.
//   - 스킨의 inverse bind 행렬은 노드 행렬과 같이 S * M * S, 애니메이션 키는 노드 TRS와 같은 규칙이다.
// 근거: docs/decisions/0005-math-conventions.md, docs/decisions/0016-gltf-parser-and-image-decoder.md,
//       docs/decisions/0068-skin-data-in-scene.md

#include "Math/Matrix.h"
#include "Math/Transform.h"
#include "Math/Vector.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Asset
{
    // 정점 하나, 48바이트. 씬 전체가 정점 배열 하나를 공유한다 (Scene::vertices).
    // HLSL 입력 배치: POSITION float3 @0, NORMAL float3 @12, TANGENT float4 @24, TEXCOORD0 float2 @40.
    struct Vertex
    {
        float position[3];
        float normal[3];
        float tangent[4]; // xyz: 단위 탄젠트, w: ±1 (bitangent = cross(normal, tangent.xyz) * w)
        float uv[2];      // TEXCOORD_0
    };
    static_assert(sizeof(Vertex) == 48, "Vertex 배치가 바뀌면 HLSL 입력 배치도 바꿔야 한다");

    // 스킨드 정점의 관절 영향 4개 (glTF JOINTS_0, WEIGHTS_0), 24바이트. Vertex와 따로 둔 정점 스트림이다
    // (Scene::skinVertices). 스킨드 primitive의 정점 i는 skinVertices[firstSkinVertex + i]와 짝이다.
    // - joints: Skin::joints 안의 인덱스 (= 관절 행렬 팔레트 인덱스). 가중치가 0인 칸은 0이다.
    // - weights: 로더가 합 1로 다시 정규화한다. 정규화 정수(UNSIGNED_BYTE, UNSIGNED_SHORT)도 float로 푼다.
    // 근거: docs/decisions/0068-skin-data-in-scene.md
    struct SkinVertex
    {
        uint16_t joints[4];
        float weights[4];
    };
    static_assert(sizeof(SkinVertex) == 24, "SkinVertex 배치가 바뀌면 스키닝 입력 배치도 바꿔야 한다");

    struct Bounds
    {
        Math::Vec3 min{3.402823e+38f};
        Math::Vec3 max{-3.402823e+38f};

        bool IsValid() const { return min.x <= max.x && min.y <= max.y && min.z <= max.z; }
        void Add(const Math::Vec3& p);
        void Add(const Bounds& b);
    };

    // glTF primitive 하나 = 그리기 호출 하나. 인덱스는 Scene::indices 안의 구간이고,
    // 값은 이 primitive의 정점 구간 시작(baseVertex) 기준이다.
    // DrawIndexedInstanced(indexCount, 1, firstIndex, baseVertex, 0)로 그대로 그린다.
    struct Primitive
    {
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        uint32_t baseVertex = 0;
        uint32_t vertexCount = 0;
        int32_t material = -1; // Scene::materials 인덱스. -1이면 기본 머티리얼
        // Scene::skinVertices 안의 시작 (vertexCount개). -1이면 스킨 속성이 없는 primitive다.
        int32_t firstSkinVertex = -1;
        Bounds bounds;         // 메시 로컬 공간 (변환 후). 스킨드 primitive는 바인드 포즈 기준이다
        bool generatedNormals = false;  // glTF에 NORMAL이 없어 로더가 만들었다
        bool generatedTangents = false; // glTF에 TANGENT가 없어 로더가 만들었다
    };

    struct Mesh
    {
        std::string name;
        uint32_t firstPrimitive = 0; // Scene::primitives 안의 구간
        uint32_t primitiveCount = 0;
    };

    // 텍스처 참조. texture는 Scene::textures 인덱스, -1이면 없음.
    struct TextureRef
    {
        int32_t texture = -1;
        uint32_t texCoord = 0; // glTF texCoord. 로더는 TEXCOORD_0만 정점에 담는다 (0이 아니면 경고).
    };

    enum class AlphaMode : uint8_t
    {
        Opaque,
        Mask,
        Blend,
    };

    // glTF metallic-roughness 머티리얼. 팩터 기본값은 glTF 명세의 기본값이다.
    struct Material
    {
        std::string name;
        float baseColorFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        TextureRef baseColorTexture; // sRGB
        float metallicFactor = 1.0f;
        float roughnessFactor = 1.0f;
        TextureRef metallicRoughnessTexture; // 선형. G = roughness, B = metallic
        TextureRef normalTexture;            // 선형. 탄젠트 공간, +Y 위 (glTF 규약)
        float normalScale = 1.0f;
        TextureRef occlusionTexture; // 선형. R 채널
        float occlusionStrength = 1.0f;
        TextureRef emissiveTexture; // sRGB
        float emissiveFactor[3] = {0.0f, 0.0f, 0.0f};
        AlphaMode alphaMode = AlphaMode::Opaque;
        float alphaCutoff = 0.5f; // AlphaMode::Mask일 때만 쓴다
        bool doubleSided = false;
    };

    enum class Filter : uint8_t
    {
        Linear,
        Nearest,
    };

    enum class Wrap : uint8_t
    {
        Repeat,
        MirroredRepeat,
        ClampToEdge,
    };

    // glTF sampler. 값이 없으면 glTF 명세대로 래핑은 Repeat이고, 필터는 구현이 정한다 (여기서는 Linear).
    struct Sampler
    {
        Filter magFilter = Filter::Linear;
        Filter minFilter = Filter::Linear;
        Filter mipFilter = Filter::Linear;
        bool useMips = true; // minFilter가 NEAREST나 LINEAR(밉 없음)이면 false
        Wrap wrapU = Wrap::Repeat;
        Wrap wrapV = Wrap::Repeat;
    };

    // glTF texture = 이미지 + 샘플러.
    struct Texture
    {
        int32_t image = -1;   // Scene::images 인덱스
        int32_t sampler = -1; // Scene::samplers 인덱스. -1이면 기본 Sampler{}
    };

    // 이미지를 어떤 머티리얼 슬롯이 참조하는지. 색 공간을 정하는 근거다.
    enum ImageUsage : uint32_t
    {
        ImageUsage_None = 0,
        ImageUsage_BaseColor = 1u << 0,
        ImageUsage_Emissive = 1u << 1,
        ImageUsage_Normal = 1u << 2,
        ImageUsage_MetallicRoughness = 1u << 3,
        ImageUsage_Occlusion = 1u << 4,
    };

    enum class PixelFormat : uint8_t
    {
        Unknown,
        RGBA8, // 4바이트/픽셀, 행 사이 여백 없음 (rowPitch = width * 4). DXGI_FORMAT_R8G8B8A8_UNORM(_SRGB)
    };

    // 디코드한 이미지. 밉은 없다 (밉 1개). 밉 생성은 M2-4 몫이다 (결정 0019).
    struct Image
    {
        std::string name; // glTF image name, 없으면 uri
        std::string uri;  // 외부 파일이면 상대 경로, 내장이면 빈 문자열
        uint32_t width = 0;
        uint32_t height = 0;
        PixelFormat format = PixelFormat::Unknown;
        // baseColor나 emissive가 참조하면 true. 선형 슬롯(normal, metallicRoughness, occlusion)과 함께 참조되면
        // usage에 둘 다 남고 srgb는 true다. 그런 이미지는 LoadStats::mixedColorSpaceImages로 센다.
        bool srgb = false;
        uint32_t usage = ImageUsage_None;
        uint8_t sourceChannels = 0;  // 디코드 전 채널 수 (3이면 알파를 255로 채웠다)
        uint64_t encodedBytes = 0;   // 원본 파일(또는 내장 데이터) 크기
        std::vector<uint8_t> pixels; // width * height * 4
    };

    struct Node
    {
        std::string name;
        int32_t parent = -1; // Scene::nodes 인덱스
        int32_t mesh = -1;   // Scene::meshes 인덱스
        int32_t skin = -1;   // Scene::skins 인덱스. glTF 규격대로 스킨드 메시는 이 노드의 world를 쓰지 않는다
        Math::Mat4 local;    // 부모 기준 (변환 후, 행 벡터 규약)
        Math::Mat4 world;    // local * parent.world
        // local의 TRS (변환 후). 애니메이션 채널이 없는 성분의 값이다. glTF matrix 노드는 행렬을 분해한 값이고,
        // 전단이 있어 TRS로 표현되지 않으면 hasMatrix와 함께 근사다 (glTF 규격상 애니메이션 대상 노드는 matrix를 쓰지 않는다).
        Math::Transform rest;
        bool hasMatrix = false;
    };

    // glTF skin. 관절 노드 목록과 관절마다의 inverse bind 행렬이다.
    // 관절 행렬(팔레트) = inverseBind[j] * world(joints[j]) (행 벡터 규약, 정점에 inverse bind를 먼저 적용).
    struct Skin
    {
        std::string name;
        std::vector<uint32_t> joints;        // Scene::nodes 인덱스. SkinVertex::joints가 이 배열의 인덱스다
        std::vector<Math::Mat4> inverseBind; // joints와 같은 길이 (변환 후). glTF에 없으면 단위 행렬
        int32_t skeleton = -1;               // glTF skin.skeleton (참고용, 계층 계산에 쓰지 않는다)
    };

    enum class AnimationPath : uint8_t
    {
        Translation,
        Rotation,
        Scale,
    };

    // 로더가 읽는 보간. CUBICSPLINE은 키 값(가운데 칸)만 남겨 Linear로 읽고 경고한다.
    enum class AnimationInterpolation : uint8_t
    {
        Step,
        Linear,
    };

    // glTF animation channel + 그 sampler. 키 시간은 초, 엄격히 증가한다.
    // values는 키마다 3개(Translation, Scale) 또는 4개(Rotation, x y z w, 단위 길이로 정규화)이고 엔진 좌표로 바꿔 둔다.
    struct AnimationChannel
    {
        uint32_t node = 0; // Scene::nodes 인덱스
        AnimationPath path = AnimationPath::Translation;
        AnimationInterpolation interpolation = AnimationInterpolation::Linear;
        std::vector<float> times;
        std::vector<float> values;
    };

    struct Animation
    {
        std::string name;
        std::vector<AnimationChannel> channels;
        float startTime = 0.0f; // 모든 채널의 첫 키 시간 중 최소
        float endTime = 0.0f;   // 모든 채널의 마지막 키 시간 중 최대
    };

    struct Scene
    {
        std::vector<Vertex> vertices;
        std::vector<uint32_t> indices;
        std::vector<Primitive> primitives;
        std::vector<Mesh> meshes;
        std::vector<Material> materials;
        std::vector<Texture> textures;
        std::vector<Sampler> samplers;
        std::vector<Image> images;
        std::vector<Node> nodes;
        std::vector<SkinVertex> skinVertices; // 스킨드 primitive만. 스킨이 없는 씬은 비어 있다
        std::vector<Skin> skins;
        std::vector<Animation> animations;
        // 메시를 가진 노드. 그릴 때 이 목록을 돈다 (기본 씬에 속한 노드만).
        std::vector<uint32_t> meshNodes;
        Bounds worldBounds; // 기본 씬의 메시 노드를 월드로 옮긴 AABB
    };
}
