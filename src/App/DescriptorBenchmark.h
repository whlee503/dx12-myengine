#pragma once

#include <cstdint>
#include <filesystem>

namespace RHI
{
    class Device;
}

// 디스크립터 할당기 구조 비교와 디스크립터 생성 비용 (결정 0017, 0018의 근거, --descriptor-bench).
//
// 할당기 세 가지를 라운드마다 순서를 바꿔 번갈아 잰다 (CPU만, D3D12 호출 없음). 힙 크기는 65536.
// - free-list: 빈 인덱스 스택. 단일 인덱스만 준다 (연속 범위를 줄 수 없다).
// - block-bitmap: 64개 블록마다 비트 마스크 (RHI::DescriptorIndexAllocator, 엔진이 쓰는 것). 범위는 블록 안에서 64개까지.
// - range-list: 정렬된 빈 구간 목록, first-fit, 해제 때 이웃 구간과 합친다 (UE RHI의 디스크립터 할당기를 기억으로 옮긴 것).
//
// 작업 세 가지. 연산 순서는 고정 시드로 미리 만들어 세 할당기가 같은 순서를 받는다.
// - sponza-load: 단일 인덱스 128개 발급 후 발급 순서대로 해제, 1000번 반복 (Sponza 텍스처 69장 + 버퍼 규모의 로드·언로드).
// - churn-single: 절반(32768개)을 채운 뒤 "무작위 하나 해제 + 하나 발급"을 operations번.
// - churn-mixed: 같은 방식이고 크기가 섞인다 (90% 1개, 10% 2~12개: 밉 체인 UAV). free-list는 범위를 못 줘서 뺀다.
// 시간은 연산 묶음 전체를 재서 연산 수로 나눈다. 그 뒤 같은 순서를 시간 없이 다시 돌려 겹침이 없는지 확인하고
// 단편화(최대 빈 구간, 빈 구간 수, high water, 실패 수)를 남긴다.
//
// 디바이스 측정 (같은 device, 라운드마다)
// - create-heap-N: shader-visible CBV/SRV/UAV 힙 생성 시간과 DXGI 메모리 증가 (N = 1024 ~ 1,000,000)
// - srv-texture2d, srv-raw-buffer: CreateShaderResourceView 한 번의 비용 (shader-visible 힙에 바로 쓰기)
// - copy-descriptors-simple: CPU 전용 힙 → shader-visible 힙 한 개 복사 (사본 힙을 두는 방식의 비용)
struct DescriptorBenchmarkDesc
{
    uint32_t operations = 200000;
    uint32_t rounds = 5;
    std::filesystem::path csvPath;
};

bool RunDescriptorBenchmark(RHI::Device& device, const DescriptorBenchmarkDesc& desc);
