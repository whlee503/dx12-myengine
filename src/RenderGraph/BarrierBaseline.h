#pragma once

// 배리어 수 비교 기준 (M4-4 측정). 그래프가 넣는 배리어(CompileStats::barriers)와 견줄 "그래프 없는 단순 수동 방식"의 수를
// 컴파일한 그래프의 선언에서 센다. 렌더링에는 쓰지 않는다 (로그와 측정만).
//
// 단순 수동 방식: 패스마다 스스로 완결된다. 패스가 쓰는 텍스처를 쉬는 상태에서 필요한 상태로 옮기고, 패스가 끝나면 쉬는 상태로
// 되돌린다. 패스는 앞뒤 패스가 무엇을 하는지 모른다 (패스를 따로 작성하고 순서를 바꿔도 맞게 하려면 이렇게 된다).
// - 쉬는 상태: import한 리소스는 ImportState::initial, transient는 COMMON.
// - 남은(culling되지 않은) 패스의 사용 하나마다, 필요한 상태(ToResourceState)가 쉬는 상태와 다르면 앞뒤로 하나씩.
//   쉬는 상태가 필요한 읽기 비트를 이미 가진 읽기 상태면 0.
//   범위가 리소스 전체면 ALL_SUBRESOURCES 하나, 아니면 범위 안 서브리소스마다 하나.
// - 배리어가 있는 패스는 ResourceBarrier를 앞뒤로 한 번씩 부른다.
// - import한 텍스처의 final이 initial과 다르면 그래프 끝에 하나 (그래프와 같은 끝 전이). 호출은 끝에서 한 번.
// - 버퍼는 세지 않는다. COMMON 승격과 리스트 끝 decay로 두 방식 모두 배리어가 없다 (결정 0027의 4).
// - UAV 배리어는 세지 않는다. 패스마다 COMMON을 오가는 전이가 앞 쓰기와의 동기화를 겸한다.
// - aliasing은 없다고 본다 (transient마다 따로 메모리. 그래프의 aliasing 끔과 같은 메모리).
//
// 손으로 프레임 전체를 보고 쓴 배리어(M3의 Renderer, 프레임당 2)는 이것보다 적다. 그 수는 코드에서 센다 (M4 문서 측정 절).

#include <cstdint>

namespace RG
{
    class RenderGraph;

    struct NaiveBarrierCount
    {
        uint32_t barriers = 0; // D3D12_RESOURCE_BARRIER 개수
        uint32_t calls = 0;    // ResourceBarrier 호출 수
    };

    // 컴파일에 성공한 그래프에서만 센다 (아니면 0).
    NaiveBarrierCount CountNaiveBarriers(const RenderGraph& graph);
}
