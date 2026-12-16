#pragma once

// render graph를 Graphviz dot 텍스트로 낸다.
// - 패스: 상자. 라벨은 "#실행 위치 이름 (종류)". culling된 패스는 회색 점선이고 "culled"를 붙인다.
// - 리소스: 쓰기마다 새 판(version) 노드를 만든다 (이름 vN). 그래서 같은 리소스를 여러 패스가 차례로
//   써도 그림에 순환이 생기지 않는다. transient는 타원, import는 겹 타원, Export한 transient는 굵은 테두리.
// - 간선: 읽기는 판 → 패스, 쓰기는 패스 → 새 판. 라벨은 접근과 (전체가 아니면) 밉/슬라이스 범위.
// - transient가 메모리를 받았으면(Compile(allocator)) 첫 노드에 힙 오프셋과 크기를 붙인다 (M4-3).
// - Compile 전이면 culling 정보 없이 선언만 그린다. 오류가 있으면 첫머리에 주석으로 남긴다.
// - 컴파일에 성공했으면 첫머리 주석에 배리어 수, 단순 수동 기준(BarrierBaseline.h), transient 힙 크기를 적는다 (M4-4).
//
// 그림으로 바꾸기: dot -Tsvg graph.dot -o graph.svg
// Graphviz 없이: python tools/graph-dot-figures.py timeline|heap ... (이 형식의 라벨을 읽는다. 라벨을 바꾸면 함께 고친다, 결정 0032)

#include <filesystem>
#include <string>

namespace RG
{
    class RenderGraph;

    std::string ToDot(const RenderGraph& graph);

    // 파일로 쓴다 (UTF-8). 실패하면 false.
    bool WriteDot(const RenderGraph& graph, const std::filesystem::path& path);
}
