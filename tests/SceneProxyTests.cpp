// 씬 프록시 표 (src/Renderer/SceneProxy.h, 결정 0022). 생성, 갱신, 파괴(swap-remove)와 씬 오브젝트 번호 → 자리 표.
#include "Renderer/SceneProxy.h"

#include <doctest/doctest.h>

#include <span>
#include <vector>

namespace
{
    SceneObject Object(float tag)
    {
        SceneObject object;
        object.color = { tag, 0.0f, 0.0f, 1.0f };
        return object;
    }

    float Tag(const SceneObject& object)
    {
        return object.color.x;
    }
}

TEST_CASE("proxies are created into dense per-mesh arrays")
{
    SceneProxyTable table;
    CHECK(table.Create(0, ProxyMesh::Cube, 0, Object(10)));
    CHECK(table.Create(1, ProxyMesh::Cube, 0, Object(11)));
    CHECK(table.Create(2, ProxyMesh::Scene, 0, Object(20)));
    CHECK(table.Count() == 3);
    REQUIRE(table.Objects(ProxyMesh::Cube).size() == 2);
    REQUIRE(table.Objects(ProxyMesh::Scene).size() == 1);
    CHECK(Tag(table.Objects(ProxyMesh::Cube)[0]) == 10);
    CHECK(Tag(table.Objects(ProxyMesh::Cube)[1]) == 11);
    CHECK(table.SceneSlots()[0] == 0);
}

TEST_CASE("update writes through the id after swap-remove moved it")
{
    SceneProxyTable table;
    for (ProxyId id = 0; id < 4; ++id)
    {
        table.Create(id, ProxyMesh::Cube, 0, Object(static_cast<float>(id)));
    }
    // 0을 지우면 마지막(3)이 자리 0으로 온다.
    CHECK(table.Destroy(0));
    REQUIRE(table.Objects(ProxyMesh::Cube).size() == 3);
    CHECK(Tag(table.Objects(ProxyMesh::Cube)[0]) == 3);
    CHECK(table.Update(3, Object(33)));
    CHECK(Tag(table.Objects(ProxyMesh::Cube)[0]) == 33);
    CHECK(table.Update(1, Object(44)));
    CHECK(Tag(table.Objects(ProxyMesh::Cube)[1]) == 44);
    CHECK_FALSE(table.Contains(0));
    CHECK(table.GetStats().updates == 2);
}

TEST_CASE("scene slots follow swap-remove and drop destroyed scene objects")
{
    SceneProxyTable table;
    // 씬 오브젝트 번호 0~3, 프록시 번호 10~13.
    for (uint32_t i = 0; i < 4; ++i)
    {
        table.Create(10 + i, ProxyMesh::Scene, i, Object(static_cast<float>(i)));
    }
    CHECK(table.Destroy(11)); // 씬 오브젝트 1. 오브젝트 3이 자리 1로 온다.
    const std::span<const uint32_t> slots = table.SceneSlots();
    REQUIRE(slots.size() == 4);
    CHECK(slots[0] == 0);
    CHECK(slots[1] == SceneProxyTable::kNoSlot);
    CHECK(slots[2] == 2);
    CHECK(slots[3] == 1);
    // 자리가 가리키는 데이터가 맞다.
    CHECK(Tag(table.Objects(ProxyMesh::Scene)[slots[3]]) == 3);
    CHECK(Tag(table.Objects(ProxyMesh::Scene)[slots[2]]) == 2);

    for (const ProxyId id : { 10u, 12u, 13u })
    {
        CHECK(table.Destroy(id));
    }
    CHECK(table.Objects(ProxyMesh::Scene).empty());
    CHECK(table.SceneSlots().empty());
}

