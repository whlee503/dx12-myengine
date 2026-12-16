#pragma once

// glTF에 노멀이나 탄젠트가 없는 primitive를 위한 생성 함수. 엔진 좌표(변환 후)와 엔진 감기 순서에서 동작한다.
// - 앞면 삼각형 (i0, i1, i2)의 면 노멀은 Cross(p1 - p0, p2 - p0) 방향이다 (바깥에서 시계 방향, 왼손).
// - 탄젠트는 +u 방향, w는 bitangent = cross(n, t) * w가 +v 반대 방향(-dP/dv)이 되도록 정한다.
//   glTF의 UV는 v가 아래로 증가하므로, -dP/dv는 텍스처의 "위"다. 노멀 맵의 +Y(녹색)가 이 방향이다.
//   Sponza의 내장 탄젠트와 같은 부호를 내는지 myengine_asset_info --check-tangents로 확인했다 (결정 0016).

#include "Asset/SceneData.h"

#include <cstdint>
#include <span>

namespace Asset
{
    // 면적 가중 평균 노멀. 퇴화 삼각형만 닿은 정점은 (0, 1, 0)이 된다.
    // indices는 vertices 기준 인덱스(0부터)다.
    void GenerateNormals(std::span<Vertex> vertices, std::span<const uint32_t> indices);

    // UV 기반 탄젠트 (삼각형마다 dP/du, dP/dv를 누적한 뒤 정점 노멀에 직교화).
    // UV가 퇴화해 방향을 못 정한 정점은 노멀에 수직인 임의의 방향, w = 1이 된다.
    void GenerateTangents(std::span<Vertex> vertices, std::span<const uint32_t> indices);
}
