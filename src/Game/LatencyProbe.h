#pragma once

#include "Game/GameWorld.h"
#include "Renderer/FrameTiming.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

// 입력 → 표시 지연 측정 (M9-2, --auto-input probe). 결정 0010의 방법(입력 샘플링 → 그 프레임의 GPU "Frame" 끝)에
// 시뮬레이션 쪽 구간을 앞에 붙인다: 키 메시지를 보낸 시각 → 그 입력이 화면 자세를 처음 바꾼 프레임의 GPU 끝 (그리고 표시).
//
// 탭 하나의 구간
//   event       자동 입력 스레드가 WM_KEYDOWN을 보내기 직전 QPC (실제 키 이벤트 자리. 프레임 위상에 고르게 퍼진다)
//   key sample  그 키를 처음 본 입력 샘플링 (event → key sample: 메시지가 다음 샘플링까지 기다린 시간)
//   response    렌더 자세(플레이어 위치)가 탭 전 자세와 처음 달라진 프레임. 고정 스텝이면 그 입력을 쓴 첫 스텝이 돈 프레임이다
//               (key sample → response sample: 스텝을 기다린 시간. 가변 스텝이면 0)
//   GPU done    response 프레임의 GPU Frame 구간 끝 (response sample → GPU done이 결정 0010의 "input → GPU done")
//   display     DXGI 프레임 통계로 맞춘 표시 시각 (보조, 맞춘 탭만)
namespace Game
{
    class LatencyProbe
    {
    public:
        // 입력 샘플링 뒤. tapSeen이면 이 샘플링에서 탭 키를 처음 봤다. restPose는 앞 프레임의 렌더 자세.
        void OnSample(bool tapSeen, int64_t eventQpc, int64_t sampleQpc, uint64_t frameIndex, const BodyPose& restPose);
        // 렌더 자세를 정한 뒤 (이 프레임을 넘기기 전).
        void OnPose(const BodyPose& pose, uint64_t frameIndex, int64_t sampleQpc);
        void OnCompletedFrames(const std::vector<FrameTiming>& frames);
        void OnDisplaySamples(const std::vector<DisplaySample>& samples);

        // 결과를 로그로 남기고 csvPath가 있으면 탭마다 한 줄 쓴다.
        void Finish(const std::filesystem::path& csvPath) const;

    private:
        struct Tap
        {
            int64_t eventQpc = 0;
            int64_t keySampleQpc = 0;
            uint64_t keyFrame = 0;
            uint64_t responseFrame = 0;
            int64_t responseSampleQpc = 0;
            int64_t gpuDoneQpc = 0;
            uint64_t presentId = 0;
            int64_t displayQpc = 0;
            bool responded = false;
        };

        std::vector<Tap> m_taps;
        std::optional<size_t> m_waiting;
        BodyPose m_restPose;
        uint64_t m_lostTaps = 0;
    };
}
