#include "Game/LatencyProbe.h"

#include "Core/Clock.h"
#include "Core/Log.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <string>
#include <unordered_map>

namespace
{
    struct Summary
    {
        size_t count = 0;
        double median = 0.0;
        double p95 = 0.0;
        double mean = 0.0;
    };

    // 측정 규칙과 같은 정의: 중앙값(짝수면 가운데 둘의 평균), p95는 nearest-rank.
    Summary Summarize(std::vector<double> values)
    {
        Summary s;
        s.count = values.size();
        if (values.empty())
        {
            return s;
        }
        std::sort(values.begin(), values.end());
        const size_t n = values.size();
        s.median = n % 2 == 1 ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
        s.p95 = values[static_cast<size_t>(std::ceil(0.95 * static_cast<double>(n))) - 1];
        double sum = 0.0;
        for (const double v : values)
        {
            sum += v;
        }
        s.mean = sum / static_cast<double>(n);
        return s;
    }
}

void Game::LatencyProbe::OnSample(bool tapSeen, int64_t eventQpc, int64_t sampleQpc, uint64_t frameIndex, const BodyPose& restPose)
{
    if (!tapSeen)
    {
        return;
    }
    if (m_waiting)
    {
        // 앞 탭의 반응을 보기 전에 다음 탭이 왔다 (반응이 없었다).
        ++m_lostTaps;
    }
    Tap tap;
    tap.eventQpc = eventQpc;
    tap.keySampleQpc = sampleQpc;
    tap.keyFrame = frameIndex;
    m_taps.push_back(tap);
    m_waiting = m_taps.size() - 1;
    m_restPose = restPose;
}

void Game::LatencyProbe::OnPose(const BodyPose& pose, uint64_t frameIndex, int64_t sampleQpc)
{
    const Math::Vec3& a = pose.position;
    const Math::Vec3& b = m_restPose.position;
    if (!m_waiting || (a.x == b.x && a.y == b.y && a.z == b.z))
    {
        return;
    }
    Tap& tap = m_taps[*m_waiting];
    tap.responded = true;
    tap.responseFrame = frameIndex;
    tap.responseSampleQpc = sampleQpc;
    m_waiting.reset();
}

void Game::LatencyProbe::OnCompletedFrames(const std::vector<FrameTiming>& frames)
{
    for (const FrameTiming& timing : frames)
    {
        if (!timing.HasGpu())
        {
            continue;
        }
        for (auto it = m_taps.rbegin(); it != m_taps.rend(); ++it)
        {
            if (it->responded && it->responseFrame == timing.frameIndex)
            {
                it->gpuDoneQpc = timing.GpuFrame().qpcEnd;
                it->presentId = timing.presentId;
                break;
            }
            if (it->responded && it->responseFrame < timing.frameIndex)
            {
                break;
            }
        }
    }
}

void Game::LatencyProbe::OnDisplaySamples(const std::vector<DisplaySample>& samples)
{
    for (const DisplaySample& sample : samples)
    {
        for (Tap& tap : m_taps)
        {
            if (tap.presentId != 0 && tap.presentId == sample.presentId)
            {
                tap.displayQpc = sample.displayQpc;
            }
        }
    }
}

void Game::LatencyProbe::Finish(const std::filesystem::path& csvPath) const
{
    std::vector<double> eventToGpu;
    std::vector<double> eventToSample;
    std::vector<double> stepWait;
    std::vector<double> sampleToGpu;
    std::vector<double> eventToDisplay;
    std::vector<double> framesWaited;
    size_t responded = 0;
    for (const Tap& tap : m_taps)
    {
        if (!tap.responded || tap.gpuDoneQpc == 0)
        {
            continue;
        }
        ++responded;
        eventToGpu.push_back(Clock::ToMilliseconds(tap.gpuDoneQpc - tap.eventQpc));
        eventToSample.push_back(Clock::ToMilliseconds(tap.keySampleQpc - tap.eventQpc));
        stepWait.push_back(Clock::ToMilliseconds(tap.responseSampleQpc - tap.keySampleQpc));
        sampleToGpu.push_back(Clock::ToMilliseconds(tap.gpuDoneQpc - tap.responseSampleQpc));
        framesWaited.push_back(static_cast<double>(tap.responseFrame - tap.keyFrame));
        if (tap.displayQpc != 0)
        {
            eventToDisplay.push_back(Clock::ToMilliseconds(tap.displayQpc - tap.eventQpc));
        }
    }
    const Summary total = Summarize(eventToGpu);
    const Summary toSample = Summarize(eventToSample);
    const Summary wait = Summarize(stepWait);
    const Summary pipeline = Summarize(sampleToGpu);
    const Summary display = Summarize(eventToDisplay);
    const Summary frames = Summarize(framesWaited);
    Log::Info("Latency probe: {} taps, {} measured, {} without response; key event -> GPU done median {:.3f} ms p95 {:.3f} mean {:.3f}; "
        "key event -> input sample median {:.3f} mean {:.3f}; input sample -> first step frame median {:.3f} mean {:.3f} p95 {:.3f} "
        "(frames waited mean {:.2f}); first step frame input sample -> GPU done median {:.3f} p95 {:.3f}; "
        "key event -> display median {:.3f} p95 {:.3f} ({} matched)",
        m_taps.size(), responded, m_lostTaps + (m_waiting ? 1 : 0), total.median, total.p95, total.mean, toSample.median, toSample.mean,
        wait.median, wait.mean, wait.p95, frames.mean, pipeline.median, pipeline.p95, display.median, display.p95, display.count);

    if (csvPath.empty())
    {
        return;
    }
    std::ofstream csv(csvPath, std::ios::trunc);
    if (!csv)
    {
        Log::Warning("Latency probe: cannot write {}", csvPath.string());
        return;
    }
    csv << "tap,key_frame,response_frame,event_to_sample_ms,sample_to_response_sample_ms,response_sample_to_gpu_done_ms,event_to_gpu_done_ms,event_to_display_ms\n";
    for (size_t i = 0; i < m_taps.size(); ++i)
    {
        const Tap& tap = m_taps[i];
        if (!tap.responded || tap.gpuDoneQpc == 0)
        {
            continue;
        }
        csv << std::format("{},{},{},{:.4f},{:.4f},{:.4f},{:.4f},{}\n", i, tap.keyFrame, tap.responseFrame,
            Clock::ToMilliseconds(tap.keySampleQpc - tap.eventQpc), Clock::ToMilliseconds(tap.responseSampleQpc - tap.keySampleQpc),
            Clock::ToMilliseconds(tap.gpuDoneQpc - tap.responseSampleQpc), Clock::ToMilliseconds(tap.gpuDoneQpc - tap.eventQpc),
            tap.displayQpc != 0 ? std::format("{:.4f}", Clock::ToMilliseconds(tap.displayQpc - tap.eventQpc)) : std::string());
    }
}
