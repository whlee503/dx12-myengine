#include "App/SceneSkinned.h"

#include "Anim/Skeleton.h"
#include "Asset/GltfLoader.h"
#include "Asset/SceneData.h"
#include "Core/Log.h"
#include "Core/Paths.h"
#include "Math/Quat.h"
#include "Math/Transform.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace
{
    constexpr float kPi = 3.14159265358979f;
    // 재생 시간의 기준 (프레임 번호 → 초).
    constexpr double kFramesPerSecond = 60.0;
    // 발 높이 (씬 AABB 비율). Sponza AABB는 y -1.0~11.4이고 바닥이 약 0이다 (SceneCubes 주석).
    constexpr float kFloor = 1.0f / 12.4f;
    // 격자 가운데 (씬 AABB 비율, x·z). SceneCubes 격자의 가운데와 같다 (Sponza 중정 바닥).
    constexpr float kCenter[2] = { 0.5f, 0.5f };
    constexpr const char* kAsset = "assets/external/Mannequiny/mannequiny-0.3.0.glb";

    // 실행 파일 폴더에서 위로 올라가며 에셋을 찾는다 (build/<preset>/bin → 저장소 루트).
    std::filesystem::path FindAsset()
    {
        std::filesystem::path dir = Paths::ExecutableDir();
        for (int i = 0; i < 8 && !dir.empty(); ++i)
        {
            const std::filesystem::path candidate = dir / kAsset;
            if (std::filesystem::exists(candidate))
            {
                return candidate;
            }
            const std::filesystem::path parent = dir.parent_path();
            if (parent == dir)
            {
                break;
            }
            dir = parent;
        }
        return {};
    }

    Math::Vec4 CharacterColor(uint32_t index)
    {
        // 머티리얼이 색을 정하므로 오브젝트 색은 G-buffer가 읽지 않는다 (ObjectData.color는 RT hit 등 다른 곳의 기본값).
        (void)index;
        return { 1.0f, 1.0f, 1.0f, 1.0f };
    }
}

bool SceneSkinned::Load(RenderCommands& commands, const Settings& settings, const std::function<void()>& flush)
{
    const std::filesystem::path path = FindAsset();
    if (path.empty())
    {
        Log::Warning("--scene-skinned: {} not found (run tools/fetch-mannequiny.ps1); no skinned proxies", kAsset);
        return false;
    }
    auto scene = std::make_shared<Asset::Scene>();
    Asset::GltfLoadStats stats;
    std::string error;
    if (!Asset::LoadGltfFile(path, {}, *scene, stats, error))
    {
        Log::Error("--scene-skinned: loading {} failed: {}", path.string(), error);
        return false;
    }
    if (scene->skins.empty() || !Anim::BuildSkeleton(*scene, 0, m_skeleton, error))
    {
        Log::Error("--scene-skinned: no usable skin in {} ({})", path.string(), error);
        return false;
    }
    m_clips.clear();
    m_clip = -1;
    for (const Asset::Animation& animation : scene->animations)
    {
        m_clips.push_back(Anim::BuildClip(*scene, animation, m_skeleton));
        if (m_clips.back().name == settings.clip)
        {
            m_clip = static_cast<int32_t>(m_clips.size() - 1);
        }
    }
    if (m_clip < 0 && settings.clip != "bind")
    {
        Log::Warning("--scene-skinned-clip: no clip named '{}', standing in the bind pose", settings.clip);
    }

    m_scene = scene;
    commands.LoadSkinnedMesh(m_scene, &m_mesh);
    flush();
    if (!m_mesh.loaded)
    {
        Log::Error("--scene-skinned: skinned mesh upload failed");
        m_scene.reset();
        return false;
    }
    const size_t joints = m_skeleton.JointCount();
    m_local.resize(joints);
    m_world.resize(joints);
    Log::Info("Scene skinned: {} ({} vertices, {} joints, {} draws, upload {:.2f} ms), clip {}", path.filename().string(), m_mesh.vertices,
        m_mesh.joints, m_mesh.draws, m_mesh.uploadMs, m_clip >= 0 ? m_clips[static_cast<size_t>(m_clip)].name : std::string("bind pose"));
    return true;
}

