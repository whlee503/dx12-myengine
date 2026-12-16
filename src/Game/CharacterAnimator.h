#pragma once

#include "Anim/Skeleton.h"
#include "Game/CharacterAnim.h"
#include "Math/Matrix.h"
#include "Renderer/RenderCommands.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace Asset
{
    struct Scene;
}

// 캐릭터 애니메이션의 렌더 쪽 (M10-4, 결정 0077·0078): 상태 머신의 렌더 자세(AnimPose)에서 Mannequiny 포즈를 샘플링·블렌딩해
// 관절 팔레트를 만든다. 게임 스레드에서 프레임마다 한 번 돈다. 시뮬레이션 상태는 바꾸지 않는다.
//
// 블렌드 순서 (관절 TRS, 회전은 짧은 경로 nlerp):
//   이동 = idle(대기 시간) ↔ run(위상 × 클립 길이)을 clamp(speed / 4 m/s)로
//   공중 = 도약(air_jump_anticipation) → 공중(air_jump)을 도약 클립 끝에서 넘김 (떨어져 시작한 공중은 처음부터 air_jump)
//   포즈 = 이동 ↔ 공중(air), 그 결과 ↔ 착지(air_land, land)
// 공중 포즈는 골반 높이를 서 있는 높이로 고정한다 (클립 골반이 0.4 m 내려가면 몸 전체가 충돌 상자 안에서 가라앉는다).
// in-place: run·idle·air_land의 골반 수평 이동은 1 mm 안이라 그대로 쓴다. 도약 클립의 골반 수평 이동(12 cm)은 버린다.
namespace Game
{
    class CharacterAnimator
    {
    public:
        // Mannequiny(assets/external/Mannequiny/mannequiny-0.3.0.glb)를 읽어 스킨드 메시로 올린다. 메시 결과를 flush로 기다린다.
        // 에셋이나 필요한 클립이 없으면 false (호출한 쪽이 상자 캐릭터로 그린다).
        bool Load(RenderCommands& commands, const std::function<void()>& flush);
        // CPU 쪽만 (에셋, 스켈레톤, 클립): 측정(--anim-bench)과 Load가 쓴다.
        bool LoadAsset();
        void Release(RenderCommands& commands);
        bool Loaded() const { return m_mesh.loaded; }
        bool AssetLoaded() const { return m_scene != nullptr; }
        // 마지막 Evaluate의 관절 world (모델 공간). 측정이 발 관절을 읽는다.
        const Math::Mat4& JointWorld(uint32_t joint) const { return m_world[joint]; }
        const Anim::Skeleton& Skeleton() const { return m_skeleton; }
        float RunClipSeconds() const { return m_clips[kRun].Duration(); }
        // run 클립(idle 첫 키와 runWeight로 섞은 포즈)의 한 주기 모델 공간 보폭 (Anim::MeasureStride, 접지 판정 2 cm, 600 표본, 결정 0078).
        // 게임 world 보폭은 × AnimConstants::kMeshScale.
        float MeasureRunStride(float runWeight, uint32_t footL, uint32_t footR) const;
        SkinnedMeshId Mesh() const { return m_mesh.id; }
        uint32_t JointCount() const { return static_cast<uint32_t>(m_skeleton.JointCount()); }
        // 모델 공간에서 서 있는 골반의 수평 자리 (idle 첫 키). 메시를 이만큼 옮겨 골반을 충돌 상자 가운데에 둔다.
        const Math::Vec3& PelvisOffset() const { return m_pelvisOffset; }

        // 렌더 자세의 팔레트 (관절 수만큼).
        void Evaluate(const AnimPose& pose, std::span<Math::Mat4> palette);
        // 마지막 Evaluate의 가중치 (HUD 표시).
        struct Weights
        {
            float run = 0.0f;
            float air = 0.0f;
            float land = 0.0f;
            float rate = 0.0f; // run 재생 속도 (1배 = 클립 그대로)
        };
        const Weights& LastWeights() const { return m_weights; }
        // 마지막 Evaluate의 CPU 시간 (µs, 포즈 샘플링·블렌딩·팔레트).
        double LastEvaluateUs() const { return m_lastUs; }

    private:
        enum ClipSlot
        {
            kIdle,
            kRun,
            kTakeoff,
            kAir,
            kLand,
            kClipCount,
        };

        void Sample(ClipSlot slot, float playTime, bool loop, std::span<Math::Transform> out);

        std::shared_ptr<const Asset::Scene> m_scene;
        Anim::Skeleton m_skeleton;
        std::vector<Anim::Clip> m_clips; // ClipSlot 순서
        SkinnedMeshLoadResult m_mesh;
        uint32_t m_pelvis = 0;
        float m_standingPelvisY = 0.0f;
        Math::Vec3 m_pelvisOffset;
        std::vector<Math::Transform> m_pose;
        std::vector<Math::Transform> m_other;
        std::vector<Math::Transform> m_air;
        std::vector<Math::Mat4> m_world;
        Weights m_weights;
        double m_lastUs = 0.0;
    };
}
