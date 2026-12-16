#pragma once

#include "Math/Transform.h"
#include "Renderer/RenderCommands.h"
#include "Renderer/SceneView.h"

#include <cstdint>
#include <vector>

// 게임 쪽이 씬 프록시를 갱신하는 방식 (결정 0022). --proxy-update로 고른다.
enum class ProxyUpdateMode : uint8_t
{
    // 바뀐 오브젝트만 보낸다 (기본). 회전하는 큐브는 프레임마다 전부, 움직이지 않는 것(Sponza 노드, --static-objects)은 0개.
    Dirty,
    // 바뀌었는지와 상관없이 프레임마다 모든 오브젝트를 보낸다 (비교용).
    Snapshot,
};
const char* ProxyUpdateModeName(ProxyUpdateMode mode);

// M1의 고정 씬: 카메라 하나와 회전하는 큐브 N개. 렌더 데이터의 원본(트랜스폼, 색)을 App이 갖고,
// 큐브마다 씬 프록시(ProxyMesh::Cube) 하나를 명령으로 만들고 갱신하고 파괴한다 (M3-1, 결정 0022).
//
// 오브젝트 수와 그리기 방식은 GPU/CPU 부하를 바꾸는 손잡이다. 실행 인자는 App/LoadSettings.h (결정 0012).
// - SetObjectCount(N): 큐브를 화면 안 격자에 N개 배치한다. 화면에서 차지하는 넓이는 N과 상관없이 거의 같으므로
//   N을 늘리면 정점 처리와 draw 수(DrawPerObject)가 늘어난다. 픽셀 부하(overdraw)를 키우려면 배치를 바꿔야 한다.
// - SetDrawMode: Instanced(draw 1번) 또는 DrawPerObject(draw N번).
class DemoScene
{
public:
    DemoScene();

    void SetObjectCount(uint32_t count);
    void SetDrawMode(MeshDrawMode mode) { m_drawMode = mode; }
    void SetPixelShaderIterations(uint32_t iterations) { m_pixelShaderIterations = iterations; }
    uint32_t ObjectCount() const { return static_cast<uint32_t>(m_objects.size()); }

    // 모든 오브젝트를 강조 색으로 바꾼다. 키 입력 하나가 바로 그 프레임 화면에 보이는지 확인하는 용도다 (결정 0010).
    void SetHighlight(bool highlight)
    {
        m_stale = m_stale || highlight != m_highlight;
        m_highlight = highlight;
    }
    bool Highlight() const { return m_highlight; }

    // false면 큐브가 돌지 않는다 (시간 0의 자세로 고정). 바뀐 것만 보내기와 전부 보내기의 비교용 (--static-objects).
    void SetAnimate(bool animate) { m_animate = animate; }

    // 시간(초)과 화면 비율로 카메라와 오브젝트 트랜스폼을 갱신한다. 오브젝트가 바뀌면 다음 SyncProxies가 보낸다.
    void Update(double timeSeconds, float aspect);

    // 프록시를 오브젝트 수에 맞추고(생성, 파괴) 바뀐 트랜스폼을 보낸다. Update 뒤, 프레임 명령 앞에서 부른다.
    void SyncProxies(RenderCommands& commands, ProxyUpdateMode mode);
    // 프록시를 모두 파괴한다 (종료 전).
    void ReleaseProxies(RenderCommands& commands);

    // Update의 결과 (카메라, 그리기 설정). 오브젝트는 프록시로 따로 간다.
    SceneView View() const;

private:
    struct Placement
    {
        Math::Vec3 position;
        float scale = 1.0f;
        float phase = 0.0f;
        Math::Vec4 color;
    };

    std::vector<Placement> m_placements;
    std::vector<SceneObject> m_objects;
    // m_objects[i]의 프록시. SyncProxies가 m_objects 크기에 맞춘다.
    std::vector<ProxyId> m_proxyIds;
    bool m_animate = true;
    // 트랜스폼이나 색을 다시 계산해야 한다 (오브젝트 수, 강조 색이 바뀜).
    bool m_stale = true;
    // m_objects가 마지막 SyncProxies 뒤에 바뀌었다.
    bool m_dirty = true;
    MeshDrawMode m_drawMode = MeshDrawMode::Instanced;
    uint32_t m_pixelShaderIterations = 0;
    bool m_highlight = false;
    Math::Mat4 m_viewProjection;
    float m_time = 0.0f;
};
