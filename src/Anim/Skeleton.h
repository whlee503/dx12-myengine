#pragma once

// CPU 스켈레탈 애니메이션 기준 구현 (M10-1): 관절 계층, 클립, 포즈 샘플링, 관절 행렬 팔레트.
// 로더 출력(Asset::Scene의 skins, animations, nodes)을 받아 런타임에서 쓰기 쉬운 모양으로 옮긴다.
// 스키닝은 Anim/Skinning.h. 근거: docs/decisions/0069-cpu-pose-sampling-and-skinning.md
//
// 규약 (결정 0005와 같음)
// - 행 벡터. 관절 world = local * parentOffset * parentWorld. 팔레트 = inverseBind * world.
// - 관절 인덱스는 Asset::Skin::joints 순서다. SkinVertex::joints와 팔레트가 같은 인덱스를 쓴다.
// - 포즈는 관절마다 부모 기준 TRS(Math::Transform)다. 블렌딩(M10-4)은 이 TRS 배열끼리 섞는다.
//   계층 합성은 Mat4로 한다. 비균등 스케일(Mannequiny의 뼈 늘이기, 최대 1.33배) 뒤의 회전은 전단을 만들어
//   Transform * Transform이 정확하지 않다 (Transform.h).

#include "Asset/SceneData.h"
#include "Math/Matrix.h"
#include "Math/Transform.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Anim
{
    struct Skeleton
    {
        std::vector<std::string> names;
        std::vector<uint32_t> nodes;            // Asset::Scene::nodes 인덱스
        std::vector<int32_t> parents;           // 가장 가까운 관절 조상의 관절 인덱스. 없으면 -1
        // 관절과 그 parents 사이(또는 parents가 -1이면 루트까지)에 있는 관절 아닌 노드들의 local 곱 (휴지 상태).
        // 그 노드들을 움직이는 채널은 쓰지 않는다. Mannequiny는 pelvis 위의 "root" 하나(단위 행렬)다.
        std::vector<Math::Mat4> parentOffset;
        std::vector<uint32_t> evalOrder;        // 부모 관절이 자식보다 먼저 오는 순서
        std::vector<Math::Transform> restLocal; // Asset::Node::rest. 채널이 없는 성분의 값
        std::vector<Math::Mat4> inverseBind;

        size_t JointCount() const { return nodes.size(); }
    };

    // scene.skins[skin]의 관절 계층을 만든다. 실패(관절 노드 인덱스 오류)면 false.
    bool BuildSkeleton(const Asset::Scene& scene, uint32_t skin, Skeleton& out, std::string& error);

    // 관절 하나의 T, R, S 중 하나를 움직이는 키 목록. 값은 엔진 좌표 (로더가 바꿔 둠).
    struct Track
    {
        uint32_t joint = 0;
        Asset::AnimationPath path = Asset::AnimationPath::Translation;
        Asset::AnimationInterpolation interpolation = Asset::AnimationInterpolation::Linear;
        std::vector<float> times;  // 초, 엄격히 증가
        std::vector<float> values; // 키마다 3개(T, S) 또는 4개(R: x y z w)
    };

    struct Clip
    {
        std::string name;
        std::vector<Track> tracks;
        float startTime = 0.0f; // glTF 키 시간 그대로 (Mannequiny는 1/30초에서 시작한다)
        float endTime = 0.0f;
        uint32_t ignoredChannels = 0; // 관절이 아닌 노드를 움직여서 쓰지 않은 채널

        float Duration() const { return endTime - startTime; }
    };

    Clip BuildClip(const Asset::Scene& scene, const Asset::Animation& animation, const Skeleton& skeleton);

    // 회전 키 사이 보간. glTF 규격은 Slerp다. Nlerp는 비용·오차 비교용이다 (측정: 0069).
    enum class RotationLerp : uint8_t
    {
        Slerp,
        Nlerp,
    };

    // 클립 시간 time(초, glTF 키 시간 기준)의 포즈를 local(관절 수만큼)에 쓴다.
    // 채널이 없는 성분은 restLocal이다. 첫 키 앞은 첫 키 값, 마지막 키 뒤는 마지막 키 값이다 (glTF 규격).
    void SampleClip(const Skeleton& skeleton, const Clip& clip, float time, std::span<Math::Transform> local,
                    RotationLerp rotation = RotationLerp::Slerp);

    // 반복 재생: 0부터 흐르는 재생 시간을 클립 시간 [startTime, endTime)로 접는다. 길이가 0이면 startTime.
    // 마지막 키와 첫 키가 같은 루프 클립(Mannequiny idle, run)은 이음매 없이 이어진다.
    float LoopClipTime(const Clip& clip, double playTime);

    // 관절 world (스켈레톤 공간 = glTF 씬 공간, 엔진 좌표). 스킨드 메시 노드의 world는 쓰지 않는다 (glTF 규격).
    void ComputeJointWorlds(const Skeleton& skeleton, std::span<const Math::Transform> local, std::span<Math::Mat4> world);

    // 팔레트[j] = inverseBind[j] * world[j]. 바인드 포즈에서 단위 행렬이다.
    void ComputeSkinPalette(const Skeleton& skeleton, std::span<const Math::Mat4> world, std::span<Math::Mat4> palette);

    // inverseBind로 바인드 포즈 local을 만든다 (bindWorld = inverseBind^-1). 테스트와 바인드 포즈 확인용이다.
    // Mannequiny는 노드의 휴지 TRS가 바인드 포즈가 아니다 (휴지 world * inverseBind가 단위 행렬과 최대 3.2 다르다).
    void BindPoseLocal(const Skeleton& skeleton, std::span<Math::Transform> local);
}
