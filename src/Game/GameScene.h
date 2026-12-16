#pragma once

#include "Game/CharacterAnim.h"
#include "Game/Collision.h"
#include "Game/GameWorld.h"
#include "Game/ItemVisual.h"
#include "Game/Level.h"
#include "Math/Matrix.h"
#include "Renderer/RenderCommands.h"
#include "Renderer/SceneView.h"

#include <filesystem>
#include <span>
#include <vector>

class RenderThread;

// 게임 쪽 렌더 연결 (M9-2, M9-3): 배경 씬(Sponza) 올리기, 그레이박스와 게임 물체의 프록시, 3인칭 카메라.
// 게임 물체는 ProxyMesh::Cube 프록시다. 씬이 있으면 디퍼드 경로에서 씬과 같은 패스로 그려지고 오브젝트 모션이 나온다 (결정 0050, 0051).
namespace Game
{
    // 배경 씬. 충돌에 쓰지 않는다 (보이기만, M9 목표).
    struct BackgroundScene
    {
        bool active = false;
        Math::Vec3 boundsMin;
        Math::Vec3 boundsMax;
        std::vector<ProxyId> proxies;
    };

    // "sponza"면 실행 파일 폴더에서 위로 올라가며 assets/external/Sponza/glTF/Sponza.gltf를 찾는다.
    // myengine(App/MainScene.cpp)보다 두 단계 더 올라간다: git worktree 안의 빌드(<worktree>/build/<preset>/bin, 저장소 루트에서 두 단계 아래)에서도 저장소의 assets를 찾는다.
    std::filesystem::path ResolveScenePath(const std::filesystem::path& argument);

    // CPU 로드 → LoadScene 명령 → flush(결과 대기) → 메시 노드마다 Scene 프록시. 실패하면 false (큐브만 그린다).
    // buildBlas면 씬 BLAS(와 렌더러의 동적 큐브 BLAS)를 함께 만든다 (RT 섀도우·반사, M9-5).
    bool LoadBackgroundScene(RenderThread& renderThread, const std::filesystem::path& path, BackgroundScene& out, bool buildBlas = false);
    void ReleaseBackgroundScene(RenderCommands& commands, BackgroundScene& scene);

    class CharacterAnimator;

    // 게임이 정하는 조명 (M11-3, 결정 0087). 새 광원 없이 디퍼드 라이팅의 앰비언트와 해 방향만 바꾼다.
    // SceneView::ambientColor·lightDirection으로 넘기며 RT 반사의 hit 셰이딩도 같은 값을 받는다.
    // 값: 렌더러 기본 앰비언트(0.26, 0.29, 0.34)의 1.5배, 해는 더 높게 (M10까지 (0.25, -1, 0.35)는 -Z쪽 건물 그림자가 중정 폭 전체를
    // 덮어 1층이 앰비언트만 받았다). 고정 프레임 휘도와 손 플레이로 정했다 (결정 0087).
    struct GameLighting
    {
        Math::Vec3 ambientColor{ 0.39f, 0.435f, 0.51f };
        Math::Vec3 lightDirection{ 0.1f, -1.0f, 0.15f };
    };

    // 게임 물체의 프록시. 레벨 충돌 상자는 보일 때만 프록시가 있다 (결정 0082): 켜는 프레임에 만들고 끄는 프레임에 파괴한다.
    // 그레이박스 레벨은 처음부터 보이고, Sponza 레벨은 숨긴 채 시작한다 (F2, --show-collision). 만든 상자는 움직이지 않는다 (명령 없음 → 모션 0).
    // 카메라 전용 상자는 그리지 않는다.
    // 캐릭터는 스킨드 프록시 하나(Mannequiny, M10-4 결정 0077)이거나, 애니메이터가 없으면 M9의 상자(몸, 코) 큐브 둘이다.
    // 스킨드 캐릭터는 프레임마다 팔레트(UpdateSkinnedPoses)를, world가 바뀐 프레임에 UpdateProxies를 보낸다.
    // 도는 큐브, 아이템(과 상자 캐릭터)은 렌더 자세가 바뀐 프레임에 UpdateProxies 하나로 보낸다.
    // 아이템은 프록시를 파괴하지 않고 모으면 크기를 거의 0으로 줄여 숨기고, 재시작(cut)이 원래 크기로 되돌린다 (결정 0061).
    // 보간된 자세를 프레임마다 보내므로 렌더러가 기억하는 앞 world(결정 0051)는 앞 프레임에 그린 자세다 (모션 벡터 = 화면에서의 움직임).
    // 캐릭터가 순간이동한 프레임은 cut으로 보낸다 (앞 world = 지금 world, 모션 0).
    class GameProxies
    {
    public:
        // animator가 있고 메시를 올렸으면 스킨드 캐릭터로 그린다 (처음 Sync에서 정하고 바꾸지 않는다).
        // itemVisual이 있으면 아이템이 돌고 떠오른다 (결정 0086). simSeconds는 렌더 쪽 보간 시뮬레이션 시각(RenderSimSeconds)이다.
        // 모은 아이템은 움직이지 않는다 (숨긴 채 그 자리).
        void Sync(RenderCommands& commands, const LevelData& level, bool showLevelBoxes, const BodyPose& player, const BodyPose& orbiter,
            uint32_t collectedItems, const AnimPose& anim, CharacterAnimator* animator, double simSeconds = 0.0,
            const ItemVisualSettings* itemVisual = nullptr);
        void Release(RenderCommands& commands);
        // 캐릭터를 그리지 않는다 (측정용 --hide-character). 처음 Sync 전에 부른다.
        void SetHideCharacter(bool hide) { m_hideCharacter = hide; }
        bool SkinnedCharacter() const { return m_skinned; }
        // 스킨드 캐릭터의 world (메시 앞 = 몸 yaw, 발 = 충돌 상자 바닥, 골반 = 상자 가운데).
        static Math::Mat4 CharacterWorld(const BodyPose& player, const Math::Vec3& pelvisOffset);
        uint64_t Updates() const { return m_updates; }
        uint64_t Cuts() const { return m_cuts; }
        // 충돌 상자 프록시를 만든 횟수 (켜고 끈 확인).
        uint64_t LevelBoxShows() const { return m_levelShows; }

