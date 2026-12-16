#pragma once

// 수학 라이브러리 공통 상수와 함수.
// 규약(행 벡터, 행 우선 배치, 왼손 좌표계, 깊이 [0,1])은 docs/decisions/0005-math-conventions.md에 있다.

namespace Math
{
    inline constexpr float Pi = 3.14159265358979323846f;
    inline constexpr float TwoPi = 2.0f * Pi;
    inline constexpr float HalfPi = 0.5f * Pi;

    constexpr float ToRadians(float degrees)
    {
        return degrees * (Pi / 180.0f);
    }

    constexpr float ToDegrees(float radians)
    {
        return radians * (180.0f / Pi);
    }
}