TEST_CASE("invalid operations are counted and do not change the table")
{
    SceneProxyTable table;
    CHECK(table.Create(5, ProxyMesh::Cube, 0, Object(1)));
    CHECK_FALSE(table.Create(5, ProxyMesh::Cube, 0, Object(2))); // 이미 있다
    CHECK_FALSE(table.Update(6, Object(3)));                     // 없다
    CHECK_FALSE(table.Destroy(7));                               // 없다
    CHECK_FALSE(table.Create(kInvalidProxyId, ProxyMesh::Cube, 0, Object(4)));
    CHECK(table.GetStats().invalidOps == 4);
    CHECK(table.Count() == 1);
    CHECK(Tag(table.Objects(ProxyMesh::Cube)[0]) == 1);
}

TEST_CASE("ids can be reused after destroy")
{
    SceneProxyTable table;
    CHECK(table.Create(0, ProxyMesh::Cube, 0, Object(1)));
    CHECK(table.Destroy(0));
    CHECK(table.Create(0, ProxyMesh::Scene, 2, Object(2)));
    CHECK(table.Objects(ProxyMesh::Cube).empty());
    REQUIRE(table.SceneSlots().size() == 3);
    CHECK(table.SceneSlots()[2] == 0);
    CHECK(table.GetStats().creates == 2);
    CHECK(table.GetStats().destroys == 1);
}

// 앞 world 행렬 (M9-1, 결정 0051). 행렬의 이동 x로 구분한다.
namespace
{
    SceneObject At(float x)
    {
        SceneObject object;
        object.world = Math::Mat4::Translation(Math::Vec3(x, 0.0f, 0.0f));
        return object;
    }

    std::vector<float> PreviousX(const SceneProxyTable& table, ProxyMesh mesh, uint64_t frame)
    {
        std::vector<Math::Mat4> previous(table.Objects(mesh).size());
        table.PreviousWorlds(mesh, frame, previous);
        std::vector<float> x;
        for (const Math::Mat4& m : previous)
        {
            x.push_back(m.m[3][0]);
        }
        return x;
    }
}

TEST_CASE("previous world is the world drawn in the previous frame, and the current world when not updated")
{
    SceneProxyTable table;
    table.Create(0, ProxyMesh::Cube, 0, At(1.0f), 10);
    // 생성한 프레임은 모션 0 (앞 = 지금).
    CHECK(PreviousX(table, ProxyMesh::Cube, 10) == std::vector<float>{ 1.0f });
    // 프레임 11: 두 번 갱신해도 앞 행렬은 프레임 10에 그린 값이다.
    table.Update(0, At(2.0f), 11);
    table.Update(0, At(3.0f), 11);
    CHECK(PreviousX(table, ProxyMesh::Cube, 11) == std::vector<float>{ 1.0f });
    // 프레임 12: 갱신이 없으면 앞 = 지금 (멈춘 오브젝트는 모션 0).
    CHECK(PreviousX(table, ProxyMesh::Cube, 12) == std::vector<float>{ 3.0f });
    // 프레임 13: 갱신하면 앞 = 프레임 12에 그린 값.
    table.Update(0, At(4.0f), 13);
    CHECK(PreviousX(table, ProxyMesh::Cube, 13) == std::vector<float>{ 3.0f });
    // 오브젝트 모션 끔: 모두 지금 world.
    CHECK(PreviousX(table, ProxyMesh::Cube, SceneProxyTable::kNoPreviousFrame) == std::vector<float>{ 4.0f });
}

TEST_CASE("creation and cut updates make the previous world equal to the current world for that frame")
{
    SceneProxyTable table;
    table.Create(0, ProxyMesh::Cube, 0, At(1.0f), 5);
    // 생성한 프레임 안의 갱신도 cut이다.
    table.Update(0, At(2.0f), 5);
    CHECK(PreviousX(table, ProxyMesh::Cube, 5) == std::vector<float>{ 2.0f });
    table.Update(0, At(3.0f), 6);
    CHECK(PreviousX(table, ProxyMesh::Cube, 6) == std::vector<float>{ 2.0f });
    // 순간이동 (cut): 앞 = 새 world. 같은 프레임의 다음 갱신도 cut을 이어 간다.
    table.Update(0, At(50.0f), 7, true);
    CHECK(PreviousX(table, ProxyMesh::Cube, 7) == std::vector<float>{ 50.0f });
    table.Update(0, At(51.0f), 7);
    CHECK(PreviousX(table, ProxyMesh::Cube, 7) == std::vector<float>{ 51.0f });
    // 다음 프레임은 다시 이어진다.
    table.Update(0, At(52.0f), 8);
    CHECK(PreviousX(table, ProxyMesh::Cube, 8) == std::vector<float>{ 51.0f });
}

