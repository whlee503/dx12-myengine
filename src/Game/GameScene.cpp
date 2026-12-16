#include "Game/GameScene.h"

#include "Asset/GltfLoader.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Paths.h"
#include "Game/CharacterAnimator.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Renderer/RenderThread.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <system_error>

namespace
{
    constexpr float kPi = 3.14159265358979f;
    // 시야각과 near/far는 myengine 시점과 같다.
    constexpr float kFovY = 60.0f * kPi / 180.0f;
    constexpr float kNearZ = 0.1f;
    constexpr float kFarZ = 100.0f;

    constexpr Math::Vec4 kPlayerColor{ 0.95f, 0.55f, 0.20f, 1.0f };
    constexpr Math::Vec4 kNoseColor{ 0.20f, 0.12f, 0.08f, 1.0f };
    constexpr Math::Vec4 kOrbiterColor{ 0.25f, 0.65f, 0.95f, 1.0f };
    constexpr Math::Vec4 kFloorColor{ 0.58f, 0.58f, 0.56f, 1.0f };
    constexpr Math::Vec4 kWallColor{ 0.40f, 0.43f, 0.48f, 1.0f };
    constexpr Math::Vec4 kBlockColor{ 0.55f, 0.66f, 0.45f, 1.0f };
    constexpr Math::Vec4 kItemColor{ 1.0f, 0.82f, 0.15f, 1.0f };
    // 모은 아이템의 크기. 0이면 변환이 특이해져 모션 벡터 쪽 행렬 계산이 불안하므로 거의 0으로 둔다.
    constexpr float kHiddenItemScale = 1.0e-4f;
    constexpr float kItemYaw = 0.7853982f;

    // 그리는 몸(--character box)은 충돌 AABB(0.6 × 1.26 × 0.6, 결정 0083) 안에 든다: 높이는 AABB 그대로, 폭 0.42 m 상자를 yaw로 돌려도
    // 대각선 반(0.297)이 0.3을 넘지 않는다. 코는 몸 중심 위 반높이의 0.44 (M9의 0.2 / 0.45 비율).
    constexpr float kBodyWidth = 0.42f;
    constexpr float kNoseSize = 0.08f;
    constexpr float kNoseForward = 0.25f;
    constexpr float kNoseUp = 0.44f * Game::CharacterConstants::kHalfExtents.y;

    SceneObject MakeObject(const Math::Vec3& position, float yaw, const Math::Vec3& size, const Math::Vec4& color)
    {
        const Math::Quat rotation = Math::Quat::FromAxisAngle(Math::Vec3::UnitY(), yaw);
        return { Math::Transform(rotation, position, size).ToMatrix(), color };
    }

    Math::Vec4 LevelColor(Game::LevelBoxKind kind)
    {
        switch (kind)
        {
        case Game::LevelBoxKind::Floor: return kFloorColor;
        case Game::LevelBoxKind::Wall: return kWallColor;
        default: return kBlockColor;
        }
    }
}

std::filesystem::path Game::ResolveScenePath(const std::filesystem::path& argument)
{
    if (argument != L"sponza")
    {
        return argument;
    }
    const std::filesystem::path relative = std::filesystem::path(L"assets") / L"external" / L"Sponza" / L"glTF" / L"Sponza.gltf";
    std::filesystem::path dir = Paths::ExecutableDir();
    for (int depth = 0; depth < 8 && !dir.empty(); ++depth)
    {
        std::error_code ec;
        if (std::filesystem::exists(dir / relative, ec))
        {
            return dir / relative;
        }
        const std::filesystem::path parent = dir.parent_path();
        if (parent == dir)
        {
            break;
        }
        dir = parent;
    }
    return relative;
}

