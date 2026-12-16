#pragma once

#include <filesystem>

// 시간 처리 선택지의 오프라인 비교 (myengine_game --loop-bench DIR, M9-2, 결정 0053, 0054).
// 창과 GPU 없이 GameLoop, FixedStepClock, TickInputBuilder, StepWorld를 합성한 프레임 시간으로 돌린다. 프레임 시간을 정확히 고를 수
// 있어 실제 실행으로는 만들기 어려운 조건(30 fps, 히치, 스텝 비용 > 스텝 길이)을 잰다. 결과는 DIR의 CSV와 로그 요약이다.
//
//   tick-cost      StepWorld, HashWorld, BlendBody 한 번의 CPU 시간 (release에서 의미가 있다)
//   max-steps      한 프레임 최대 스텝 수별: 렌더 비용·스텝 비용·히치 시나리오의 최대 프레임 시간, 시뮬레이션/벽시계 비율, 버린 스텝
//   render-blend   보간·외삽·지금 스텝: 화면 위치와 실제 궤적의 차이, 등속 구간의 화면 속도 흔들림(judder), 방향 전환의 지나침
//   mouse-split    마우스 이동을 스텝에 나누는 방식별 스텝당 회전의 흔들림 (프레임 레이트별)
//   tap-sampling   짧은 탭이 스텝에 남는 비율 (걸쇠, 샘플링 순간만)
//   determinism    같은 스텝 입력을 서로 다른 프레임 시간 패턴으로 재생한 최종 해시 (고정 스텝은 같고, 가변 스텝은 다르다)
namespace Game
{
    bool RunGameLoopBench(const std::filesystem::path& dir);
}