TEST_CASE("previous worlds follow swap-remove")
{
    SceneProxyTable table;
    for (ProxyId id = 0; id < 3; ++id)
    {
        table.Create(id, ProxyMesh::Cube, 0, At(static_cast<float>(id)), 0);
    }
    table.Update(2, At(20.0f), 1);
    // 0을 지우면 2가 자리 0으로 온다. 그 앞 행렬(2)도 같이 온다.
    table.Destroy(0);
    CHECK(PreviousX(table, ProxyMesh::Cube, 1) == std::vector<float>{ 2.0f, 1.0f });
    CHECK(table.Objects(ProxyMesh::Cube)[0].world.m[3][0] == 20.0f);
}

TEST_CASE("world differs only when the world matrix changed (M9-5: TLAS refit trigger)")
{
    SceneProxyTable table;
    SceneObject a = Object(1);
    a.world = Math::Mat4::Translation(Math::Vec3(1.0f, 2.0f, 3.0f));
    CHECK(table.Create(0, ProxyMesh::Cube, 0, a));
    CHECK_FALSE(table.WorldDiffers(0, a.world));
    // 색만 바뀐 갱신은 world가 같다.
    SceneObject recolored = a;
    recolored.color = { 0.5f, 0.5f, 0.5f, 1.0f };
    CHECK_FALSE(table.WorldDiffers(0, recolored.world));
    SceneObject moved = a;
    moved.world = Math::Mat4::Translation(Math::Vec3(1.0f, 2.0f, 3.0001f));
    CHECK(table.WorldDiffers(0, moved.world));
    CHECK(table.Update(0, moved));
    CHECK_FALSE(table.WorldDiffers(0, moved.world));
    // 없는 프록시는 다르지 않다고 본다 (갱신 자체가 무효다).
    CHECK_FALSE(table.WorldDiffers(7, moved.world));
}

TEST_CASE("skinned proxies live in their own list and ids follow the object order through swap-remove (M10-2)")
{
    SceneProxyTable table;
    CHECK(table.Create(0, ProxyMesh::Cube, 0, Object(1)));
    for (ProxyId id = 5; id < 9; ++id)
    {
        CHECK(table.Create(id, ProxyMesh::Skinned, 0, Object(static_cast<float>(id))));
    }
    CHECK(table.IsInList(5, ProxyMesh::Skinned));
    CHECK_FALSE(table.IsInList(0, ProxyMesh::Skinned));
    REQUIRE(table.Objects(ProxyMesh::Skinned).size() == 4);
    CHECK(table.Objects(ProxyMesh::Cube).size() == 1);
    // GpuSkinning은 Ids(Skinned)[i]의 인스턴스를 오브젝트 배열 자리 i로 그린다. 파괴(swap-remove) 뒤에도 두 배열이 같은 순서여야 한다.
    CHECK(table.Destroy(6));
    const std::span<const ProxyId> ids = table.Ids(ProxyMesh::Skinned);
    const std::span<const SceneObject> objects = table.Objects(ProxyMesh::Skinned);
    REQUIRE(ids.size() == 3);
    REQUIRE(objects.size() == 3);
    for (size_t i = 0; i < ids.size(); ++i)
    {
        CHECK(Tag(objects[i]) == static_cast<float>(ids[i]));
    }
    CHECK(ids[1] == 8); // 마지막(8)이 6의 자리로 왔다
}
