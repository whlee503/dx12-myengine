#pragma once

// glTF 2.0(.gltf, .glb) → Asset::Scene. 파서는 cgltf, 이미지 디코드는 WIC다.
// 근거: docs/decisions/0016-gltf-parser-and-image-decoder.md
//
// 지원 범위는 Sponza 같은 정적 씬과 스킨드 캐릭터 하나(M10, Mannequiny)를 올리는 데 필요한 만큼이다 (PLAN "하지 않을 것").
// - primitive: 삼각형 목록만. 다른 모드(점, 선, strip, fan)는 건너뛰고 경고를 남긴다.
// - 정점: POSITION(필수), NORMAL, TANGENT, TEXCOORD_0. 없는 노멀과 탄젠트는 생성한다.
//   COLOR_0, TEXCOORD_1 이상은 읽지 않는다 (COLOR_0이 있으면 경고 하나).
// - 스킨 정점: JOINTS_0 + WEIGHTS_0 (영향 4개)를 Scene::skinVertices에 담는다. JOINTS_1/WEIGHTS_1은 경고하고 버린다.
// - 스킨: 관절 노드, inverse bind 행렬. 애니메이션: translation, rotation, scale 채널, STEP과 LINEAR 보간.
//   CUBICSPLINE은 키 값만 Linear로 읽고, morph target weights 채널은 건너뛴다 (둘 다 경고).
//   근거: docs/decisions/0068-skin-data-in-scene.md
// - 머티리얼: metallic-roughness 코어. 확장(KHR_*)과 텍스처 변환은 읽지 않는다.
// - 이미지: 외부 파일, data URI, bufferView(GLB). 모두 RGBA8로 디코드한다. 밉은 만들지 않는다.
// - 모프 타깃, 카메라, 라이트는 읽지 않는다.

#include "Asset/SceneData.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Asset
{
    struct GltfLoadOptions
    {
        bool decodeImages = true;     // false면 Image의 크기, 픽셀은 비워 두고 메타데이터만 채운다
        uint32_t decodeThreads = 0;   // 0이면 std::thread::hardware_concurrency()
        bool generateMissingTangents = true;
    };

    // 단계별 시간 (ms, QPC). total은 함수 전체다.
    struct GltfLoadTimings
    {
        double parseMs = 0.0;       // .gltf 읽기 + JSON 파싱
        double buffersMs = 0.0;     // .bin 읽기 + cgltf_validate
        double sceneMs = 0.0;       // 정점, 인덱스 변환과 생성, 머티리얼, 노드, 스킨, 애니메이션
        double imageReadMs = 0.0;   // 이미지 파일 읽기 (내장 이미지는 base64 디코드)
        double imageDecodeMs = 0.0; // WIC 디코드 (decodeThreads 스레드)
        double totalMs = 0.0;
    };

    struct GltfLoadStats
    {
        uint32_t meshes = 0;
        uint32_t primitives = 0;
        uint32_t materials = 0;
        uint32_t textures = 0;
        uint32_t samplers = 0;
        uint32_t images = 0;
        uint32_t nodes = 0;
        uint32_t skins = 0;
        uint32_t joints = 0; // 모든 스킨의 관절 수 합
        uint32_t animations = 0;
        uint32_t animationChannels = 0;    // 읽은 채널 (건너뛴 것 제외)
        uint32_t skippedAnimationChannels = 0; // weights 채널, 대상 노드 없음, 키 이상
        uint32_t skinnedPrimitives = 0;
        uint64_t vertices = 0;
        uint64_t indices = 0;
        uint64_t vertexBytes = 0;
        uint64_t indexBytes = 0;
        uint64_t skinVertices = 0;
        uint64_t skinVertexBytes = 0;
        uint64_t animationKeyBytes = 0; // 모든 채널의 times + values
        uint64_t imageEncodedBytes = 0; // 이미지 파일 크기 합
        uint64_t imagePixelBytes = 0;   // 디코드한 RGBA8 합 (밉 제외)
        uint32_t generatedNormalPrimitives = 0;
        uint32_t generatedTangentPrimitives = 0;
        uint32_t skippedPrimitives = 0;
        uint32_t mixedColorSpaceImages = 0; // sRGB 슬롯과 선형 슬롯이 함께 참조한 이미지
        uint32_t decodeThreads = 0;
        std::vector<std::string> warnings;
        GltfLoadTimings timings;
    };

    // 실패하면 false를 돌려주고 error에 이유를 적는다. 실패해도 out은 비어 있지 않을 수 있다 (쓰지 않는다).
    bool LoadGltfFile(const std::filesystem::path& path, const GltfLoadOptions& options, Scene& out, GltfLoadStats& stats,
                      std::string& error);

    // 메모리의 .gltf(JSON)나 .glb. 상대 URI(외부 .bin, 이미지)는 baseDir 기준이다. data URI만 쓰면 baseDir는 비워도 된다.
    bool LoadGltfMemory(const void* data, size_t size, const std::filesystem::path& baseDir, const GltfLoadOptions& options,
                        Scene& out, GltfLoadStats& stats, std::string& error);
}
