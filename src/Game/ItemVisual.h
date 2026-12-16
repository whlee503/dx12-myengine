#pragma once

#include <cstdint>

// 아이템의 렌더 쪽 모양 (M11-3, 결정 0086): 돌고 떠오른다. 판정 상자(ItemBounds)와 시뮬레이션 상태·해시는 그대로이고
// 그리는 world만 바꾼다. 시각은 벽시계가 아니라 렌더 쪽에서 보간한 시뮬레이션 시각(스텝 + 보간 비율)이라, 같은 기록을
// 재생하면 같은 틱·같은 보간 비율에서 같은 자세가 나온다 (결정 0077이 포즈를 렌더 쪽 보간 상태로 만든 것과 같은 방식).
namespace Game
{
    struct ItemVisualPose
    {
        // 판정 상자 중심에서 위로 (m). 늘 0보다 크다: 아래 받침(화분, 팔각 받침, 바닥)으로 파고들지 않는다.
        float lift = 0.0f;
        // 판정과 상관없는 표시 yaw (rad).
        float yaw = 0.0f;
    };

    struct ItemVisualSettings
    {
        // 한 바퀴 시간 (s). 0이면 돌지 않는다.
        float spinPeriodSeconds = 3.0f;
        // 떠오름: 기본 높이 + 진폭 × sin. 0이면 떠오르지 않는다 (기본 높이도 0).
        float hoverBase = 0.08f;
        float bobAmplitude = 0.05f;
        float bobPeriodSeconds = 2.0f;
        // 아이템마다 위상을 이만큼(rad) 밀어 한꺼번에 오르내리지 않게 한다.
        float phasePerItem = 0.9f;
    };

    // 렌더 쪽 시뮬레이션 시각 (s): 앞 상태의 tick과 지금 상태의 tick 사이를 alpha로 보간한 스텝 수 × 스텝 길이.
    double RenderSimSeconds(uint64_t previousTick, uint64_t currentTick, double alpha, double stepSeconds);

    // index번 아이템의 표시 자세. 같은 시각·번호면 늘 같은 값이다. 큰 시각에서도 float 정밀도를 잃지 않게 주기로 먼저 나눈다.
    ItemVisualPose EvaluateItemVisual(const ItemVisualSettings& settings, double simSeconds, uint32_t index);
}