    private:
        void ShowLevelBoxes(RenderCommands& commands, const LevelData& level);
        void HideLevelBoxes(RenderCommands& commands);

        std::vector<ProxyId> m_levelIds;
        uint64_t m_levelShows = 0;
        std::vector<SceneObject> m_objects;
        std::vector<ProxyId> m_ids;
        bool m_skinned = false;
        bool m_hideCharacter = false;
        ProxyId m_characterId = kInvalidProxyId;
        SceneObject m_character{};
        std::vector<Math::Mat4> m_palette;
        uint32_t m_teleports = 0;
        uint64_t m_updates = 0;
        uint64_t m_cuts = 0;
    };

    // 캐릭터를 따라가는 궤도 카메라 (결정 0057). 자세(yaw, pitch)는 시뮬레이션 상태를 보간한 값이고, 팔 길이는 렌더 쪽에서
    // 프레임마다 정한다: 대상(머리)에서 눈까지 반직선이 레벨의 cameraSolids(충돌 상자 + 카메라 전용)에 닿으면 그 앞으로 당긴다 (스프링 암).
    // 첫 프레임, 화면 비율이 바뀐 프레임, 캐릭터가 순간이동한 프레임은 cut이다 (TAA history를 버린다, 결정 0039, 0040).
    class OrbitCamera
    {
    public:
        static constexpr float kDistance = 3.2f;     // 팔 길이 기본값 (m). --camera-arm으로 바꾼다 (렌더 쪽 값, 해시와 상관없다)
        // 캐릭터 중심에서 대상까지: 충돌 상자 윗면 (머리 꼭대기). 0.7배(결정 0083)에서 머리 관절은 중심 위 0.48 m다.
        static constexpr float kTargetHeight = CharacterConstants::kHalfExtents.y;
        static constexpr float kArmMargin = 0.2f;    // 닿은 면 앞 여유 (near 0.1 m보다 크게)
        static constexpr float kMinArm = 0.3f;

        void Fill(SceneView& view, float aspect, const BodyPose& player, const ViewPose& pose, std::span<const Aabb> blockers, bool springArm);

        // 대상(캐릭터 머리)과 카메라가 보는 방향(forward)에서 팔 길이. 대상에서 뒤로 쏜 반직선이 처음 닿는 곳 앞에 둔다.
        static float SpringArm(const Math::Vec3& target, const Math::Vec3& forward, std::span<const Aabb> blockers, float distance = kDistance);
        static Math::Vec3 Forward(const ViewPose& pose);
        static Math::Vec3 Target(const BodyPose& player);
        float ArmLength() const { return m_arm; }
        // 렌더 쪽 전용 고정 전경 시점 (캡처와 확인용, --camera overview). 시뮬레이션과 입력은 그대로다.
        void SetOverview(bool overview) { m_overview = overview; }
        void SetDistance(float distance) { m_distance = distance; }
        float Distance() const { return m_distance; }
        uint64_t Cuts() const { return m_cuts; }

    private:
        bool m_valid = false;
        bool m_overview = false;
        float m_aspect = 0.0f;
        uint32_t m_teleports = 0;
        float m_distance = kDistance;
        float m_arm = kDistance;
        uint64_t m_cuts = 0;
        Math::Mat4 m_previous;
    };
}
