# render graph (UE 대응: FRDGBuilder). 패스와 리소스 선언, 의존 간선, pass culling, 리소스 수명, Graphviz 출력.
# 설계: docs/decisions/0026-pass-declaration-and-order.md
# 상태 추적과 자동 배리어(M4-2, 결정 0027)는 legacy 상태 전이다. transient 메모리와 aliasing(M4-3, 결정 0028, 0029)은
# TransientAllocator가 배치와 캐시를 하고, D3D12 호출은 렌더러의 TransientBackend가 한다.
#
# 쓰는 쪽은 target_link_libraries(<target> PRIVATE myengine_rendergraph)로 붙이고
# #include "RenderGraph/RenderGraph.h"처럼 src/ 기준 경로로 포함한다.
# D3D12 타입(DXGI_FORMAT, ID3D12Resource*, ID3D12GraphicsCommandList*)은 RHI/RHICommon.h로 쓴다.
# d3d12.lib 함수는 부르지 않는다 (ResourceBarrier는 COM 인터페이스 호출). 그래서 테스트가 GPU 없이 돈다.

add_library(myengine_rendergraph STATIC
    BarrierBaseline.cpp
    BarrierBaseline.h
    FrameArena.cpp
    FrameArena.h
    RenderGraph.cpp
    RenderGraph.h
    RenderGraphDot.cpp
    RenderGraphDot.h
    RenderGraphTypes.h
    TransientAllocator.cpp
    TransientAllocator.h
)

# src/를 include 경로로 내보낸다. "RenderGraph/...", "RHI/..." 형태로 포함한다.
target_include_directories(myengine_rendergraph PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(myengine_rendergraph PUBLIC Microsoft::DirectX-Headers)

myengine_set_target_options(myengine_rendergraph)

# 컴파일 CPU 시간 벤치 (패스 10/100/1000, transient allocator, 읽기 전용 import). M4-4 정식 측정에 썼다 (결정 0026).
add_executable(myengine_rendergraph_bench RenderGraphBench.cpp)
target_link_libraries(myengine_rendergraph_bench PRIVATE myengine_rendergraph)
myengine_set_target_options(myengine_rendergraph_bench)
