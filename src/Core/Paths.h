#pragma once

#include <filesystem>

namespace Paths
{
    // 실행 파일이 있는 폴더. 런타임 경로는 작업 디렉터리가 아니라 이 폴더를 기준으로 만든다.
    const std::filesystem::path& ExecutableDir();
}
