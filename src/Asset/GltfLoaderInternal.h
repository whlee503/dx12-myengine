#pragma once

// GltfLoader.cpp와 GltfLoaderSkin.cpp가 같이 쓰는 내부 선언 (공개 헤더 아님, cgltf에 기댄다).
// - GltfLoader.cpp: 파싱, primitive·머티리얼·이미지·노드, 단계 시간 (Sponza 경로)
// - GltfLoaderSkin.cpp: 스킨 정점(JOINTS_0/WEIGHTS_0), 스킨, 애니메이션 채널 (M10-1, 결정 0068)

#include "Asset/GltfLoader.h"

#include <cgltf.h>

#include <cstdint>
#include <string>
#include <vector>

namespace Asset::GltfLoaderInternal
{
    template <typename T>
    int32_t IndexOf(const T* base, const T* item)
    {
        return item ? static_cast<int32_t>(item - base) : -1;
    }

    inline bool UnpackFloats(const cgltf_accessor* acc, size_t components, size_t vertexCount, std::vector<float>& out)
    {
        if (!acc || acc->count != vertexCount || cgltf_num_components(acc->type) != components)
            return false;
        out.resize(vertexCount * components);
        return cgltf_accessor_unpack_floats(acc, out.data(), out.size()) == out.size();
    }

    // primitive를 읽으며 모으는 것 중 파일 하나에 경고 한 줄로 충분한 것.
    struct PrimitiveNotes
    {
        uint32_t colorPrimitives = 0;     // COLOR_0이 있는 primitive (읽지 않는다)
        uint64_t renormalizedSkinVertices = 0; // 가중치 합이 1에서 1e-3 넘게 벗어나 다시 나눈 정점
        uint64_t zeroWeightSkinVertices = 0;   // 가중치가 모두 0이라 첫 관절에 1을 준 정점
    };

    // JOINTS_0 + WEIGHTS_0 → SkinVertex. 가중치는 음수를 0으로 자르고 합 1로 나눈다 (0068).
    bool ReadSkinVertices(const cgltf_accessor* jointsAcc, const cgltf_accessor* weightsAcc, size_t vertexCount,
                          std::vector<SkinVertex>& out, PrimitiveNotes& notes, std::string& why);

    // scene.skins를 채우고, 스킨드 노드의 메시가 관절 수를 넘는 인덱스를 쓰면 그 영향을 버린다. scene.nodes와 meshes가 먼저 있어야 한다.
    void LoadSkins(const cgltf_data* data, Scene& scene, GltfLoadStats& stats);

    // scene.animations를 채운다 (translation, rotation, scale. STEP, LINEAR, CUBICSPLINE은 키 값만).
    void LoadAnimations(const cgltf_data* data, Scene& scene, GltfLoadStats& stats);
}