bool Game::LoadBackgroundScene(RenderThread& renderThread, const std::filesystem::path& path, BackgroundScene& out, bool buildBlas)
{
    const int64_t start = Clock::Now();
    Asset::Scene cpuScene;
    Asset::GltfLoadStats stats;
    std::string error;
    if (!Asset::LoadGltfFile(path, Asset::GltfLoadOptions{}, cpuScene, stats, error))
    {
        Log::Error("Scene load failed ({}): {}. Drawing the game objects without a background", path.string(), error);
        return false;
    }
    const std::shared_ptr<const Asset::Scene> scene = std::make_shared<const Asset::Scene>(std::move(cpuScene));
    RenderCommands& commands = renderThread.Commands();
    SceneLoadResult load;
    SceneUploadOptions upload;
    upload.rayTracing.enabled = buildBlas;
    commands.LoadScene(scene, upload, &load);
    renderThread.Flush();
    if (!load.loaded)
    {
        Log::Error("Scene upload failed ({})", path.string());
        return false;
    }
    out.active = true;
    out.boundsMin = scene->worldBounds.min;
    out.boundsMax = scene->worldBounds.max;
    std::vector<SceneObject> objects;
    objects.reserve(scene->meshNodes.size());
    for (const uint32_t nodeIndex : scene->meshNodes)
    {
        objects.push_back({ scene->nodes[nodeIndex].world, Math::Vec4(1.0f, 1.0f, 1.0f, 1.0f) });
    }
    out.proxies.resize(objects.size(), kInvalidProxyId);
    commands.CreateProxies(ProxyMesh::Scene, objects, out.proxies, 0);
    Log::Info("Background scene loaded ({}): {} mesh nodes, bounds ({:.2f}, {:.2f}, {:.2f}) - ({:.2f}, {:.2f}, {:.2f}), CPU {:.2f} ms, "
        "upload {:.2f} ms, total {:.2f} ms", path.filename().string(), objects.size(), out.boundsMin.x, out.boundsMin.y, out.boundsMin.z,
        out.boundsMax.x, out.boundsMax.y, out.boundsMax.z, stats.timings.totalMs, load.stats.totalMs, Clock::ToMilliseconds(Clock::Now() - start));
    return true;
}

void Game::ReleaseBackgroundScene(RenderCommands& commands, BackgroundScene& scene)
{
    if (!scene.active)
    {
        return;
    }
    commands.DestroyProxies(scene.proxies);
    commands.UnloadScene();
    scene = {};
}

Math::Mat4 Game::GameProxies::CharacterWorld(const BodyPose& player, const Math::Vec3& pelvisOffset)
{
    // 메시의 앞은 모델 공간 -Z다 (glTF +Z 앞을 로더가 Z 반전). 몸 yaw 0은 +Z를 보므로 π를 더한다.
    // 메시는 0.7배(키 1.25 m, 충돌 상자 높이 1.26 m)로 줄인다 (결정 0083). 골반이 상자 중심선에 오게 골반 수평 자리만큼 옮긴다.
    const Math::Quat rotation = Math::Quat::FromAxisAngle(Math::Vec3::UnitY(), player.yaw + kPi);
    const Math::Vec3 feet = player.position - Math::Vec3(0.0f, CharacterConstants::kHalfExtents.y, 0.0f);
    const float scale = AnimConstants::kMeshScale;
    return Math::Transform(rotation, feet - rotation.RotateVector(pelvisOffset * scale), Math::Vec3(scale)).ToMatrix();
}

void Game::GameProxies::ShowLevelBoxes(RenderCommands& commands, const LevelData& level)
{
    std::vector<SceneObject> boxes;
    for (const LevelBox& box : level.boxes)
    {
        if (box.kind == LevelBoxKind::CameraBlocker)
        {
            continue;
        }
        Math::Vec3 max = box.bounds.max;
        if (!level.drawBoxes && box.kind == LevelBoxKind::Floor)
        {
            // 배경 메시가 있는 레벨(Sponza)의 바닥 상자 윗면은 메시 바닥과 같은 높이다. 표시만 1 cm 내려 z-fighting을 피한다.
            max.y -= 0.01f;
        }
        const Math::Vec3 center = (box.bounds.min + max) * 0.5f;
        boxes.push_back(MakeObject(center, 0.0f, max - box.bounds.min, LevelColor(box.kind)));
    }
    m_levelIds.assign(boxes.size(), kInvalidProxyId);
    commands.CreateProxies(ProxyMesh::Cube, boxes, m_levelIds);
    ++m_levelShows;
}

