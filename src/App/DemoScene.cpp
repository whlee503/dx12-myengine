#include "App/DemoScene.h"

#include "Math/Quat.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace
{
    constexpr float kPi = 3.14159265358979f;

    // 카메라: 왼손 좌표계, 원점의 약간 위 앞(-Z)에서 원점을 본다 (결정 0005).
    constexpr Math::Vec3 kEye{ 0.0f, 1.2f, -3.0f };
    constexpr Math::Vec3 kTarget{ 0.0f, 0.0f, 0.0f };
    constexpr Math::Vec3 kUp{ 0.0f, 1.0f, 0.0f };
    constexpr float kFovY = 60.0f * kPi / 180.0f;
    constexpr float kNearZ = 0.1f;
    constexpr float kFarZ = 100.0f;

    // 격자 전체의 너비 (월드 단위). 카메라 거리 약 3.2에서 세로 시야 약 3.7 안에 들어간다.
    constexpr float kGridExtent = 2.4f;

    // 강조 색 (키 C). 원래 색들과 확실히 구분되는 밝은 초록.
    constexpr Math::Vec4 kHighlightColor{ 0.20f, 0.95f, 0.30f, 1.0f };

    // 오브젝트마다 다른 색. 첫 오브젝트는 주황.
    Math::Vec4 ColorFor(uint32_t index)
    {
        if (index == 0)
        {
            return { 0.95f, 0.55f, 0.20f, 1.0f };
        }
        // 황금각으로 색상을 돌린다.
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

const char* ProxyUpdateModeName(ProxyUpdateMode mode)
{
    return mode == ProxyUpdateMode::Snapshot ? "snapshot" : "dirty";
}

DemoScene::DemoScene()
{
    SetObjectCount(1);
}

void DemoScene::SetObjectCount(uint32_t count)
{
    count = std::max(count, 1u);
    const uint32_t columns = static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(count))));
    const uint32_t rows = (count + columns - 1) / columns;
    const float spacing = kGridExtent / static_cast<float>(columns);
    // 큐브의 한 변(메시는 한 변 1). 하나일 때 1, 여럿이면 칸의 60%.
    const float scale = std::min(1.0f, spacing * 0.6f);

    m_placements.resize(count);
    for (uint32_t i = 0; i < count; ++i)
    {
        const uint32_t column = i % columns;
        const uint32_t row = i / columns;
        Placement& placement = m_placements[i];
        placement.position = {
            (static_cast<float>(column) - 0.5f * static_cast<float>(columns - 1)) * spacing,
            (0.5f * static_cast<float>(rows - 1) - static_cast<float>(row)) * spacing,
            0.0f,
        };
        placement.scale = scale;
        placement.phase = static_cast<float>(i) * 0.37f;
        placement.color = ColorFor(i);
    }
    m_objects.resize(count);
    m_stale = true;
}

void DemoScene::Update(double timeSeconds, float aspect)
{
    m_time = static_cast<float>(timeSeconds);
    const Math::Mat4 view = Math::Mat4::LookAtLH(kEye, kTarget, kUp);
    const Math::Mat4 projection = Math::Mat4::PerspectiveFovLH(kFovY, aspect, kNearZ, kFarZ);
    // 행 벡터 규약: view를 먼저, 그다음 projection.
    m_viewProjection = view * projection;

    // 돌지 않으면 오브젝트 수나 강조 색이 바뀔 때만 다시 계산한다. 그 사이에는 보낼 것이 없다.
    if (!m_animate && !m_stale)
    {
        return;
    }
    const float objectTime = m_animate ? m_time : 0.0f;
    m_stale = false;
    m_dirty = true;

    // 자기 Y축으로 돌린 뒤, 윗면이 늘 보이도록 카메라(-Z) 쪽으로 기울인다. 해밀턴 곱 a * b는 b를 먼저 적용한다.
    // 왼손 좌표계에서 X축 양의 회전은 +Y를 +Z로 보내므로 음의 각을 쓴다 (결정 0005).
    const Math::Quat tilt = Math::Quat::FromAxisAngle(Math::Vec3::UnitX(), -0.5f);
    for (size_t i = 0; i < m_placements.size(); ++i)
    {
        const Placement& placement = m_placements[i];
        const Math::Quat spin = Math::Quat::FromAxisAngle(Math::Vec3::UnitY(), 0.8f * objectTime + placement.phase);
        const Math::Transform transform(tilt * spin, placement.position, Math::Vec3(placement.scale));
        m_objects[i].world = transform.ToMatrix();
        m_objects[i].color = m_highlight ? kHighlightColor : placement.color;
    }
}

SceneView DemoScene::View() const
{
    SceneView view;
    view.viewProjection = m_viewProjection;
    // 위에서 비스듬히, 카메라 반대쪽(+Z)으로 내려오는 빛.
    view.lightDirection = { 0.35f, -1.0f, 0.55f };
    view.timeSeconds = m_time;
    view.drawMode = m_drawMode;
    view.pixelShaderIterations = m_pixelShaderIterations;
    return view;
}

void DemoScene::SyncProxies(RenderCommands& commands, ProxyUpdateMode mode)
{
    const size_t count = m_objects.size();
    const size_t existing = std::min(m_proxyIds.size(), count);
    if (m_proxyIds.size() > count)
    {
        commands.DestroyProxies(std::span<const ProxyId>(m_proxyIds).subspan(count));
        m_proxyIds.resize(count);
    }
    // 이미 있는 프록시는 바뀌었을 때만(Snapshot이면 언제나) 보낸다. 새 프록시는 지금 값으로 만든다.
    if (existing > 0 && (m_dirty || mode == ProxyUpdateMode::Snapshot))
    {
        commands.UpdateProxies(std::span<const ProxyId>(m_proxyIds.data(), existing), std::span<const SceneObject>(m_objects.data(), existing));
    }
    if (count > existing)
    {
        m_proxyIds.resize(count, kInvalidProxyId);
        commands.CreateProxies(ProxyMesh::Cube, std::span<const SceneObject>(m_objects).subspan(existing),
            std::span<ProxyId>(m_proxyIds).subspan(existing));
    }
    m_dirty = false;
}

void DemoScene::ReleaseProxies(RenderCommands& commands)
{
    commands.DestroyProxies(m_proxyIds);
    m_proxyIds.clear();
    m_dirty = true;
}
