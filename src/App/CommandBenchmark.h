#pragma once

#include <cstdint>
#include <filesystem>

// 렌더 명령 표현 방식 비교 (결정 0021의 근거, --command-bench). CPU만 쓴다. 창과 렌더러를 만들지 않는다.
//
// 표현 세 가지에 같은 "프레임" 작업을 넣고(enqueue) 비운다(execute).
// - arena: 엔진이 쓰는 것 (Renderer/RenderCommandQueue.h). 클로저와 배열을 블록 아레나에 바로 만든다.
// - function: std::vector<std::function<void(Context&)>>. 배열은 클로저가 std::vector로 들고 간다 (프레임마다 힙 할당).
// - variant: std::vector<std::variant<명령 타입...>>. 배열은 옆의 바이트 버퍼(프레임마다 재사용)에 넣고 오프셋으로 가리킨다.
//
// 프레임 작업은 M3-1의 실제 묶음을 흉내 낸다: 프록시 갱신 하나(objects개의 번호 + 80바이트 오브젝트, 실행은 번호로 표에 쓰기),
// 캡처 요청 크기의 작은 명령 둘, 프레임 명령 하나(FrameDesc 크기의 값). objects는 1, 1000, 10000.
// 라운드마다 표현 순서를 돌려 가며 번갈아 재고, 프레임마다 enqueue와 execute 시간을 QPC로 잰다 (워밍업은 버린다).
struct CommandBenchmarkDesc
{
    uint32_t frames = 2000;  // 라운드 하나, 표현 하나의 프레임 수
    uint32_t rounds = 5;
    uint32_t warmupFrames = 100;
    std::filesystem::path csvPath;
};

bool RunCommandBenchmark(const CommandBenchmarkDesc& desc);

// 스레드 경계 비용 (결정 0023의 근거, --handoff-bench). CPU만 쓴다. 창과 렌더러를 만들지 않는다.
// - 잠금: 지연 삭제 큐를 스레드 안전하게 만들면 Release마다 잠금 하나가 더해진다. 잠금 없는 push_back과 std::mutex로 감싼
//   push_back을 같은 수만큼 해서 하나당 비용을 잰다 (경합 없음).
// - flush 왕복: 렌더 스레드(BatchHandoff)에 빈 묶음을 넘기고 끝날 때까지 기다리는 비용 (FlushRenderingCommands 하나).
//   같은 일을 한 스레드에서 바로 하는 경우(단일 스레드 모드)와 비교한다.
struct HandoffBenchmarkDesc
{
    uint32_t iterations = 20000;  // 라운드 하나의 반복 수
    uint32_t rounds = 5;
    std::filesystem::path csvPath;
};

bool RunHandoffBenchmark(const HandoffBenchmarkDesc& desc);