void Game::GameProxies::HideLevelBoxes(RenderCommands& commands)
{
    if (!m_levelIds.empty())
    {
        commands.DestroyProxies(m_levelIds);
        m_levelIds.clear();
    }
}

void Game::GameProxies::Sync(RenderCommands& commands, const LevelData& level, bool showLevelBoxes, const BodyPose& player,
    const BodyPose& orbiter, uint32_t collectedItems, const AnimPose& anim, CharacterAnimator* animator, double simSeconds,
    const ItemVisualSettings* itemVisual)
{
    const bool first = m_ids.empty();
    if (first)
    {
        m_skinned = !m_hideCharacter && animator != nullptr && animator->Loaded();
    }
    const Math::Vec3 forward{ std::sin(player.yaw), 0.0f, std::cos(player.yaw) };
    const Math::Vec3 nosePosition = player.position + forward * kNoseForward + Math::Vec3(0.0f, kNoseUp, 0.0f);
    const uint32_t itemCount = static_cast<uint32_t>(level.items.size());
    // 큐브 프록시: (상자 캐릭터면 몸, 코), 도는 큐브, 아이템.
    SceneObject objects[3 + kMaxItems];
    size_t objectCount = 0;
    if (!m_skinned && !m_hideCharacter)
    {
        objects[objectCount++] = MakeObject(player.position, player.yaw, { kBodyWidth, 2.0f * CharacterConstants::kHalfExtents.y, kBodyWidth }, kPlayerColor);
        objects[objectCount++] = MakeObject(nosePosition, player.yaw, Math::Vec3(kNoseSize), kNoseColor);
    }
    objects[objectCount++] = MakeObject(orbiter.position, orbiter.yaw, Math::Vec3(WorldConstants::kOrbiterSize), kOrbiterColor);
    for (uint32_t i = 0; i < itemCount; ++i)
    {
        const bool collected = ((collectedItems >> i) & 1u) != 0;
        const float size = collected ? kHiddenItemScale : 2.0f * kItemHalf * 0.85f;
        // 판정 상자(ItemBounds)는 그대로 두고 그리는 world만 돌리고 띄운다 (결정 0086). 숨긴 아이템은 그 자리에 둔다.
        const ItemVisualPose visual = itemVisual != nullptr && !collected ? EvaluateItemVisual(*itemVisual, simSeconds, i) : ItemVisualPose{};
        objects[objectCount++] = MakeObject(level.items[i] + Math::Vec3(0.0f, visual.lift, 0.0f), kItemYaw + visual.yaw, Math::Vec3(size), kItemColor);
    }
    const bool cut = player.teleports != m_teleports;
    m_teleports = player.teleports;
    // 프레임 수로 센다: world를 보낸 프레임, 그중 cut을 보낸 프레임.
    bool sent = false;
    if (m_skinned)
    {
        // 스킨드 캐릭터: 포즈는 프레임마다 (idle도 매 프레임 바뀐다), world는 바뀌었거나 cut일 때.
        m_palette.resize(animator->JointCount());
        animator->Evaluate(anim, m_palette);
        const SceneObject character{ CharacterWorld(player, animator->PelvisOffset()), Math::Vec4(1.0f, 1.0f, 1.0f, 1.0f) };
        if (first)
        {
            m_character = character;
            commands.CreateSkinnedProxies(animator->Mesh(), std::span<const SceneObject>(&m_character, 1), std::span<ProxyId>(&m_characterId, 1));
        }
        else if (cut || std::memcmp(&character, &m_character, sizeof(SceneObject)) != 0)
        {
            // cut이면 world가 그대로여도 보낸다: 포즈가 처음으로 돌아가 앞 스킨드 위치를 쓰면 안 된다 (결정 0073).
            m_character = character;
            commands.UpdateProxies(std::span<const ProxyId>(&m_characterId, 1), std::span<const SceneObject>(&m_character, 1), cut);
            sent = true;
        }
        commands.UpdateSkinnedPoses(std::span<const ProxyId>(&m_characterId, 1), m_palette, animator->JointCount());
    }
    // 충돌 상자 표시 (결정 0082, 처음 프레임은 M10과 같은 순서: 캐릭터 → 레벨 상자 → 물체): 보이는 동안만 프록시가 있다. 렌더 쪽만이라 시뮬레이션·기록과 상관없다.
    if (showLevelBoxes && m_levelIds.empty())
    {
        ShowLevelBoxes(commands, level);
    }
    else if (!showLevelBoxes && !m_levelIds.empty())
    {
        HideLevelBoxes(commands);
    }
    if (first)
    {
        m_objects.assign(objects, objects + objectCount);
        m_ids.resize(m_objects.size(), kInvalidProxyId);
        commands.CreateProxies(ProxyMesh::Cube, m_objects, m_ids);
        return;
    }
    // 바뀐 것만 보낸다 (결정 0022). 멈춰 있으면 명령이 없고, 렌더러는 앞 world = 지금 world로 본다 (모션 0).
    if (std::memcmp(objects, m_objects.data(), objectCount * sizeof(SceneObject)) != 0)
    {
        m_objects.assign(objects, objects + objectCount);
        commands.UpdateProxies(m_ids, m_objects, cut);
        sent = true;
    }
    m_updates += sent ? 1 : 0;
    m_cuts += (sent && cut) ? 1 : 0;
}

