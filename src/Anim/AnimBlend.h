#pragma once

// 포즈 블렌딩과 이동 클립의 보폭 측정 (M10-4, 결정 0078).
// 근거: docs/decisions/0078-anim-blend-and-stride.md
//
// - 블렌딩은 관절마다 부모 기준 TRS(Skeleton.h의 포즈)끼리 섞는다: 이동·스케일은 선형, 회전은 짧은 경로 nlerp(기본) 또는 slerp.
//   계층 합성은 섞은 뒤 ComputeJointWorlds가 Mat4로 한다 (0069와 같은 이유).
// - 보폭 측정은 제자리(in-place) 이동 클립에서 발 관절이 땅에 닿은 동안 뒤로 미끄러지는 속도를 잰다. 그 속도가 클립을
//   1배로 재생할 때 발이 미끄러지지 않는 이동 속도다.

#include "Anim/Skeleton.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace Anim
{
    // out[j] = a[j] ↔ b[j]를 weight(0 = a, 1 = b)로 섞는다. out은 a나 b와 같은 배열이어도 된다.
    void BlendPoses(std::span<const Math::Transform> a, std::span<const Math::Transform> b, float weight, std::span<Math::Transform> out,
                    RotationLerp rotation = RotationLerp::Nlerp);

    // 짧은 경로 nlerp (dot < 0이면 b를 뒤집고 선형 보간 뒤 정규화).
    Math::Quat NlerpShortest(const Math::Quat& a, const Math::Quat& b, float t);

    struct StrideSample
    {
        float time = 0.0f;     // 클립 시간 (초)
        float footY[2] = {};   // 발 관절 높이 (스켈레톤 공간, m)
        float footZ[2] = {};   // 발 관절 앞뒤 위치 (모델 앞 = +z)
        float rootX = 0.0f;    // 루트 관절의 수평 위치
        float rootZ = 0.0f;
    };

    struct StrideInfo
    {
        float cycleSeconds = 0.0f;   // 클립 길이 (한 주기 = 두 걸음)
        float speed = 0.0f;          // 접지 중 발이 뒤로 가는 평균 속도의 크기 (m/s): 1배 재생에서 미끄러지지 않는 이동 속도
        float strideLength = 0.0f;   // speed × cycleSeconds (한 주기에 몸이 가는 거리, m)
        float contactFraction = 0.0f; // 한 발이 접지로 판정된 시간의 비율 (두 발 평균)
        float slipRms = 0.0f;        // 이동 속도 = speed로 재생할 때 접지 중 발의 수평 속도 RMS (m/s, 접지 중 속도가 고르지 않은 만큼)
        float rootDrift = 0.0f;      // 루트 관절의 첫 키 ↔ 마지막 키 수평 거리 (m). 0에 가까우면 제자리 클립
        float forwardSign = 1.0f;    // 모델의 앞: +1이면 +z, -1이면 -z (Mannequiny는 엔진 좌표에서 -z, 로더의 Z 반전)
    };

    struct StrideSettings
    {
        uint32_t footJoints[2] = {};  // 발 관절 (Mannequiny는 ball.l, ball.r: 달리기는 앞꿈치로 딛는다)
        float blendWeight = 1.0f;     // blendPose가 있을 때 clip 쪽 가중치 (1 = clip만)
        uint32_t samples = 240;       // 한 주기 표본 수
        float contactHeight = 0.02f;  // 발 높이 최소값에서 이만큼 안이면 접지
    };

    // clip을 [startTime, endTime) 한 주기 samples개 시각에서 샘플링해 보폭을 잰다. blendPose가 비어 있지 않으면
    // 시각마다 BlendPoses(blendPose, clip 포즈, settings.blendWeight)로 섞은 포즈를 잰다. samplesOut이 비어 있지 않으면 표본을 쓴다.
    StrideInfo MeasureStride(const Skeleton& skeleton, const Clip& clip, const StrideSettings& settings,
                             std::span<const Math::Transform> blendPose = {}, std::span<StrideSample> samplesOut = {});

    // 이름으로 관절 번호를 찾는다. 없으면 -1.
    int32_t FindJoint(const Skeleton& skeleton, std::string_view name);
}
