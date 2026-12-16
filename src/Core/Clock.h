#pragma once

#include <Windows.h>

#include <cstdint>

// QueryPerformanceCounter 기반 시각. GPU timestamp를 CPU 시각으로 바꿀 때
// (ID3D12CommandQueue::GetClockCalibration) 같은 시간축을 쓰도록 QPC 값을 그대로 다룬다.
namespace Clock
{
    inline int64_t Now()
    {
        LARGE_INTEGER value{};
        ::QueryPerformanceCounter(&value);
        return value.QuadPart;
    }

    inline int64_t Frequency()
    {
        static const int64_t frequency = []
        {
            LARGE_INTEGER value{};
            ::QueryPerformanceFrequency(&value);
            return value.QuadPart;
        }();
        return frequency;
    }

    inline double ToMilliseconds(int64_t ticks)
    {
        return static_cast<double>(ticks) * 1000.0 / static_cast<double>(Frequency());
    }
}