void SceneSkinned::Sync(RenderCommands& commands, const Settings& settings, uint64_t frame, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax,
    const std::function<void()>& flush)
{
    const uint32_t count = settings.count;
    if (m_proxyIds.size() > count)
    {
        commands.DestroyProxies(std::span<const ProxyId>(m_proxyIds).subspan(count));
        m_proxyIds.resize(count);
    }
    if (count == 0 || m_failed)
    {
        return;
    }
    if (!m_mesh.loaded && !Load(commands, settings, flush))
    {
        m_failed = true;
        return;
    }

    const uint64_t timeFrame = std::min(frame + settings.frameOffset, settings.holdFrame);
    const uint64_t motionFrame = settings.cutFrames > 0 ? timeFrame % settings.cutFrames : timeFrame;
    const bool cut = settings.cutFrames > 0 && frame > 0 && motionFrame == 0;
    const bool walk = settings.walkRadius > 0.0f;
    const uint32_t columns = static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(count))));
    const uint32_t rows = (count + columns - 1) / columns;
    const float floorY = boundsMin.y + (boundsMax.y - boundsMin.y) * kFloor;
    const float centerX = boundsMin.x + (boundsMax.x - boundsMin.x) * kCenter[0];
    const float centerZ = boundsMin.z + (boundsMax.z - boundsMin.z) * kCenter[1];
    const size_t joints = m_skeleton.JointCount();
    m_objects.resize(count);
    m_palettes.resize(static_cast<size_t>(count) * joints);
    for (uint32_t i = 0; i < count; ++i)
    {
        const float column = static_cast<float>(i % columns) - 0.5f * static_cast<float>(columns - 1);
        const float row = static_cast<float>(i / columns) - 0.5f * static_cast<float>(rows - 1);
        Math::Vec3 position{ centerX + column * settings.spacing, floorY, centerZ + row * settings.spacing };
        // 방향은 캐릭터마다 황금각으로 돌린다 (모두 같은 쪽을 보면 겹쳐 보인다).
        float yaw = std::fmod(static_cast<float>(i) * 2.39996f, 2.0f * kPi);
        if (walk)
        {
            // 원 위 각도 = 처음 자리(같은 간격) + 각속도 × 시간. 반시계(+y 축 둘레)로 돌고 진행 방향(접선)을 본다.
            const double seconds = static_cast<double>(motionFrame) / kFramesPerSecond;
            const float angle = static_cast<float>(std::fmod(2.0 * kPi * i / count + settings.walkSpeed / settings.walkRadius * seconds, 2.0 * kPi));
            position = { centerX + settings.walkRadius * std::cos(angle), floorY, centerZ - settings.walkRadius * std::sin(angle) };
            // 주의: Mannequiny의 앞은 -z다 (M10-4 MeasureStride로 확인). 그래서 이 yaw(angle + pi)는 캐릭터가
            // 진행 방향의 반대를 보게 한다. 진행 방향을 보려면 yaw = angle이다. M10-3 반사 디노이즈 측정(0076)의
            // 화면을 그대로 재현하려고 고치지 않았다.
            yaw = angle + kPi;
        }
        const Math::Quat facing = Math::Quat::FromAxisAngle(Math::Vec3::UnitY(), yaw);
        m_objects[i].world = Math::Transform(facing, position, Math::Vec3(1.0f)).ToMatrix();
        m_objects[i].color = CharacterColor(i);

        const std::span<Math::Mat4> palette(m_palettes.data() + static_cast<size_t>(i) * joints, joints);
        if (m_clip >= 0 && frame >= settings.bindFrames)
        {
            const Anim::Clip& clip = m_clips[static_cast<size_t>(m_clip)];
            // 캐릭터마다 위상을 달리한다 (0.37초씩).
            const double playTime = static_cast<double>(motionFrame) / kFramesPerSecond + static_cast<double>(i) * 0.37;
            Anim::SampleClip(m_skeleton, clip, Anim::LoopClipTime(clip, playTime), m_local);
        }
        else
        {
            Anim::BindPoseLocal(m_skeleton, m_local);
        }
        Anim::ComputeJointWorlds(m_skeleton, m_local, m_world);
        Anim::ComputeSkinPalette(m_skeleton, m_world, palette);
    }

    const size_t existing = m_proxyIds.size();
    if (existing > 0 && (cut || walk))
    {
        // 격자: world는 그대로다. cut만 알린다 (앞 world와 앞 스킨드 위치를 이 프레임에 쓰지 않는다). 걷기: 프레임마다 world를 보낸다.
        commands.UpdateProxies(std::span<const ProxyId>(m_proxyIds), std::span<const SceneObject>(m_objects.data(), existing), cut);
    }
    if (count > existing)
    {
        m_proxyIds.resize(count, kInvalidProxyId);
        commands.CreateSkinnedProxies(m_mesh.id, std::span<const SceneObject>(m_objects).subspan(existing),
            std::span<ProxyId>(m_proxyIds).subspan(existing));
    }
    commands.UpdateSkinnedPoses(m_proxyIds, m_palettes, static_cast<uint32_t>(joints));
}

void SceneSkinned::Release(RenderCommands& commands)
{
    commands.DestroyProxies(m_proxyIds);
    m_proxyIds.clear();
    m_objects.clear();
    if (m_mesh.loaded)
    {
        commands.UnloadSkinnedMesh(m_mesh.id);
        m_mesh = {};
    }
    m_scene.reset();
}
