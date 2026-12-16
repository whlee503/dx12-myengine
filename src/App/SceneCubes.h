#pragma once

#include "Math/Vector.h"
#include "Renderer/RenderCommands.h"
#include "Renderer/SceneView.h"

#include <cstdint>
#include <vector>

// 씬 위에 띄우는 동적 큐브 프록시 (M9-1, --scene-cubes N, 결정 0050, 0051). 디퍼드 경로가 씬 프록시와 동적 프록시를 한 패스에
// 그리는 것, 오브젝트 모션 벡터, 그 추가 비용을 확인한다. M9-2 이후의 게임 오브젝트(캐릭터, 박스)도 같은 큐브 프록시를 쓴다.
//
// - 큐브 N개를 씬 AABB의 바닥 가운데 격자에 놓고, 각자 자기 자리를 중심으로 수평 원(반지름 kOrbitRadius)을 돌며 Y축으로 돈다.
// - 움직임은 프레임 번호로 정한다 (카메라 경로와 같은 이유, 결정 0039): 렌더 스레드 켬/끔, 다시 실행이 같은 화면이다.
// - cutFrames가 0이 아니면 그 간격마다 시작 자세로 순간이동하고 그 갱신을 cut으로 보낸다 (오브젝트 모션 0, 재시작 확인용).
// - flow가 0이 아니면 원 대신 +x 쪽으로 계속 흘러간다 (M9-5, --scene-cubes-flow, 결정 0066). 큐브마다 속도가 달라(평균 flow m/프레임의
//   0.25~1.75배) 격자가 x로 늘어난다. 처음 빌드한 TLAS의 BVH가 점점 맞지 않게 되는 장면이다 (refit 누적 저하 측정).
class SceneCubes
{
public:
    struct Settings
    {
        uint32_t count = 0;        // --scene-cubes N
        uint32_t periodFrames = 120; // 한 바퀴 프레임 수 (--scene-cubes-frames)
        uint32_t cutFrames = 0;    // --scene-cubes-cut N
        float flow = 0.0f;         // --scene-cubes-flow V (m/프레임, 0이면 원 운동)
    };
    // 큐브 index의 흐름 속도 배율 (0.25~1.75, 평균 약 1). 황금비 수열이라 이웃 큐브끼리 속도가 크게 다르다.
    static float FlowSpeedScale(uint32_t index);

    // 프록시를 settings.count개로 맞추고(생성, 파괴) 프레임 frame의 트랜스폼을 보낸다. 씬을 그리는 프레임마다 부른다.
    void Sync(RenderCommands& commands, const Settings& settings, uint64_t frame, const Math::Vec3& boundsMin, const Math::Vec3& boundsMax);
    // 프록시를 모두 파괴한다 (씬을 내릴 때, 종료 전).
    void Release(RenderCommands& commands);
    uint32_t Count() const { return static_cast<uint32_t>(m_proxyIds.size()); }

private:
    std::vector<SceneObject> m_objects;
    std::vector<ProxyId> m_proxyIds;
};
