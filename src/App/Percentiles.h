#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

// 측정 규칙(docs/measurements/README.md)의 보고 값. --measure와 통계 패널이 같은 정의를 쓴다.
struct Percentiles
{
    double median = 0.0;
    double p95 = 0.0;
    // 산술 평균. GPU timestamp 분해능(약 1 us, 결정 0006)보다 짧은 구간은 중앙값이 분해능 단위로 끊기므로 평균을 함께 본다 (결정 0035).
    double mean = 0.0;
};

// 중앙값: 표본 수가 짝수면 가운데 두 값의 평균. p95: nearest-rank (정렬한 값의 ceil(0.95 n)번째). values는 정렬된다.
template <typename T>
Percentiles ComputePercentiles(std::vector<T>& values)
{
    Percentiles result;
    if (values.empty())
    {
        return result;
    }
    std::sort(values.begin(), values.end());
    const size_t n = values.size();
    double sum = 0.0;
    for (const T& value : values)
    {
        sum += static_cast<double>(value);
    }
    result.mean = sum / static_cast<double>(n);
    result.median = n % 2 == 1 ? static_cast<double>(values[n / 2]) : (static_cast<double>(values[n / 2 - 1]) + static_cast<double>(values[n / 2])) * 0.5;
    const size_t rank = static_cast<size_t>(std::ceil(0.95 * static_cast<double>(n)));
    result.p95 = static_cast<double>(values[std::clamp<size_t>(rank, 1, n) - 1]);
    return result;
}
