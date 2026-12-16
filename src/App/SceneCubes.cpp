#include "App/SceneCubes.h"

#include "Math/Quat.h"
#include "Math/Transform.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace
{
    constexpr float kPi = 3.14159265358979f;
    // 큐브 한 변 (m, 메시는 한 변 1), 자기 자리를 도는 원의 반지름 (m).
    constexpr float kScale = 0.6f;
    constexpr float kOrbitRadius = 0.6f;
    // 중심 높이 (씬 AABB 비율, 카메라 시점과 같은 좌표). Sponza AABB는 y -1.0~11.4이고 바닥이 약 0이라 바닥 위 약 0.86 m다.
    constexpr float kHeight = 0.15f;
    // 격자가 차지하는 씬 AABB 비율 (x, z). Sponza 중정 바닥이다 (시점 0 "nave"가 긴 축을 따라 본다).
    constexpr float kGridMin[2] = { 0.30f, 0.38f };
    constexpr float kGridMax[2] = { 0.70f, 0.62f };

    Math::Vec4 CubeColor(uint32_t index)
    {
        // 황금각으로 색상을 돌린다 (DemoScene과 같은 식, 첫 큐브는 주황).
        if (index == 0)
        {
            return { 0.95f, 0.55f, 0.20f, 1.0f };
        }
        const float hue = std::fmod(static_cast<float>(index) * 0.618034f, 1.0f) * 6.0f;
        const float x = 1.0f - std::fabs(std::fmod(hue, 2.0f) - 1.0f);
        Math::Vec3 rgb;
        switch (static_cast<int>(hue))
        {
        case 0: rgb = { 1.0f, x, 0.0f }; break;
        case 1: rgb = { x, 1.0f, 0.0f }; break;
        case 2: rgb = { 0.0f, 1.0f, x }; break;
        case 3: rgb = { 0.0f, x, 1.0f }; break;
        case 4: rgb = { x, 0.0f, 1.0f }; break;
        default: rgb = { 1.0f, 0.0f, x }; break;
        }
        return { rgb * 0.8f + Math::Vec3(0.15f), 1.0f };
    }
}

float SceneCubes::FlowSpeedScale(uint32_t index)
{
    return 0.25f + 1.5f * std::fmod(static_cast<float>(index) * 0.618034f, 1.0f);
}

void SceneCubes::Sync(RenderCommands& commands, const Settings& settings, uint64_t frame, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax)
{
    const uint32_t count = settings.count;
    if (m_proxyIds.size() > count)
    {
        commands.DestroyProxies(std::span<const ProxyId>(m_proxyIds).subspan(count));
        m_proxyIds.resize(count);
    }
    if (count == 0)
    {
        m_objects.clear();
        return;
    }

    // 순간이동: cutFrames마다 움직임 프레임을 0으로 되돌린다. 그 프레임의 갱신은 cut이다 (앞 world = 지금 world).
    const uint64_t motionFrame = settings.cutFrames > 0 ? frame % settings.cutFrames : frame;
    const bool cut = settings.cutFrames > 0 && frame > 0 && motionFrame == 0;
    const uint32_t columns = static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(count))));
    const uint32_t rows = (count + columns - 1) / columns;
    const float period = static_cast<float>(std::max(settings.periodFrames, 1u));
    const float centerY = boundsMin.y + (boundsMax.y - boundsMin.y) * kHeight;
    m_objects.resize(count);
    for (uint32_t i = 0; i < count; ++i)
    {
        const uint32_t column = i % columns;
        const uint32_t row = i / columns;
        const float u = columns > 1 ? static_cast<float>(column) / static_cast<float>(columns - 1) : 0.5f;
        const float v = rows > 1 ? static_cast<float>(row) / static_cast<float>(rows - 1) : 0.5f;
        const float homeX = boundsMin.x + (boundsMax.x - boundsMin.x) * (kGridMin[0] + (kGridMax[0] - kGridMin[0]) * u);
        const float homeZ = boundsMin.z + (boundsMax.z - boundsMin.z) * (kGridMin[1] + (kGridMax[1] - kGridMin[1]) * v);
        // 큐브마다 위상을 달리해 같은 방향으로 겹쳐 움직이지 않게 한다.
        const float angle = 2.0f * kPi * static_cast<float>(motionFrame) / period + static_cast<float>(i) * 0.9f;
        Math::Vec3 position{ homeX + kOrbitRadius * std::cos(angle), centerY, homeZ + kOrbitRadius * std::sin(angle) };
        if (settings.flow != 0.0f)
        {
            // 흐름 (M9-5): 자기 자리에서 +x로 큐브마다 다른 속도로 계속 간다. 되돌아오지 않는다 (cut을 주지 않으면).
            position = Math::Vec3(homeX + settings.flow * FlowSpeedScale(i) * static_cast<float>(motionFrame), centerY, homeZ);
        }
        const Math::Quat spin = Math::Quat::FromAxisAngle(Math::Vec3::UnitY(), angle * 1.5f);
        m_objects[i].world = Math::Transform(spin, position, Math::Vec3(kScale)).ToMatrix();
        m_objects[i].color = CubeColor(i);
    }

    const size_t existing = m_proxyIds.size();
    if (existing > 0)
    {
        commands.UpdateProxies(std::span<const ProxyId>(m_proxyIds), std::span<const SceneObject>(m_objects.data(), existing), cut);
    }
    if (count > existing)
    {
        m_proxyIds.resize(count, kInvalidProxyId);
        commands.CreateProxies(ProxyMesh::Cube, std::span<const SceneObject>(m_objects).subspan(existing),
            std::span<ProxyId>(m_proxyIds).subspan(existing));
    }
}

void SceneCubes::Release(RenderCommands& commands)
{
    commands.DestroyProxies(m_proxyIds);
    m_proxyIds.clear();
    m_objects.clear();
}
