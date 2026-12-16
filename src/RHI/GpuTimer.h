#pragma once

#include "RHI/RHICommon.h"

#include <array>
#include <cstdint>

namespace RHI
{
    // GPU timestamp query로 이름 붙은 구간(begin/end)의 GPU 시간을 잰다.
    //
    // 프레임 슬롯마다 query 구간과 readback 영역을 따로 둔다. 슬롯의 결과는 그 슬롯의 GPU 작업이 끝난 뒤
    // (Renderer::BeginFrame의 슬롯 펜스 대기 뒤) Collect로 읽는다. 그래서 값은 fif 프레임 늦게 나온다.
    //
    // 한 프레임 안에 구간을 kMaxScopes개까지 둘 수 있다. "Frame"(리스트 전체) 하나와 render graph 패스마다 하나다 (M4-2, M5-2).
    // 넘친 구간은 기록하지 않고 세기만 한다 (FrameResult::droppedScopes, 실행에서 처음 넘친 때 경고 한 번). 근거: 결정 0035.
    // GPU 시각은 GetClockCalibration으로 QPC(Core/Clock.h)와 같은 축으로 바꿔 준다.
    // 구조의 근거: docs/decisions/0006-gpu-timing-and-frame-measurement.md
    class GpuTimer
    {
    public:
        static constexpr uint32_t kMaxSlots = 3;
        // M5가 끝나면 패스가 15개 안팎이다 (G-buffer, 섀도우 캐스케이드, 라이팅, 모션 벡터, TAA, 톤매핑, UI, Capture).
        // M6~M8의 패스까지 넉넉하게 64. query는 슬롯 3개 × 64 × 2 = 384개, readback 3 KiB다 (결정 0035).
        static constexpr uint32_t kMaxScopes = 64;
        static constexpr uint32_t kInvalidScope = UINT32_MAX;

        struct Scope
        {
            // 문자열 리터럴처럼 수명이 프로그램과 같은 이름만 넘긴다. 복사하지 않는다.
            const char* name = nullptr;
            uint64_t gpuBegin = 0;
            uint64_t gpuEnd = 0;
            // GPU 시각을 QPC로 바꾼 값.
            int64_t qpcBegin = 0;
            int64_t qpcEnd = 0;
            // GPU tick 차이를 GetTimestampFrequency로 바꾼 값. QPC 차이(100ns 단위)보다 정밀하다.
            double milliseconds = 0.0;
        };

        struct FrameResult
        {
            uint64_t frameIndex = 0;
            uint32_t scopeCount = 0;
            // kMaxScopes를 넘어 기록하지 못한 구간 수.
            uint32_t droppedScopes = 0;
            std::array<Scope, kMaxScopes> scopes{};
        };

        // GetClockCalibration은 kCalibrationIntervalMs마다 한 번 부른다 (결과를 읽을 때 확인).
        // 근거: 호출 비용 약 3~7us(release), GPU 시계와 QPC의 속도 차이 약 10ppm. 100ms면 속도 차이로 쌓이는 오차는 약 1us다.
        // 보정 쌍 자체가 가끔 수 us 흔들린다 (vsync 켬에서 최대 12us 관측). 결정 0006의 근거 표.
        static constexpr uint32_t kCalibrationIntervalMs = 100;
        // 호출 비용이 이 값을 넘은 보정 쌍은 버리고 다시 부른다. 최대 kCalibrationAttempts번 부르고 가장 싼 쌍을 쓴다.
        // 근거: 평소 비용 3~7us, 85us 걸린 호출의 환산 오차가 81us였다 (결정 0010).
        static constexpr int64_t kCalibrationCostLimitUs = 15;
        static constexpr uint32_t kCalibrationAttempts = 4;

        // GetClockCalibration 호출 비용과 환산 오차 통계. QPC tick.
        struct CalibrationStats
        {
            uint64_t calls = 0;
            // 비용이 한도를 넘어 다시 부른 횟수.
            uint64_t retries = 0;
            int64_t costTicksSum = 0;
            int64_t costTicksMax = 0;
            // 다시 보정할 때, 직전 보정값으로 환산한 QPC - 새로 얻은 QPC. 보정 사이에 쌓이는 환산 오차다.
            int64_t stepErrorTicksMaxAbs = 0;
            // 마지막 보정 시점에서, 첫 보정값으로 환산한 QPC - 실제 QPC. 두 시계의 속도 차이를 보여 준다.
            int64_t driftTicks = 0;
            // 첫 보정부터 마지막 보정까지 지난 QPC tick.
            int64_t elapsedTicks = 0;
        };

        GpuTimer() = default;
        GpuTimer(const GpuTimer&) = delete;
        GpuTimer& operator=(const GpuTimer&) = delete;
        ~GpuTimer();

        bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue);

        // 슬롯에 프레임 기록을 시작한다. 슬롯의 이전 결과는 먼저 Collect로 읽어 두어야 한다 (안 읽었으면 경고 후 버린다).
        void BeginFrame(uint32_t slot, uint64_t frameIndex);

        // 구간 시작 timestamp를 기록하고 구간 번호를 돌려준다. 구간이 다 찼으면 kInvalidScope (EndScope에 그대로 넘겨도 된다).
        uint32_t BeginScope(ID3D12GraphicsCommandList* list, const char* name);
        void EndScope(ID3D12GraphicsCommandList* list, uint32_t scope);

        // 이번 프레임의 query를 readback 버퍼로 resolve한다. 커맨드 리스트를 닫기 직전에 부른다.
        void EndFrame(ID3D12GraphicsCommandList* list);

        // 슬롯의 결과를 읽는다. 그 슬롯의 GPU 작업이 끝나 있어야 한다. 읽을 결과가 없으면 false.
        bool Collect(uint32_t slot, FrameResult& out);

        bool HasPending(uint32_t slot) const { return m_slots[slot].pending; }
        uint64_t PendingFrameIndex(uint32_t slot) const { return m_slots[slot].frameIndex; }

        double TicksToMilliseconds(uint64_t ticks) const;
        uint64_t Frequency() const { return m_frequency; }
        // 실행 동안 넘쳐서 기록하지 못한 구간의 합.
        uint64_t DroppedScopesTotal() const { return m_droppedTotal; }
        const CalibrationStats& Calibration() const { return m_calibrationStats; }

    private:
        static constexpr uint32_t kQueriesPerSlot = kMaxScopes * 2;

        struct SlotState
        {
            bool pending = false;
            uint64_t frameIndex = 0;
            uint32_t scopeCount = 0;
            uint32_t droppedScopes = 0;
            std::array<const char*, kMaxScopes> names{};
            std::array<bool, kMaxScopes> ended{};
        };

        void Calibrate();
        int64_t GpuToQpc(uint64_t gpuTicks) const;

        ID3D12CommandQueue* m_queue = nullptr;
        ComPtr<ID3D12QueryHeap> m_queryHeap;
        ComPtr<ID3D12Resource> m_readback;
        uint64_t m_frequency = 0;
        std::array<SlotState, kMaxSlots> m_slots{};
        uint32_t m_recordingSlot = UINT32_MAX;
        uint64_t m_droppedTotal = 0;

        // GPU timestamp gpuRef와 QPC qpcRef가 같은 순간이다.
        uint64_t m_gpuRef = 0;
        int64_t m_qpcRef = 0;
        uint64_t m_firstGpuRef = 0;
        int64_t m_firstQpcRef = 0;
        CalibrationStats m_calibrationStats;
    };
}
