#pragma once

#include "Renderer/SceneView.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// 씬 프록시 (M3-1, 결정 0022). UE FPrimitiveSceneProxy에 해당하는 렌더 쪽 사본이다.
//
// - 게임 쪽 오브젝트(큐브, glTF 메시 노드)가 명령으로 프록시를 만들고(Create), 바뀐 것만 보내고(Update), 파괴한다(Destroy).
//   프록시 번호(ProxyId)는 게임 쪽이 고른다 (RenderCommands의 번호 할당기). 그래서 명령을 넣는 즉시 번호를 쓸 수 있다.
// - 프록시는 그릴 메시(ProxyMesh)별 조밀한 배열에 산다. 그 배열이 그대로 업로드 링으로 복사되는 오브젝트 배열이다.
//   파괴는 마지막 원소를 그 자리로 옮긴다(swap-remove). 그래서 배열 순서는 만든 순서와 다를 수 있다.
// - glTF 씬의 draw는 씬 오브젝트 번호(메시 노드 순서)로 오브젝트를 가리킨다. 프록시를 만들 때 그 번호를 함께 받아
//   번호 → 조밀한 자리 표를 둔다 (SceneSlots). 프록시가 없는 번호는 kNoSlot이고 그 draw는 그리지 않는다.
// - GPU 리소스는 들고 있지 않다 (데이터만). 메시, 텍스처, bindless 인덱스는 GpuScene이 갖고, 씬을 내리는 명령이
//   지연 삭제 큐로 넘긴다 (결정 0015, 0020).
// - 앞 프레임 world 행렬 (M9-1, 결정 0051): 오브젝트 모션 벡터가 읽는다. 렌더 쪽이 프레임 번호로 정한다. 프레임 F에 처음 갱신되면
//   그 전 world(= 프레임 F-1에 그린 값)를 앞 행렬로 남기고, 프레임 F에 갱신되지 않은 오브젝트의 앞 행렬은 지금 world다.
//   생성과 cut 갱신(순간이동, 재시작)은 그 프레임의 앞 행렬을 지금 world로 둔다 (오브젝트 단위 cut). SceneObject(80 B, GPU 배치)는
//   늘리지 않고 표 안에 따로 둔다. 업로드는 쓸 패스가 있는 프레임에 PreviousWorlds로 따로 한다.
//
// 렌더 쪽에서만 쓴다. 스레드 안전하지 않다.
using ProxyId = uint32_t;
inline constexpr ProxyId kInvalidProxyId = UINT32_MAX;

enum class ProxyMesh : uint8_t
{
    Cube,  // 큐브 메시 (DemoScene)
    Scene, // 올린 glTF 씬의 메시 노드 (sceneObject로 draw와 이어진다)
    // 스킨드 메시 (M10-2, 결정 0072). 메시와 팔레트는 GpuSkinning의 인스턴스가 갖고, 여기는 world·색과 앞 world만 둔다.
    Skinned,
    Count,
};

class SceneProxyTable
{
public:
    static constexpr uint32_t kNoSlot = UINT32_MAX;

    struct Stats
    {
        uint64_t creates = 0;
        uint64_t updates = 0;
        uint64_t destroys = 0;
        // 잘못된 번호(없는 프록시 갱신·파괴, 이미 있는 번호로 생성). 게임 쪽 버그다.
        uint64_t invalidOps = 0;
    };

    // sceneObject는 ProxyMesh::Scene일 때 씬 오브젝트 번호 (GpuScene::Draw::objectIndex). 다른 메시는 무시한다.
    // frame은 명령을 실행하는 렌더 쪽 프레임 번호다 (이 프레임의 RenderFrame 앞). 앞 world 행렬의 기준이 된다.
    bool Create(ProxyId id, ProxyMesh mesh, uint32_t sceneObject, const SceneObject& data, uint64_t frame = 0);
    // cut이면 이 프레임의 앞 world 행렬을 새 world로 둔다 (순간이동, 재시작: 모션 0).
    bool Update(ProxyId id, const SceneObject& data, uint64_t frame = 0, bool cut = false);
    bool Destroy(ProxyId id);
    void Clear();

    std::span<const SceneObject> Objects(ProxyMesh mesh) const { return m_lists[Index(mesh)].objects; }
    // Objects(mesh)와 같은 순서의 프록시 번호 (M10-2: 스킨드 프록시의 오브젝트 배열 자리 → GpuSkinning 인스턴스).
    std::span<const ProxyId> Ids(ProxyMesh mesh) const { return m_lists[Index(mesh)].ids; }
    // Objects(mesh)와 같은 순서로 프레임 frame의 앞 world 행렬을 out에 쓴다 (out.size()는 Objects(mesh).size()). 그 프레임에
    // 갱신된 오브젝트는 갱신 전 world(cut이면 지금 world), 아니면 지금 world다. frame에 kNoPreviousFrame을 주면 모두 지금 world다
    // (오브젝트 모션 끔).
    static constexpr uint64_t kNoPreviousFrame = UINT64_MAX;
    void PreviousWorlds(ProxyMesh mesh, uint64_t frame, std::span<Math::Mat4> out) const;
    // 씬 오브젝트 번호 → Objects(Scene) 안의 자리. 번호보다 짧으면 그 뒤는 kNoSlot이다.
    std::span<const uint32_t> SceneSlots() const { return m_sceneSlots; }
    uint32_t Count() const;
    bool Contains(ProxyId id) const { return id < m_locations.size() && m_locations[id].dense != kNoSlot; }
    // 살아 있는 프록시가 그 메시 목록에 있나.
    bool IsInList(ProxyId id, ProxyMesh mesh) const { return Contains(id) && m_locations[id].mesh == mesh; }
    // 살아 있는 프록시의 world가 이 값과 비트 단위로 다른가 (M9-5: TLAS의 트랜스폼 표시는 실제로 움직였을 때만 켠다).
    // 없는 프록시면 false.
    bool WorldDiffers(ProxyId id, const Math::Mat4& world) const;

    const Stats& GetStats() const { return m_stats; }

private:
    struct Location
    {
        ProxyMesh mesh = ProxyMesh::Cube;
        uint32_t dense = kNoSlot;
    };

    // 앞 world 행렬 (Objects와 같은 자리). frame에 처음 갱신될 때 그 전 world를 previous에 남긴다.
    // cut은 frame이 생성이나 cut 갱신의 프레임이라는 뜻이다 (그 프레임 안의 다음 갱신도 앞 행렬을 새 world로 둔다).
    struct Motion
    {
        Math::Mat4 previous;
        uint64_t frame = kNoPreviousFrame;
        bool cut = false;
    };

    struct List
    {
        std::vector<SceneObject> objects;
        std::vector<Motion> motion;
        std::vector<ProxyId> ids;
        std::vector<uint32_t> sceneObjects; // Scene 목록만 쓴다
    };

    static size_t Index(ProxyMesh mesh) { return static_cast<size_t>(mesh); }

    std::array<List, static_cast<size_t>(ProxyMesh::Count)> m_lists;
    std::vector<Location> m_locations; // ProxyId로 찾는다
    std::vector<uint32_t> m_sceneSlots;
    Stats m_stats;
};
