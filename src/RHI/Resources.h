#pragma once

#include "RHI/RHICommon.h"

#include <cstdint>
#include <filesystem>
#include <vector>

namespace RHI
{
    // 버퍼와 텍스처는 RHI::GpuAllocator(D3D12MA)로 만든다 (RHI/GpuAllocator.h, 결정 0014).

    // 빌드할 때 컴파일한 셰이더(.cso)를 읽는다. 실패하면 로그를 남기고 빈 벡터.
    std::vector<uint8_t> LoadShaderBytecode(const std::filesystem::path& path);
}
