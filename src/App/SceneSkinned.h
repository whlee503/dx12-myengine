#pragma once

#include "Anim/Skeleton.h"
#include "Math/Vector.h"
#include "Renderer/RenderCommands.h"
#include "Renderer/SceneView.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Asset
{
    struct Scene;
}

// 씬 위에 세우는 스킨드 캐릭터 프록시 (M10-2, --scene-skinned N, 결정 0070~0073). compute 스키닝, 스킨드 프록시의 G-buffer·CSM 그리기,
// 스킨드 오브젝트 모션을 확인하고 CPU 대 GPU 스키닝을 잰다. M10-4에서 게임 캐릭터가 같은 경로를 쓴다.
//
// - Mannequiny(assets/external/Mannequiny/mannequiny-0.3.0.glb, tools/fetch-mannequiny.ps1)를 처음 Sync에서 읽어 스킨드 메시로 올린다.
// - N개를 씬 AABB 바닥 가운데 격자에 세우고 제자리에서 클립(기본 run)을 반복 재생한다. 캐릭터마다 위상과 방향이 다르다.
// - 재생 시간은 프레임 번호로 정한다 (60 fps 기준): 렌더 스레드 켬/끔, 다시 실행이 같은 화면이다 (SceneCubes와 같은 이유).
// - cutFrames가 0이 아니면 그 간격마다 재생을 처음으로 되돌리고 그 프레임을 cut으로 보낸다 (앞 스킨드 위치를 쓰지 않는다).
// - walkRadius가 0이 아니면 (M10-3) 격자 대신 가운데를 도는 원 하나에 같은 간격으로 서서 walkSpeed로 돈다 (진행 방향을 본다).
//   world가 프레임마다 바뀌어 TLAS refit과 반사 디노이즈의 움직이는 스킨드 메시를 본다.
// - 움직임·재생의 프레임 = min(프레임 번호 + frameOffset, holdFrame) (CameraPath와 같다). 디노이즈 기준 화면(그 시점에 멈춘 장면을
//   여러 프레임 누적)에 쓴다.
class SceneSkinned
{
public:
    struct Settings
    {
        uint32_t count = 0;      // --scene-skinned N
        std::string clip = "run"; // --scene-skinned-clip NAME ("bind"면 바인드 포즈로 멈춰 선다)
        uint32_t cutFrames = 0;  // --scene-skinned-cut N
        float spacing = 1.2f;    // --scene-skinned-spacing M (격자 간격, m)
        float walkRadius = 0.0f; // --scene-skinned-walk R (원 반지름, m, M10-3)
        float walkSpeed = 1.5f;  // --scene-skinned-walk-speed V (m/s)
        uint64_t holdFrame = UINT64_MAX; // --scene-skinned-hold F
        uint64_t frameOffset = 0;        // --scene-skinned-offset K
        uint64_t bindFrames = 0;         // --scene-skinned-bind-frames N (처음 N프레임은 바인드 포즈, 스킨드 BLAS refit 저하 측정용)
    };

    // 프록시를 settings.count개로 맞추고(생성, 파괴) 프레임 frame의 포즈를 보낸다. 씬을 그리는 프레임마다 부른다.
    // 메시를 처음 올릴 때 flush로 렌더 쪽 결과를 기다린다. 에셋이 없으면 한 번 경고하고 아무것도 하지 않는다.
    void Sync(RenderCommands& commands, const Settings& settings, uint64_t frame, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax,
        const std::function<void()>& flush);
    // 프록시를 모두 파괴하고 메시를 내린다 (씬을 내릴 때, 종료 전).
    void Release(RenderCommands& commands);
    uint32_t Count() const { return static_cast<uint32_t>(m_proxyIds.size()); }

private:
    bool Load(RenderCommands& commands, const Settings& settings, const std::function<void()>& flush);

    bool m_failed = false;
    std::shared_ptr<const Asset::Scene> m_scene;
    Anim::Skeleton m_skeleton;
    std::vector<Anim::Clip> m_clips;
    int32_t m_clip = -1; // -1: 바인드 포즈
    SkinnedMeshLoadResult m_mesh;
    std::vector<SceneObject> m_objects;
    std::vector<ProxyId> m_proxyIds;
    std::vector<Math::Transform> m_local;
    std::vector<Math::Mat4> m_world;
    std::vector<Math::Mat4> m_palettes; // 프록시마다 관절 수
};
