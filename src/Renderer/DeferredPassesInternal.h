// DeferredPasses 내부 헤더 (결정 0048): DeferredPasses.cpp와 DeferredMeshPipelines.cpp가 함께 쓰는 헬퍼.
// 이 파일은 그 두 파일만 include한다.
#pragma once

#include "Core/Paths.h"
#include "RHI/Resources.h"
#include "Renderer/RenderFeatures.h"

#include <cstdint>
#include <string>
#include <vector>

namespace DeferredPassesInternal
{
    // G-buffer 법선 레이아웃별 셰이더 진입점 접미사 (GBuffer.hlsl, MeshDeferred.hlsl의 PSGBuffer*).
    inline const wchar_t* NormalEntrySuffix(GBufferLayout layout)
    {
        switch (layout)
        {
        case GBufferLayout::XyzRGB10A2: return L"XyzUnorm";
        case GBufferLayout::XyzRGBA16F: return L"XyzFloat";
        case GBufferLayout::OctRG16:
        default: return L"Oct";
        }
    }

    inline std::vector<uint8_t> LoadShader(const std::wstring& name)
    {
        return RHI::LoadShaderBytecode(Paths::ExecutableDir() / L"shaders" / (name + L".cso"));
    }
}
