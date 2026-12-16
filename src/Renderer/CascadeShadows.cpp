#include "Renderer/CascadeShadows.h"

#include <algorithm>
#include <cmath>

float CascadeShadows::SplitDistance(uint32_t index, uint32_t count, float nearZ, float farZ, float lambda)
{
    if (index == 0)
    {
        return nearZ;
    }
    if (index >= count)
    {
        return farZ;
    }
    const float t = static_cast<float>(index) / static_cast<float>(count);
    const float logSplit = nearZ * std::pow(farZ / nearZ, t);
    const float uniformSplit = nearZ + (farZ - nearZ) * t;
    return lambda * logSplit + (1.0f - lambda) * uniformSplit;
}

Math::Mat4 CascadeShadows::LightView(const Math::Vec3& lightDirection)
{
    const Math::Vec3 direction = Math::Normalize(lightDirection);
    // 빛이 거의 수직이면 Y 위 벡터와 나란해진다.
    const Math::Vec3 up = std::fabs(direction.y) > 0.99f ? Math::Vec3::UnitZ() : Math::Vec3::UnitY();
    return Math::Mat4::LookToLH(Math::Vec3::Zero(), direction, up);
}

void CascadeShadows::SliceBoundingSphere(float fovY, float aspect, float sliceNear, float sliceFar, float& centerDepth, float& radius)
{
    // 시선 깊이 d의 절두체 단면 꼭짓점은 축에서 d × sqrt(k)만큼 떨어져 있다 (k = tan²(fovY/2) × (1 + aspect²)).
    // 가까운 면과 먼 면의 꼭짓점에서 거리가 같은 축 위의 점: z = (near + far)(1 + k) / 2. 그것이 먼 면 너머면 먼 면 중심이 중심이다.
    const float tanHalf = std::tan(0.5f * fovY);
    const float k = tanHalf * tanHalf * (1.0f + aspect * aspect);
    const float z = std::min(0.5f * (sliceNear + sliceFar) * (1.0f + k), sliceFar);
    const float farOffset = sliceFar - z;
    centerDepth = z;
    radius = std::sqrt(farOffset * farOffset + sliceFar * sliceFar * k);
}

CascadeShadows::Result CascadeShadows::Compute(const Settings& settings, const Camera& camera, const Math::Vec3& lightDirection)
{
    Result result;
    result.count = std::clamp(settings.cascadeCount, 1u, kMaxCascades);
    result.maxDistance = std::min(settings.maxDistance, camera.farZ);
    result.lightView = LightView(lightDirection);

    // 카메라 월드 위치와 시선 방향: 뷰 행렬의 역(카메라 월드 행렬)의 3행과 2행.
    const Math::Mat4 cameraWorld = camera.view.Inverse();
    result.cameraPosition = cameraWorld.Row(3).Xyz();
    result.cameraForward = Math::Normalize(cameraWorld.Row(2).Xyz());

    const float mapSize = static_cast<float>(std::max(settings.mapSize, 16u));
    float previousBlend = 0.0f;
    for (uint32_t i = 0; i < result.count; ++i)
    {
        Cascade& cascade = result.cascades[i];
        cascade.splitNear = SplitDistance(i, result.count, camera.nearZ, result.maxDistance, settings.splitLambda);
        cascade.splitFar = SplitDistance(i + 1, result.count, camera.nearZ, result.maxDistance, settings.splitLambda);
        // 앞 캐스케이드의 경계 띠(그 끝에서 이 캐스케이드와 섞는 구간)도 이 캐스케이드가 덮어야 한다.
        const float coverNear = std::max(cascade.splitNear - previousBlend, camera.nearZ);
        previousBlend = settings.blendFraction * (cascade.splitFar - cascade.splitNear);

        float centerDepth = 0.0f;
        float sphereRadius = 0.0f;
        SliceBoundingSphere(camera.fovY, camera.aspect, coverNear, cascade.splitFar, centerDepth, sphereRadius);
        // 테두리: 원래 구가 mapSize - 2 × kBorderTexels 텍셀 안에 들어가게 반지름을 늘린다.
        const float radius = sphereRadius * mapSize / (mapSize - 2.0f * kBorderTexels);
        const float texel = 2.0f * radius / mapSize;

        const Math::Vec3 centerWorld = result.cameraPosition + result.cameraForward * centerDepth;
        Math::Vec3 center = result.lightView.TransformPoint(centerWorld);
        if (settings.stabilize)
        {
            // 텍셀 격자로 내린다. 직교 투영의 왼쪽 = center.x - radius = (n - mapSize/2) × texel이 되어 격자가 월드에 고정된다.
            // 깊이(z)도 같은 간격으로 내려 같은 월드 점의 섀도우 깊이가 프레임마다 흔들리지 않게 한다.
            center.x = std::floor(center.x / texel) * texel;
            center.y = std::floor(center.y / texel) * texel;
            center.z = std::floor(center.z / texel) * texel;
        }
        cascade.centerLight = center;
        cascade.radius = radius;
        cascade.texelWorldSize = texel;
        cascade.originTexelX = (static_cast<double>(center.x) - static_cast<double>(radius)) / static_cast<double>(texel);
        cascade.originTexelY = (static_cast<double>(center.y) + static_cast<double>(radius)) / static_cast<double>(texel);

        const Math::Mat4 projection = Math::Mat4::OrthographicOffCenterLH(center.x - radius, center.x + radius, center.y - radius,
            center.y + radius, center.z - radius, center.z + radius);
        cascade.viewProjection = result.lightView * projection;
    }
    return result;
}