void Game::GameProxies::Release(RenderCommands& commands)
{
    if (m_characterId != kInvalidProxyId)
    {
        commands.DestroyProxies(std::span<const ProxyId>(&m_characterId, 1));
        m_characterId = kInvalidProxyId;
    }
    HideLevelBoxes(commands);
    if (!m_ids.empty())
    {
        commands.DestroyProxies(m_ids);
        m_ids.clear();
        m_objects.clear();
    }
}

Math::Vec3 Game::OrbitCamera::Forward(const ViewPose& pose)
{
    const float cosPitch = std::cos(pose.pitch);
    return { std::sin(pose.yaw) * cosPitch, -std::sin(pose.pitch), std::cos(pose.yaw) * cosPitch };
}

Math::Vec3 Game::OrbitCamera::Target(const BodyPose& player)
{
    return player.position + Math::Vec3(0.0f, kTargetHeight, 0.0f);
}

float Game::OrbitCamera::SpringArm(const Math::Vec3& target, const Math::Vec3& forward, std::span<const Aabb> blockers, float distance)
{
    // 대상이 든 상자는 무시한다 (RayCast). 닿으면 그 앞 kArmMargin에 둔다.
    const float t = RayCast(target, forward * -distance, blockers);
    return t < 1.0f ? std::max(kMinArm, distance * t - kArmMargin) : distance;
}

void Game::OrbitCamera::Fill(SceneView& view, float aspect, const BodyPose& player, const ViewPose& pose, std::span<const Aabb> blockers,
    bool springArm)
{
    Math::Vec3 target = Target(player);
    const Math::Vec3 forward = Forward(pose);
    const float arm = springArm ? SpringArm(target, forward, blockers, m_distance) : m_distance;
    m_arm = arm;
    Math::Vec3 eye = target - forward * arm;
    if (m_overview)
    {
        // +X 끝 위(2층 회랑 높이)에서 경기장을 긴 축을 따라 내려다본다.
        eye = { 5.5f, 5.0f, 0.32f };
        target = { -2.5f, 0.75f, 0.32f };
    }
    const Math::Mat4 cameraView = Math::Mat4::LookAtLH(eye, target, Math::Vec3(0.0f, 1.0f, 0.0f));
    view.viewProjection = cameraView * Math::Mat4::PerspectiveFovLH(kFovY, aspect, kNearZ, kFarZ);
    view.cameraView = cameraView;
    view.cameraFovY = kFovY;
    view.cameraAspect = aspect;
    view.cameraNearZ = kNearZ;
    view.cameraFarZ = kFarZ;
    view.cameraPosition = eye;
    view.cameraCut = !m_valid || m_aspect != aspect || m_teleports != player.teleports;
    view.previousViewProjection = view.cameraCut ? view.viewProjection : m_previous;
    m_cuts += (view.cameraCut && m_valid) ? 1 : 0;
    m_valid = true;
    m_aspect = aspect;
    m_teleports = player.teleports;
    m_previous = view.viewProjection;
}
