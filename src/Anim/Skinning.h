#pragma once

// CPU 선형 블렌드 스키닝(LBS) 기준 구현 (M10-1). M10-2의 GPU 스키닝 결과와 비교하는 기준이자
// CPU 대 GPU 스키닝 측정의 CPU 쪽이다. 근거: docs/decisions/0069-cpu-pose-sampling-and-skinning.md
//
// 정점마다 B = sum(w_k * palette[j_k]) (가중치 합 1, 로더가 정규화)를 만들고
// - 위치: p * B
// - 노멀: InverseTranspose면 n * cof(B3x3) * sign(det)를 정규화 (= n * (B3x3)^-T 방향). 비균등 스케일에서도 면에 수직이다.
//         Matrix면 n * B3x3을 정규화 (비교용, 비균등 스케일에서 기운다).
// - 탄젠트: xyz * B3x3을 정규화, w에 sign(det)를 곱한다 (거울상 관절에서 손잡이가 뒤집힘).
// - uv: 그대로.
// 출력은 Asset::Vertex(48바이트)라 기존 정점 입력 배치로 그릴 수 있다.

#include "Asset/SceneData.h"
#include "Math/Matrix.h"

#include <cstdint>
#include <span>

namespace Anim
{
    enum class NormalTransform : uint8_t
    {
        InverseTranspose,
        Matrix,
    };

    // bind와 influences는 같은 정점 수, out도 같은 수. palette는 influences의 관절 인덱스를 모두 담아야 한다.
    void SkinVertices(std::span<const Asset::Vertex> bind, std::span<const Asset::SkinVertex> influences,
                      std::span<const Math::Mat4> palette, std::span<Asset::Vertex> out,
                      NormalTransform normals = NormalTransform::InverseTranspose);

    // scene.meshes[mesh]의 스킨드 primitive를 모두 스키닝해 out(scene.vertices와 같은 길이)의 같은 자리에 쓴다.
    // 스킨이 없는 primitive는 건드리지 않는다. 돌려준 값은 스키닝한 정점 수다.
    uint64_t SkinMesh(const Asset::Scene& scene, uint32_t mesh, std::span<const Math::Mat4> palette, std::span<Asset::Vertex> out,
                      NormalTransform normals = NormalTransform::InverseTranspose);
}
