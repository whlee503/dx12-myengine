#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Renderer/TemporalMath.h"

#include <algorithm>
#include <cstdint>

// RT 반사 디노이즈의 식 (M6-5, 결정 0047). D3D12와 무관해 단위 테스트가 그대로 쓴다 (tests/DenoiseTests.cpp).
// 셰이더 쪽 같은 식: shaders/ReflectionDenoise.hlsl (VirtualPosition, HistoryTexelPosition, AccumulationAlpha).
//
// 규약 (결정 0005): 행 벡터, clip = p * viewProjection, NDC y 위, uv (0,0)은 왼쪽 위.
namespace DenoiseMath
{
    // viewProjection(원근)의 카메라 위치. 카메라는 clip (0, 0, z, 0)으로 가는 유일한 점이다 (x, y, w가 0).
    // 그래서 동차 좌표는 (0, 0, 1, 0) × 역행렬에 비례한다 (역행렬의 세 번째 행). 앞 프레임 행렬만 받는 디노이즈가
    // 앞 카메라 위치를 이 식으로 얻는다 (SceneView에는 앞 카메라 위치가 없다).
    inline Math::Vec3 CameraPositionFromViewProjection(const Math::Mat4& viewProjection)
    {
        const Math::Mat4 inverse = viewProjection.Inverse();
        const Math::Vec4 h = Math::Vec4(0.0f, 0.0f, 1.0f, 0.0f) * inverse;
        return Math::Vec3(h.x / h.w, h.y / h.w, h.z / h.w);
    }

    // 반사 속 가상 위치: 카메라에서 표면까지의 시선을 hit 거리만큼 그대로 늘인 점. 평면 거울이면 반사된 물체의 거울상이고,
    // 다른 카메라에서 본 반사도 이 점의 투영 위치에 보인다 (반사의 시차, 결정 0047).
    inline Math::Vec3 VirtualPosition(const Math::Vec3& surface, const Math::Vec3& camera, float hitDistance)
    {
        const Math::Vec3 view = Math::Normalize(surface - camera);
        return surface + view * hitDistance;
    }

    // 앞 프레임 uv → history 텍셀 좌표 (bilinear의 왼쪽 위 텍셀 + 소수). 반사 텍스처는 화면 >> shift이고 텍셀 k는 화면 픽셀
    // (k << shift)의 중심에서 쏜 값이다 (CSRtReflections). 그래서 텍셀 k의 uv는 (k·2^shift + 0.5) / 화면이고, 정지 카메라는
    // 정확히 정수 텍셀로 돌아온다 (bilinear 무게 1, 흐려지지 않는다).
    inline TemporalMath::Float2 HistoryTexelPosition(TemporalMath::Float2 uv, uint32_t width, uint32_t height, uint32_t shift)
    {
        const float scale = 1.0f / static_cast<float>(1u << shift);
        return { (uv.x * static_cast<float>(width) - 0.5f) * scale, (uv.y * static_cast<float>(height) - 0.5f) * scale };
    }

    // 누적 비중 (지금 프레임의 몫). history 길이는 이번 프레임을 더한 표본 수 (history가 없으면 1)이고 maxFrames에서 멈춘다.
    // 길이 n까지는 1/n이라 그 n프레임의 평균과 같고, 그 뒤는 비중 1/maxFrames의 지수 이동 평균이다.
    inline float AccumulationAlpha(float historyLength, uint32_t maxFrames)
    {
        const float cap = static_cast<float>(std::max(maxFrames, 1u));
        return 1.0f / std::clamp(historyLength, 1.0f, cap);
    }

    // history를 버리는 이유 (로그와 테스트). None이면 앞 history를 읽는다.
    enum class ResetReason : uint8_t
    {
        None,
        Created,          // 처음이거나 크기·수명 방식이 바뀌어 새로 만들었다
        NotWritten,       // 앞 프레임에 쓰지 않았다 (첫 프레임, 씬 재로드, 반사·디노이즈를 껐던 프레임 뒤)
        CameraCut,        // 카메라가 이어지지 않는다 (SceneView::cameraCut)
        SettingsChanged,  // 반사·디노이즈 설정이 바뀌었다 (기능 토글, 0041)
    };

    inline ResetReason HistoryResetReason(bool existed, bool writtenPreviousFrame, bool cameraCut, bool settingsChanged)
    {
        if (!existed)
        {
            return ResetReason::Created;
        }
        if (!writtenPreviousFrame)
        {
            return ResetReason::NotWritten;
        }
        if (cameraCut)
        {
            return ResetReason::CameraCut;
        }
        if (settingsChanged)
        {
            return ResetReason::SettingsChanged;
        }
        return ResetReason::None;
    }

    inline const char* ResetReasonName(ResetReason reason)
    {
        switch (reason)
        {
        case ResetReason::None: return "none";
        case ResetReason::Created: return "created";
        case ResetReason::NotWritten: return "not written in the previous frame";
        case ResetReason::CameraCut: return "camera cut";
        case ResetReason::SettingsChanged: return "settings changed";
        }
        return "unknown";
    }
}
