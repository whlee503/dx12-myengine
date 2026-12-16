#pragma once

#include <cstdint>
#include <filesystem>

namespace RHI
{
    class Device;
}

// GPU 메모리 할당 방식별 생성·해제 비용과 메모리 사용량 (결정 0014의 근거, --alloc-bench).
//
// 방식 네 가지를 라운드마다 순서를 바꿔 번갈아 잰다 (같은 실행 안의 토글 비교, measurements/README.md).
// - raw-committed: ID3D12Device::CreateCommittedResource (M1의 경로, 결정 0009)
// - d3d12ma-committed: D3D12MA, 모든 리소스 committed (AllocationMode::Committed)
// - d3d12ma-default: D3D12MA 기본 규칙 (AllocationMode::Default, 엔진의 기본값)
// - d3d12ma-placed: D3D12MA, 작은 버퍼도 placed (AllocationMode::Placed)
//
// 작업 세 가지. 라운드마다 방식별로 새 할당기를 만든다 (첫 블록을 만드는 비용이 들어간다).
// - buffer-4k, buffer-64k: DEFAULT 힙 버퍼 N개를 하나씩 만든 뒤(create) 만든 순서대로 하나씩 놓는다(destroy).
//   다 만든 직후의 DXGI local 사용량 증가분과 D3D12MA 블록 바이트를 남긴다.
// - depth-resize: 깊이 버퍼(D32, 1920x1080과 1600x900 번갈아) 해제 + 생성을 36번. 창 크기 변경의 깊이 버퍼 경로와 같다.
//
// GPU는 이 리소스들을 쓰지 않으므로 바로 놓는다. 결과는 로그와 CSV(csvPath가 있으면)로 남긴다.
struct AllocBenchmarkDesc
{
    uint32_t bufferCount = 1000;
    uint32_t rounds = 5;
    std::filesystem::path csvPath;
};

bool RunAllocBenchmark(RHI::Device& device, const AllocBenchmarkDesc& desc);
