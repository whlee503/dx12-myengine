#include "Game/CharacterAnimator.h"

#include "Anim/AnimBlend.h"
#include "Asset/GltfLoader.h"
#include "Asset/SceneData.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Paths.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr const char* kAsset = "assets/external/Mannequiny/mannequiny-0.3.0.glb";
    constexpr const char* kClipNames[] = { "idle", "run", "air_jump_anticipation", "air_jump", "air_land" };
    // 도약 클립 끝에서 공중 클립으로 넘기는 시간 (초).
    constexpr float kTakeoffToAirFade = 0.08f;

    // 실행 파일 폴더에서 위로 올라가며 에셋을 찾는다 (build/<preset>/bin → 저장소 루트, App/SceneSkinned와 같다).
    std::filesystem::path FindAsset()
    {
        std::filesystem::path dir = Paths::ExecutableDir();
        for (int i = 0; i < 8 && !dir.empty(); ++i)
        {
            const std::filesystem::path candidate = dir / kAsset;
            std::error_code ec;
            if (std::filesystem::exists(candidate, ec))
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
}

bool Game::CharacterAnimator::Load(RenderCommands& commands, const std::function<void()>& flush)
{
    if (!AssetLoaded() && !LoadAsset())
    {
        return false;
    }
    commands.LoadSkinnedMesh(m_scene, &m_mesh);
    flush();
    if (!m_mesh.loaded)
    {
        Log::Error("Character: skinned mesh upload failed");
        return false;
    }
    Log::Info("Character: {} vertices, {} joints, {} draws, upload {:.2f} ms", m_mesh.vertices, m_mesh.joints, m_mesh.draws, m_mesh.uploadMs);
    return true;
}

bool Game::CharacterAnimator::LoadAsset()
{
    const std::filesystem::path path = FindAsset();
    if (path.empty())
    {
        Log::Warning("Character: {} not found (run tools/fetch-mannequiny.ps1); drawing the box character", kAsset);
        return false;
    }
    auto scene = std::make_shared<Asset::Scene>();
    Asset::GltfLoadStats stats;
    std::string error;
    if (!Asset::LoadGltfFile(path, {}, *scene, stats, error))
    {
        Log::Error("Character: loading {} failed: {}", path.string(), error);
        return false;
    }
    if (scene->skins.empty() || !Anim::BuildSkeleton(*scene, 0, m_skeleton, error))
    {
        Log::Error("Character: no usable skin in {} ({})", path.string(), error);
        return false;
    }
    m_clips.assign(kClipCount, {});
    for (int slot = 0; slot < kClipCount; ++slot)
    {
        const auto it = std::find_if(scene->animations.begin(), scene->animations.end(),
            [&](const Asset::Animation& a) { return a.name == kClipNames[slot]; });
        if (it == scene->animations.end())
        {
            Log::Error("Character: clip '{}' missing in {}", kClipNames[slot], path.string());
            return false;
        }
        m_clips[slot] = Anim::BuildClip(*scene, *it, m_skeleton);
    }
    const size_t joints = m_skeleton.JointCount();
    m_pose.resize(joints);
    m_other.resize(joints);
    m_air.resize(joints);
    m_world.resize(joints);
    m_pelvis = m_skeleton.evalOrder.front();
    // 서 있는 골반 높이와 수평 자리: idle 첫 키.
    Anim::SampleClip(m_skeleton, m_clips[kIdle], m_clips[kIdle].startTime, m_pose);
    m_standingPelvisY = m_pose[m_pelvis].translation.y;
    Anim::ComputeJointWorlds(m_skeleton, m_pose, m_world);
    m_pelvisOffset = { m_world[m_pelvis].m[3][0], 0.0f, m_world[m_pelvis].m[3][2] };

    m_scene = scene;
    Log::Info("Character: {}, clips idle {:.3f} s, run {:.3f} s (stride {:.3f} m, {:.2f} m/s at 1x), "
        "takeoff {:.3f} s, air {:.3f} s, land {:.3f} s; pelvis offset ({:.3f}, {:.3f}) m, mesh scale {:.2f}", path.filename().string(), m_clips[kIdle].Duration(), m_clips[kRun].Duration(), AnimConstants::kRunStride,
        AnimConstants::kRunStride / m_clips[kRun].Duration(), m_clips[kTakeoff].Duration(), m_clips[kAir].Duration(), m_clips[kLand].Duration(),
        m_pelvisOffset.x, m_pelvisOffset.z, AnimConstants::kMeshScale);
    return true;
}

void Game::CharacterAnimator::Release(RenderCommands& commands)
{
    if (m_mesh.loaded)
    {
        commands.UnloadSkinnedMesh(m_mesh.id);
        m_mesh = {};
    }
    m_scene.reset();
}

void Game::CharacterAnimator::Sample(ClipSlot slot, float playTime, bool loop, std::span<Math::Transform> out)
{
    const Anim::Clip& clip = m_clips[slot];
    const float time = loop ? Anim::LoopClipTime(clip, playTime) : std::min(clip.startTime + playTime, clip.endTime);
    Anim::SampleClip(m_skeleton, clip, time, out);
}

void Game::CharacterAnimator::Evaluate(const AnimPose& pose, std::span<Math::Mat4> palette)
{
    const int64_t start = Clock::Now();
    // 이동: idle ↔ run. run은 위상으로 샘플링한다 (재생 속도 = 실제 속도 / 클립의 이동 속도, 결정 0078).
    const float run = std::clamp(pose.speed / AnimConstants::kFullRunSpeed, 0.0f, 1.0f);
    Sample(kIdle, pose.idleSeconds, true, m_pose);
    if (run > 0.0f)
    {
        const Anim::Clip& clip = m_clips[kRun];
        Anim::SampleClip(m_skeleton, clip, clip.startTime + pose.phase * clip.Duration(), m_other);
        Anim::BlendPoses(m_pose, m_other, run, m_pose);
    }
    // 공중: 도약 → 공중. air_jump는 반복 클립이 아니라 한 번 재생하는 동작이다 (앞 절반은 몸을 펴며 팔을 들고, 뒤 절반은 무릎을 접는다.
    // air_land가 그 접은 자세에서 시작한다). 점프는 도약 뒤 한 번 재생하고 마지막(접은) 자세를 유지한다. 걸어서 떨어지면 처음부터 접은 자세.
    // 골반은 서 있는 높이와 자리로 둔다.
    if (pose.air > 0.0f)
    {
        const float takeoff = m_clips[kTakeoff].Duration();
        if (pose.jumped && pose.airSeconds < takeoff)
        {
            Sample(kTakeoff, pose.airSeconds, false, m_air);
            const float fade = std::clamp((pose.airSeconds - (takeoff - kTakeoffToAirFade)) / kTakeoffToAirFade, 0.0f, 1.0f);
            if (fade > 0.0f)
            {
                Sample(kAir, 0.0f, false, m_other);
                Anim::BlendPoses(m_air, m_other, fade, m_air);
            }
        }
        else
        {
            Sample(kAir, pose.jumped ? pose.airSeconds - takeoff : m_clips[kAir].Duration(), false, m_air);
        }
        Math::Vec3& pelvis = m_air[m_pelvis].translation;
        pelvis = { m_pose[m_pelvis].translation.x, m_standingPelvisY, m_pose[m_pelvis].translation.z };
        Anim::BlendPoses(m_pose, m_air, pose.air, m_pose);
    }
    // 착지: 클립을 처음부터 (끝에서 멈춤).
    if (pose.land > 0.0f)
    {
        Sample(kLand, pose.landSeconds, false, m_other);
        Anim::BlendPoses(m_pose, m_other, pose.land, m_pose);
    }
    Anim::ComputeJointWorlds(m_skeleton, m_pose, m_world);
    Anim::ComputeSkinPalette(m_skeleton, m_world, palette);
    m_weights = { run, pose.air, pose.land, pose.speed * m_clips[kRun].Duration() / AnimConstants::kRunStride };
    m_lastUs = Clock::ToMilliseconds(Clock::Now() - start) * 1000.0;
}

float Game::CharacterAnimator::MeasureRunStride(float runWeight, uint32_t footL, uint32_t footR) const
{
    std::vector<Math::Transform> idle(m_skeleton.JointCount());
    Anim::SampleClip(m_skeleton, m_clips[kIdle], m_clips[kIdle].startTime, idle);
    const Anim::StrideSettings settings{ { footL, footR }, runWeight, 600, 0.02f };
    return Anim::MeasureStride(m_skeleton, m_clips[kRun], settings, runWeight < 1.0f ? std::span<const Math::Transform>(idle)
                                                                                     : std::span<const Math::Transform>()).strideLength;
}
