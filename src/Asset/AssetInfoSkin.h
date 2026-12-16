#pragma once

// myengine_asset_info의 스킨·애니메이션 요약과 CPU 포즈 샘플링·스키닝 측정 (M10-1, 결정 0069).

#include "Asset/SceneData.h"

#include <filesystem>

namespace AssetInfo
{
    // 스킨, 스킨 정점 영향, 애니메이션 클립, 휴지 포즈와 바인드 포즈의 차이를 출력한다. 스킨도 애니메이션도 없으면 아무것도 하지 않는다.
    void PrintSkinSummary(const Asset::Scene& scene);

    // 첫 스킨과 그 스킨을 쓰는 메시로 모든 클립을 클립마다 samplesPerClip개 시각에서 재생하며
    // 포즈 샘플링, 관절 world + 팔레트, 스키닝 시간(QPC)을 재고 오차 비교(slerp/nlerp, 노멀 변환, 가중치 양자화)를 출력한다.
    // passes번 돌고 첫 번은 워밍업으로 버린다. csv가 비어 있지 않으면 프레임별 시간을 쓴다.
    // affinity가 0이 아니면 측정 스레드를 그 논리 프로세서 마스크에 고정한다. 환경 A(i5-14600K)는 P 코어가 논리 0~11,
    // E 코어가 12~19이고, 고정하지 않은 콘솔 실행은 E 코어에 놓여 스키닝이 약 1.5배 느리게 나왔다 (결정 0069).
    bool RunSkinBench(const Asset::Scene& scene, int samplesPerClip, int passes, const std::filesystem::path& csv,
                      unsigned long long affinity);

    // 클립마다 루트 관절 이동 범위, run 클립의 보폭(idle과 섞은 가중치별), 블렌드 회전 slerp/nlerp 차이와 비용 (M10-4, 결정 0078).
    // csv가 비어 있지 않으면 접지 판정 높이 2 cm의 발·루트 궤적을 쓴다. AssetInfoAnim.cpp.
    bool RunAnimStats(const Asset::Scene& scene, const std::filesystem::path& csv);
}
