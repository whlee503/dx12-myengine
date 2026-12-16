// glTF(오른손) → 엔진(왼손) 좌표 변환 함수 검사 (src/Asset/CoordinateConversion.h).
// 기준: 같은 물리 변환을 glTF 좌표에서 적용한 뒤 엔진 좌표로 옮긴 것과, 엔진 좌표로 옮긴 뒤 변환한 결과가 같아야 한다.

#include "Asset/CoordinateConversion.h"
#include "Math/Transform.h"

#include <doctest/doctest.h>

#include <cmath>

namespace
{
    constexpr float Tol = 1e-6f;

    bool Near(const Math::Vec3& a, const Math::Vec3& b, float tol = Tol)
    {
        return std::fabs(a.x - b.x) <= tol && std::fabs(a.y - b.y) <= tol && std::fabs(a.z - b.z) <= tol;
    }

    // glTF(오른손) 쿼터니언으로 벡터를 돌린다: v' = q v q*. 성분 공식은 손잡이와 무관하다.
    Math::Vec3 RotateGltf(float qx, float qy, float qz, float qw, const Math::Vec3& v)
    {
        const Math::Vec3 u{qx, qy, qz};
        // 오른손 외적 공식은 Math::Cross와 같은 성분식이다. 차이는 좌표를 어느 손잡이로 해석하느냐뿐이다.
        const Math::Vec3 t = Math::Cross(u, v) * 2.0f;
        return v + t * qw + Math::Cross(u, t);
    }
}

TEST_CASE("Asset coord: point and direction flip Z")
{
    CHECK(Near(Asset::ToEnginePoint(1.0f, 2.0f, 3.0f), {1.0f, 2.0f, -3.0f}));
    const Math::Vec4 t = Asset::ToEngineTangent(0.0f, 0.6f, 0.8f, 1.0f);
    CHECK(t.x == 0.0f);
    CHECK(t.y == doctest::Approx(0.6f));
    CHECK(t.z == doctest::Approx(-0.8f));
    CHECK(t.w == -1.0f);
}

TEST_CASE("Asset coord: rotation conversion matches S R S")
{
    // glTF Y축 +90도: 오른손에서 +Z를 +X로 보낸다. 물리적으로 glTF +Z는 엔진 -Z다.
    const float s = std::sqrt(0.5f);
    const Math::Quat q = Asset::ToEngineRotation(0.0f, s, 0.0f, s);
    // 엔진 -Z(= glTF +Z)는 엔진 +X(= glTF +X)로 가야 한다.
    CHECK(Near(q.RotateVector({0.0f, 0.0f, -1.0f}), {1.0f, 0.0f, 0.0f}));

    // 임의 회전: glTF에서 돌린 뒤 옮긴 것 == 옮긴 뒤 엔진 쿼터니언으로 돌린 것.
    const float axisLen = std::sqrt(0.2f * 0.2f + 0.5f * 0.5f + 0.7f * 0.7f);
    const float half = 0.6f;
    const float qx = 0.2f / axisLen * std::sin(half);
    const float qy = -0.5f / axisLen * std::sin(half);
    const float qz = 0.7f / axisLen * std::sin(half);
    const float qw = std::cos(half);
    const Math::Quat engineQ = Asset::ToEngineRotation(qx, qy, qz, qw);
    const Math::Vec3 vectors[] = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.3f, -0.4f, 2.0f}};
    for (const Math::Vec3& v : vectors)
    {
        const Math::Vec3 expected = Asset::ToEnginePoint(RotateGltf(qx, qy, qz, qw, v));
        CHECK(Near(engineQ.RotateVector(Asset::ToEnginePoint(v)), expected));
    }
}

TEST_CASE("Asset coord: matrix conversion matches TRS conversion")
{
    // glTF TRS: T = (1, 2, 3), R = 축 (0, 1, 0) 90도, S = (2, 3, 4).
    const float s = std::sqrt(0.5f);
    // 같은 TRS를 glTF 열 우선 행렬로 적는다: M = T * R * S (열 벡터). R_y(90) = [0 0 1; 0 1 0; -1 0 0].
    const float gltfMatrix[16] = {
        0.0f, 0.0f, -2.0f, 0.0f, // 열 0 = R * (2, 0, 0)
        0.0f, 3.0f, 0.0f, 0.0f,  // 열 1 = R * (0, 3, 0)
        4.0f, 0.0f, 0.0f, 0.0f,  // 열 2 = R * (0, 0, 4)
        1.0f, 2.0f, 3.0f, 1.0f,  // 열 3 = 평행 이동
    };
    const Math::Mat4 fromMatrix = Asset::ToEngineMatrix(gltfMatrix);

    Math::Transform trs;
    trs.scale = {2.0f, 3.0f, 4.0f};
    trs.rotation = Asset::ToEngineRotation(0.0f, s, 0.0f, s);
    trs.translation = Asset::ToEnginePoint(1.0f, 2.0f, 3.0f);
    const Math::Mat4 fromTrs = trs.ToMatrix();

    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            CHECK(fromMatrix.m[r][c] == doctest::Approx(fromTrs.m[r][c]).epsilon(1e-6));

    // 점 하나를 직접 계산한 값과도 비교한다. glTF: p = (1, 1, 1) → S → (2, 3, 4) → R → (4, 3, -2) → T → (5, 5, 1).
    CHECK(Near(fromMatrix.TransformPoint(Asset::ToEnginePoint(1.0f, 1.0f, 1.0f)), Asset::ToEnginePoint(5.0f, 5.0f, 1.0f), 1e-5f));
}
