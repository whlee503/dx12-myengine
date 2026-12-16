#pragma once

#include <filesystem>

// 캐릭터 애니메이션 오프라인 측정 (M10-4, 결정 0078): myengine_game --anim-bench DIR. 창과 GPU 없이 Mannequiny 에셋만 읽는다.
// - 발 미끄러짐: 일정한 속도(4, 8 m/s)로 곧게 가는 몸에 상태 머신과 포즈를 돌리고, 땅에 닿은 발 관절(ball.l/r)의 world 수평 속도를 잰다.
//   방식: 거리로 위상(채택), 클립 1배 재생, 걷기를 idle·run 반반 섞기.
// - 포즈 비용: 상태별 CharacterAnimator::Evaluate 시간.
// CSV: anim-foot-slip.csv, anim-evaluate.csv.
namespace Game
{
    bool RunAnimBench(const std::filesystem::path& dir);
}
