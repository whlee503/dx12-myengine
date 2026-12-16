#include "Renderer/SceneProxy.h"

#include <algorithm>
#include <cstring>

bool SceneProxyTable::Create(ProxyId id, ProxyMesh mesh, uint32_t sceneObject, const SceneObject& data, uint64_t frame)
{
    if (id == kInvalidProxyId || mesh >= ProxyMesh::Count || Contains(id))
    {
        ++m_stats.invalidOps;
        return false;
    }
    if (id >= m_locations.size())
    {
        m_locations.resize(static_cast<size_t>(id) + 1);
    }
    List& list = m_lists[Index(mesh)];
    const uint32_t dense = static_cast<uint32_t>(list.objects.size());
    list.objects.push_back(data);
    // 생성한 프레임은 앞 행렬이 지금 world다 (그 프레임 안의 갱신도 cut으로 본다).
    list.motion.push_back({ data.world, frame, true });
    list.ids.push_back(id);
    if (mesh == ProxyMesh::Scene)
    {
        list.sceneObjects.push_back(sceneObject);
        if (sceneObject >= m_sceneSlots.size())
        {
            m_sceneSlots.resize(static_cast<size_t>(sceneObject) + 1, kNoSlot);
        }
        // 같은 씬 오브젝트에 프록시가 둘이면 나중 것이 그려진다.
        m_sceneSlots[sceneObject] = dense;
    }
    m_locations[id] = { mesh, dense };
    ++m_stats.creates;
    return true;
}

bool SceneProxyTable::Update(ProxyId id, const SceneObject& data, uint64_t frame, bool cut)
{
    if (!Contains(id))
    {
        ++m_stats.invalidOps;
        return false;
    }
    const Location& location = m_locations[id];
    List& list = m_lists[Index(location.mesh)];
    Motion& motion = list.motion[location.dense];
    if (cut || (motion.frame == frame && motion.cut))
    {
        // cut 갱신, 또는 생성·cut한 프레임 안의 갱신: 이 프레임은 모션 0이다.
        motion = { data.world, frame, true };
    }
    else if (motion.frame != frame)
    {
        // 이 프레임의 첫 갱신: 그 전 world가 앞 프레임에 그린 값이다.
        motion = { list.objects[location.dense].world, frame, false };
    }
    list.objects[location.dense] = data;
    ++m_stats.updates;
    return true;
}

bool SceneProxyTable::WorldDiffers(ProxyId id, const Math::Mat4& world) const
{
    if (!Contains(id))
    {
        return false;
    }
    const Location& location = m_locations[id];
    return std::memcmp(&m_lists[Index(location.mesh)].objects[location.dense].world, &world, sizeof(Math::Mat4)) != 0;
}

bool SceneProxyTable::Destroy(ProxyId id)
{
    if (!Contains(id))
    {
        ++m_stats.invalidOps;
        return false;
    }
    const Location location = m_locations[id];
    List& list = m_lists[Index(location.mesh)];
    const uint32_t last = static_cast<uint32_t>(list.objects.size() - 1);
    if (location.mesh == ProxyMesh::Scene)
    {
        const uint32_t sceneObject = list.sceneObjects[location.dense];
        if (m_sceneSlots[sceneObject] == location.dense)
        {
            m_sceneSlots[sceneObject] = kNoSlot;
        }
    }
    if (location.dense != last)
    {
        // 마지막 원소를 빈자리로 옮긴다.
        const ProxyId moved = list.ids[last];
        list.objects[location.dense] = list.objects[last];
        list.motion[location.dense] = list.motion[last];
        list.ids[location.dense] = moved;
        m_locations[moved].dense = location.dense;
        if (location.mesh == ProxyMesh::Scene)
        {
            const uint32_t movedSceneObject = list.sceneObjects[last];
            list.sceneObjects[location.dense] = movedSceneObject;
            if (m_sceneSlots[movedSceneObject] == last)
            {
                m_sceneSlots[movedSceneObject] = location.dense;
            }
        }
    }
    list.objects.pop_back();
    list.motion.pop_back();
    list.ids.pop_back();
    if (location.mesh == ProxyMesh::Scene)
    {
        list.sceneObjects.pop_back();
        if (list.objects.empty())
        {
            m_sceneSlots.clear();
        }
    }
    m_locations[id].dense = kNoSlot;
    ++m_stats.destroys;
    return true;
}

void SceneProxyTable::Clear()
{
    for (List& list : m_lists)
    {
        list.objects.clear();
        list.motion.clear();
        list.ids.clear();
        list.sceneObjects.clear();
    }
    m_locations.clear();
    m_sceneSlots.clear();
}

uint32_t SceneProxyTable::Count() const
{
    size_t count = 0;
    for (const List& list : m_lists)
    {
        count += list.objects.size();
    }
    return static_cast<uint32_t>(count);
}

void SceneProxyTable::PreviousWorlds(ProxyMesh mesh, uint64_t frame, std::span<Math::Mat4> out) const
{
    const List& list = m_lists[Index(mesh)];
    const size_t count = std::min(out.size(), list.objects.size());
    for (size_t i = 0; i < count; ++i)
    {
        const Motion& motion = list.motion[i];
        out[i] = motion.frame == frame ? motion.previous : list.objects[i].world;
    }
}
