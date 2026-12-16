#pragma once

// render graph (UE 대응: FRDGBuilder). 렌더 스레드에서 프레임마다 다시 만든다.
//
//   RG::RenderGraph graph;                       // 렌더러가 가지고 프레임마다 Reset한다
//   const auto depth = graph.CreateTexture("Depth", depthDesc);
//   const auto back = graph.ImportTexture("BackBuffer", backBuffer, backDesc);
//   graph.AddPass("Clear", RG::PassType::Raster)
//       .Write(back, RG::Access::RenderTarget)
//       .Write(depth, RG::Access::DepthWrite)
//       .Execute([=](ID3D12GraphicsCommandList* list) { ... });
//   graph.AddPass("Mesh", RG::PassType::Raster)
//       .Write(back, RG::Access::RenderTarget)
//       .Write(depth, RG::Access::DepthWrite)
//       .Execute(...);
//   if (graph.Compile()) { graph.Execute(list); }
//   graph.Reset();                               // 다음 프레임 선언 전에
//
// 규칙 (근거: docs/decisions/0026-pass-declaration-and-order.md)
// - 패스는 선언 순서대로 실행한다. 재정렬하지 않는다. 의존 간선은 늘 앞 패스 → 뒤 패스다.
// - 읽기는 그 서브리소스를 마지막으로 쓴 패스에 의존한다. 쓰기는 읽기-수정-쓰기로 보아
//   앞의 쓰기에 의존하고, 그 사이의 읽기 뒤에 온다.
// - culling 뿌리: NeverCull 패스, import한 리소스나 Export한 transient를 쓰는 패스.
//   뿌리에서 데이터 간선(RAW, WAW)을 거꾸로 따라 닿지 않는 패스는 뺀다.
// - 수명: 남은 패스 중 리소스를 처음/마지막으로 쓰는 패스 (M4-3 aliasing이 쓴다).
// - 실행 람다는 ID3D12GraphicsCommandList*를 받는다.
//
// 상태와 배리어 (결정 0027, legacy 상태 전이)
// - 서브리소스마다 상태를 추적한다. 컴파일이 남은 패스를 실행 순서로 훑으며 패스마다 필요한 전이를 모아 둔다
//   (BarrierRecord). Execute는 패스 앞에서 그 패스의 배리어를 ResourceBarrier 한 번으로 넣는다.
// - 같은 상태면 넣지 않는다. 읽기 상태끼리는 합친다: 쓰기 뒤 이어지는 읽기 패스들의 접근을 OR한 상태로 한 번에 옮기고,
//   지금 상태가 이미 필요한 읽기 비트를 다 가지면 넣지 않는다. UAV→UAV는 UAV 배리어 (리소스마다 한 번).
// - 모든 서브리소스가 같은 전이면 ALL_SUBRESOURCES 하나로 묶는다.
// - import한 리소스는 ImportState의 initial에서 시작하고, 그래프 끝(마지막 배치)에서 final로 돌려놓는다. final이 읽기 상태이고
//   마지막 사용이 그 상태에 들어 있는 읽기면 그 읽기 run을 처음부터 final 상태로 옮겨 끝 전이를 없앤다 (M4-3, 로드 시점 MipGen).
// - 버퍼는 COMMON에서 암묵 승격(promotion)하고 ExecuteCommandLists 끝에서 COMMON으로 돌아간다(decay). 그래서 COMMON인
//   버퍼의 첫 전이와 final이 COMMON인 버퍼의 끝 전이는 배리어를 넣지 않는다. 그래프 하나가 커맨드 리스트 하나에 기록되고
//   그 리스트가 ExecuteCommandLists 한 번으로 제출된다는 전제다 (지금 렌더러: 프레임당 리스트 하나, 0025).
// - transient는 첫 사용 상태에서 만들어진다고 본다 (Lifetime().initialState).
// - 가속 구조(Access::AccelerationStructureRead/Build, 결정 0044)는 Keep(RAYTRACING_ACCELERATION_STRUCTURE)로 import한 버퍼만 받는다.
//   상태 전이가 없고, 빌드가 끼는 사용 사이(RAW, WAW, WAR)에 UAV 배리어를 넣는다. 빌드 패스는 import한 리소스를 쓰므로
//   culling 뿌리다 (읽는 패스가 없어도 남는다).
// - split barrier(BEGIN_ONLY/END_ONLY)는 옵션이다 (SetSplitBarriers, 기본 끔. 결정 0036). 켜면 서브리소스의 앞 사용과 그 전이가 필요한
//   패스 사이에 다른 패스가 있는 전이를 둘로 나눈다: BEGIN_ONLY는 앞 사용 바로 다음 패스의 배치 끝(= 앞 사용 직후)에, END_ONLY는
//   원래 자리(그 패스의 배치, 비활성화 전이와 그래프 끝은 그 배치)에. 앞 사용이 없으면(import의 첫 전이) 그래프 첫 배치에서 시작한다.
//   서브리소스 단위로 정하고, 모든 서브리소스가 같은 전이이고 같은 시작 위치일 때만 ALL_SUBRESOURCES로 묶는다.
//   UAV 배리어와 aliasing 배리어, DiscardResource는 나누지 않는다 (D3D12에서 split은 전이에만 있다). 끄면 배리어는 M4와 같다.
//
// transient 메모리 (M4-3, 결정 0028, 0029). Compile(&allocator)로 TransientAllocator를 넘기면:
// - 남은 transient마다 수명(실행 순서 위치)과 usedAccess로 요청을 만들어 메모리와 리소스, 뷰를 받는다 (ResourceInfo::external, views).
//   실행 람다는 graph.Rtv(h), Dsv(h), Srv(h), SrvMip(h, m), Uav(h, m), GetResource(h)로 꺼낸다 (Execute 동안만 유효).
// - 메모리에 다른 리소스의 내용이 있을 수 있는 transient(activate)는 첫 사용 패스 앞에 aliasing 배리어를 넣고, 렌더 타깃이나
//   깊이면 그 배리어 뒤에 DiscardResource로 초기화한다. 그 밖(UAV, 복사 대상, 버퍼)은 첫 사용 패스가 전부 써야 한다.
// - 같은 메모리를 앞서 쓰던 transient는 그 배치에서 처음 상태로 돌려놓고(비활성화), 끝까지 활성인 transient는 그래프 끝에서
//   돌려놓는다. 그래서 캐시한 리소스는 그래프 경계에서 늘 처음 상태다.
// - allocator 없이 Compile하면 transient에 메모리가 없다 (GPU 없는 테스트, M4-2까지의 동작).

#include "RenderGraph/FrameArena.h"
#include "RenderGraph/RenderGraphTypes.h"
#include "RenderGraph/TransientAllocator.h"

#include <atomic>
#include <cstdint>
#include <new>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace RG
{
    class RenderGraph;

    // 소유 스레드 검사가 켜진 빌드인가 (debug, profile. Core/ThreadCheck.h의 MYENGINE_THREAD_CHECKS와 같은 조건).
    inline constexpr bool kOwnerChecksEnabled =
#if defined(MYENGINE_DEBUG) || defined(MYENGINE_PROFILE)
        true;
#else
        false;
#endif

    // 실행 람다를 아레나에 둔 클로저 (std::function 없이. 결정 0021의 렌더 커맨드와 같은 방식).
    struct ExecuteThunk
    {
        void (*invoke)(void* closure, ID3D12GraphicsCommandList* list) = nullptr;
        void (*destroy)(void* closure) = nullptr;
        void* closure = nullptr;

        explicit operator bool() const { return invoke != nullptr; }
        void Invoke(ID3D12GraphicsCommandList* list) const
        {
            if (invoke != nullptr)
            {
                invoke(closure, list);
            }
        }
    };

    struct PassUsage
    {
        ResourceHandle resource;
        Access access = Access::None;
        SubresourceRange range; // 선언 때 리소스 크기로 풀어 둔다 (kAll 없음)
        bool write = false;
    };

    struct PassInfo
    {
        std::string_view name;
        PassType type = PassType::Raster;
        PassFlags flags = PassFlags::None;
        uint32_t usageBegin = 0;
        uint32_t usageCount = 0;
        ExecuteThunk execute;
    };

    struct ResourceInfo
    {
        std::string_view name;
        ResourceDesc desc;
        bool imported = false;
        bool exported = false;          // Export 호출 (import한 리소스는 늘 그래프 밖으로 이어진다)
        // import한 리소스, 또는 Compile이 TransientAllocator에서 받은 transient 리소스 (allocator 없이 Compile하면 nullptr).
        ID3D12Resource* external = nullptr;
        ImportState importState;        // import한 리소스만
        uint32_t subresourceBase = 0;   // 컴파일 작업 배열에서의 시작 위치
        // transient 메모리 (Compile(allocator) 뒤). views는 그 리소스의 뷰 (allocator가 쥔다).
        const TransientViews* views = nullptr;
        uint64_t memoryOffset = 0;
        uint64_t memorySize = 0;
        bool realized = false;
        bool activated = false;         // 첫 사용 앞에 aliasing 배리어를 넣었다
    };

    // 컴파일 결과의 리소스 수명. 남은 패스가 하나도 쓰지 않으면 firstPass가 무효다.
    struct ResourceLifetime
    {
        PassHandle firstPass;
        PassHandle lastPass;
        Access usedAccess = Access::None; // 남은 패스들이 쓴 접근의 합 (transient의 D3D12 리소스 플래그가 된다, ToD3D12Desc)
        // 그래프 시작 상태 (import는 ImportState::initial, transient는 첫 사용 상태: 이 상태로 만들고 그래프 경계에서도 이 상태다)와
        // 마지막 배치 뒤의 상태 (import는 final. 버퍼가 decay하면 COMMON. Export한 transient는 마지막 사용 상태).
        // 서브리소스마다 다를 수 있으면 첫 서브리소스의 값이다.
        D3D12_RESOURCE_STATES initialState = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES finalState = D3D12_RESOURCE_STATE_COMMON;
    };

    struct CompileStats
    {
        uint32_t passes = 0;
        uint32_t culledPasses = 0;
        uint32_t resources = 0;
        uint32_t usages = 0;
        uint32_t edges = 0;
        uint32_t subresources = 0;
        // 배리어 (결정 0027). barriers는 D3D12_RESOURCE_BARRIER 개수, barrierBatches는 ResourceBarrier 호출 수다.
        uint32_t barriers = 0;
        uint32_t barrierBatches = 0;
        uint32_t uavBarriers = 0;
        // uavBarriers 중 가속 구조의 빌드·사용 사이 UAV 배리어 (결정 0044).
        uint32_t accelerationStructureBarriers = 0;
        // 둘로 나눈 전이 수 (결정 0036, SetSplitBarriers). 하나가 barriers에 BEGIN_ONLY와 END_ONLY 둘로 들어간다.
        uint32_t splitBarriers = 0;
        // 배리어 없이 넘어간 버퍼 상태 변화 (COMMON에서 암묵 승격, 끝에서 decay). 서브리소스 단위로 센다.
        uint32_t implicitPromotions = 0;
        uint32_t implicitDecays = 0;
        // transient 메모리 (결정 0028). aliasingBarriers는 barriers에 들어 있다. discards는 DiscardResource 호출 수.
        uint32_t aliasingBarriers = 0;
        uint32_t discards = 0;
        uint32_t deactivations = 0;     // 같은 메모리를 다음 리소스에 넘기며 처음 상태로 돌려놓은 transient
        TransientStats transients;      // Compile(allocator)일 때 allocator의 이번 통계
    };

    // Execute가 패스마다 부른다. 패스 이름으로 Tracy zone, PIX 이벤트, GPU timer 구간을 감쌀 때 쓴다 (렌더러가 구현).
    // ExecutePass는 execute.Invoke(list)를 한 번 불러야 한다. 배리어는 이 호출 앞에서 이미 넣었다.
    class PassObserver
    {
    public:
        virtual void ExecutePass(const PassInfo& pass, ID3D12GraphicsCommandList* list, const ExecuteThunk& execute) = 0;

    protected:
        ~PassObserver() = default;
    };

    // 소유 스레드 위반을 알린다 (ThreadCheck::ReportViolation과 같은 모양). 그래프는 Core에 의존하지 않으므로 렌더러가 넘긴다.
    using OwnerViolationHandler = void (*)(const char* what, uint32_t owner, uint32_t caller);

    // 패스 하나에 선언을 덧붙이는 도우미. AddPass가 돌려준다. 마지막으로 추가한 패스에만 쓸 수 있다.
    class PassBuilder
    {
    public:
        PassBuilder(RenderGraph& graph, PassHandle pass) : m_graph(&graph), m_pass(pass) {}

        // access는 읽기 전용 비트(하나 이상, OR 가능).
        PassBuilder& Read(ResourceHandle resource, Access access, SubresourceRange range = {});
        // access는 쓰기 비트 하나 (Uav, RenderTarget, DepthWrite, CopyDst).
        PassBuilder& Write(ResourceHandle resource, Access access, SubresourceRange range = {});

        // void(ID3D12GraphicsCommandList*) 모양의 호출 가능 객체. 패스마다 한 번.
        template <typename F>
        PassBuilder& Execute(F&& function);

        PassHandle Handle() const { return m_pass; }
        operator PassHandle() const { return m_pass; }

    private:
        RenderGraph* m_graph;
        PassHandle m_pass;
    };

    class RenderGraph
    {
    public:
        RenderGraph() = default;
        ~RenderGraph();

        RenderGraph(const RenderGraph&) = delete;
        RenderGraph& operator=(const RenderGraph&) = delete;

        // --- 선언 ----------------------------------------------------------------

        // 그래프가 만들 리소스 (desc. 메모리와 리소스는 Compile(allocator)가 붙인다, 결정 0028).
        ResourceHandle CreateTexture(std::string_view name, const TextureDesc& desc);
        ResourceHandle CreateBuffer(std::string_view name, const BufferDesc& desc);

        // 그래프 밖에서 가져온 리소스 (back buffer, 깊이, readback 버퍼). 처음부터 내용이 있다고 보고,
        // 쓰는 패스는 출력으로 본다. 모든 서브리소스가 state.initial에서 시작하고 그래프 끝에서 state.final로 돌아간다.
        ResourceHandle ImportTexture(std::string_view name, ID3D12Resource* resource, const TextureDesc& desc, ImportState state = {});
        ResourceHandle ImportBuffer(std::string_view name, ID3D12Resource* resource, const BufferDesc& desc, ImportState state = {});

        // transient를 그래프 밖으로 내보낸다 (UE의 extraction). 쓰는 패스가 culling 뿌리가 된다.
        // 수명이 그래프 끝까지 이어지므로 aliasing 대상이 아니고 캐시하지 않는다 (결정 0028).
        void Export(ResourceHandle resource);

        PassBuilder AddPass(std::string_view name, PassType type, PassFlags flags = PassFlags::None);

        // --- 컴파일과 실행 ---------------------------------------------------------

        // 의존 간선, culling, 수명, 배리어를 계산한다. 선언 오류나 컴파일 오류가 있으면 false (Errors()).
        // allocator가 있으면 transient에 메모리와 리소스를 붙이고 aliasing 배리어와 초기화를 넣는다 (결정 0028).
        bool Compile(TransientAllocator* allocator = nullptr);

        // 남은 패스를 순서대로: 그 패스의 배리어(ResourceBarrier 한 번), 첫 사용 초기화(DiscardResource), 실행 람다(observer가 있으면 그것을 거쳐).
        // 마지막 패스 뒤에 import 리소스를 final 상태로 돌리는 배리어를 넣는다. 컴파일에 성공한 그래프에서만 동작한다.
        // list가 nullptr이면 배리어는 기록하지 않고 람다만 부른다 (GPU 없는 테스트).
        void Execute(ID3D12GraphicsCommandList* list, PassObserver* observer = nullptr);

        // 다음 프레임을 위해 비운다. 핸들은 모두 무효가 된다. 메모리(vector capacity, 아레나 블록)는 유지한다.
        // split barrier 설정은 남는다.
        void Reset();

        // split barrier를 쓸지 (결정 0036, 기본 끔). 다음 Compile부터 적용한다. Reset해도 유지한다.
        void SetSplitBarriers(bool enabled) { m_splitBarriers = enabled; }
        bool SplitBarriersEnabled() const { return m_splitBarriers; }

        // 소유 스레드 검사 (결정 0023). 지금 스레드를 소유자로 정한다. 선언·컴파일·실행·Reset을 다른 스레드가 부르면
        // handler를 부른다. debug와 profile 빌드에서만 검사한다. Unbind하면 검사하지 않는다.
        void BindOwnerThread(OwnerViolationHandler handler);
        void UnbindOwnerThread();

        // --- 실행 람다가 쓰는 리소스와 뷰 (결정 0029). Compile(allocator) 뒤, Reset 전 ---------------

        // import한 리소스 또는 transient의 실제 리소스.
        ID3D12Resource* GetResource(ResourceHandle resource) const;
        // transient의 RTV/DSV (CPU 디스크립터, 밉 하나와 배열 슬라이스 하나). 없거나 범위 밖이면 ptr 0.
        D3D12_CPU_DESCRIPTOR_HANDLE Rtv(ResourceHandle resource, uint32_t mip = 0, uint32_t slice = 0) const;
        D3D12_CPU_DESCRIPTOR_HANDLE Dsv(ResourceHandle resource, uint32_t mip = 0, uint32_t slice = 0) const;
        // 읽기 전용 DSV (READ_ONLY_DEPTH). Access::DepthRead로 선언한 패스가 깊이 검사에 쓴다 (M9-1). 없으면 ptr 0.
        D3D12_CPU_DESCRIPTOR_HANDLE DsvReadOnly(ResourceHandle resource, uint32_t mip = 0, uint32_t slice = 0) const;
        // transient의 bindless 인덱스. Srv는 모든 밉, SrvMip은 밉 하나, Uav는 밉 하나. 없으면 kInvalidIndex.
        uint32_t Srv(ResourceHandle resource) const;
        uint32_t SrvMip(ResourceHandle resource, uint32_t mip) const;
        uint32_t Uav(ResourceHandle resource, uint32_t mip = 0) const;

        // --- 조회 (테스트, 시각화, M4-2/M4-3) ---------------------------------------

        std::span<const PassInfo> Passes() const { return m_passes; }
        std::span<const ResourceInfo> Resources() const { return m_resources; }
        std::span<const PassUsage> Usages(PassHandle pass) const;
        const PassInfo& Pass(PassHandle pass) const { return m_passes[pass.index]; }
        const ResourceInfo& Resource(ResourceHandle resource) const { return m_resources[resource.index]; }

        std::span<const GraphError> Errors() const { return m_errors; }
        bool HasError(ErrorCode code) const;

        bool IsCompiled() const { return m_compiled; }
        // 아래는 Compile 뒤에만 의미가 있다.
        std::span<const Edge> Edges() const { return m_edges; }
        // 이 패스로 들어오는 간선 (앞 패스 → 이 패스).
        std::span<const Edge> IncomingEdges(PassHandle pass) const;
        bool IsCulled(PassHandle pass) const { return m_compiled && m_culled[pass.index] != 0; }
        std::span<const PassHandle> ExecutionOrder() const { return m_order; }
        // 실행 순서에서의 위치. 빠진 패스는 kInvalidIndex.
        uint32_t OrderPosition(PassHandle pass) const { return m_orderPosition[pass.index]; }
        const ResourceLifetime& Lifetime(ResourceHandle resource) const { return m_lifetimes[resource.index]; }
        const CompileStats& Stats() const { return m_stats; }

        // 패스 앞에서 넣는 배리어 (빠진 패스는 비어 있다)와 그래프 끝의 배리어.
        std::span<const BarrierRecord> PassBarriers(PassHandle pass) const;
        // 패스 앞(배리어 뒤)에서 DiscardResource로 초기화하는 transient.
        std::span<const ResourceHandle> PassDiscards(PassHandle pass) const;
        std::span<const BarrierRecord> FinalBarriers() const;
        std::span<const BarrierRecord> Barriers() const { return m_barriers; }

        size_t ArenaReservedBytes() const { return m_arena.ReservedBytes(); }

    private:
        friend class PassBuilder;

        ResourceHandle AddResource(std::string_view name, const ResourceDesc& desc, bool imported, ID3D12Resource* external, ImportState state);
        void AddUsage(PassHandle pass, ResourceHandle resource, Access access, SubresourceRange range, bool write);
        bool CheckDeclarable(PassHandle pass, const char* what);
        void SetExecute(PassHandle pass, ExecuteThunk thunk);
        void AddError(ErrorCode code, PassHandle pass, ResourceHandle resource, std::string message);
        void DestroyClosures();

        // 컴파일 단계
        void BuildEdges();
        void AddEdge(uint32_t from, uint32_t to, EdgeKind kind, uint32_t resource);
        void CullPasses();
        void ComputeLifetimes();
        void CollectTouches();
        bool RealizeTransients(TransientAllocator& allocator);
        void ComputeBarriers();
        void AppendPendingTransitions();
        void FinishBatch(BarrierBatch& batch);
        void FlushPendingTransitions(BarrierBatch& batch);
        void SubmitBarriers(ID3D12GraphicsCommandList* list, const BarrierBatch& batch);
        // split barrier: 서브리소스 s(그래프 전체 번호)의 전이가 endPosition 배치에 필요할 때 BEGIN_ONLY를 넣을 실행 순서 위치.
        // 나누지 않으면 kInvalidIndex (옵션 끔, 또는 앞 사용과 endPosition 사이에 패스가 없음).
        uint32_t SplitBeginPosition(uint32_t s, uint32_t endPosition) const;
        // BEGIN_ONLY 기록을 각 위치의 배치 끝에 끼워 배리어 배열과 배치 범위를 다시 만든다.
        void PlaceSplitBegins();
        void CheckOwner(const char* what) const;

        FrameArena m_arena;
        std::vector<PassInfo> m_passes;
        std::vector<ResourceInfo> m_resources;
        std::vector<PassUsage> m_usages;
        std::vector<GraphError> m_errors;
        uint32_t m_subresourceCount = 0;
        bool m_compiled = false;

        // 컴파일 결과
        std::vector<Edge> m_edges;           // to 패스 순서로 모여 있다
        std::vector<uint32_t> m_edgeBegin;   // 패스마다 들어오는 간선 시작 (패스 수 + 1)
        std::vector<uint8_t> m_culled;
        std::vector<PassHandle> m_order;
        std::vector<uint32_t> m_orderPosition;
        std::vector<ResourceLifetime> m_lifetimes;
        CompileStats m_stats;
        std::vector<BarrierRecord> m_barriers;
        std::vector<BarrierBatch> m_passBarriers; // 패스(선언 번호)마다
        BarrierBatch m_finalBarriers;
        std::vector<ResourceHandle> m_discards;
        std::vector<BarrierBatch> m_passDiscards; // 패스(선언 번호)마다, m_discards 안의 범위
        bool m_hasTransientMemory = false;        // Compile(allocator)로 transient를 붙였다
        bool m_splitBarriers = false;             // SetSplitBarriers (결정 0036)

        // 소유 스레드 (0이면 검사하지 않는다). 위반한 스레드도 읽으므로 atomic이다.
        std::atomic<uint32_t> m_ownerThread{ 0 };
        OwnerViolationHandler m_ownerViolation = nullptr;

        // 컴파일 작업 배열 (프레임 사이에 capacity를 유지한다)
        struct ReaderNode
        {
            uint32_t pass;
            uint32_t next;
        };
        std::vector<uint32_t> m_lastWriter;  // 서브리소스마다
        std::vector<uint32_t> m_readerHead;  // 서브리소스마다, 마지막 쓰기 뒤의 읽은 패스 목록
        std::vector<ReaderNode> m_readerNodes;
        std::vector<uint32_t> m_touchPass;   // 서브리소스마다, 마지막으로 다룬 패스 (한 패스 안 충돌 검사)
        std::vector<Access> m_touchAccess;
        std::vector<uint32_t> m_edgeStampTo; // 패스마다, 이 패스에서 나가는 간선을 마지막으로 만든 to 패스
        std::vector<uint32_t> m_edgeStampIndex;
        std::vector<uint8_t> m_root;

        // 배리어 계산 작업 배열
        struct Touch
        {
            uint32_t subresource; // 그래프 전체 번호 (subresourceBase + D3D12 번호)
            uint32_t resource;
            Access access;        // 이 패스가 이 서브리소스에 쓴 접근의 합
            Access runAccess;     // 읽기 run의 첫 Touch에만: 쓰기 뒤 이어지는 읽기 패스들의 접근 합
            uint32_t run;         // 읽기면 그 run의 첫 Touch 번호, 쓰기면 kInvalidIndex
            // 읽기 run의 첫 Touch에만: run 상태에 더하는 비트. import한 리소스의 마지막 읽기 run에 final 읽기 상태를 미리 합쳐
            // 그래프 끝 전이를 없앤다 (run의 읽기 비트가 final에 다 들어 있을 때만).
            D3D12_RESOURCE_STATES runExtra = D3D12_RESOURCE_STATE_COMMON;
        };
        struct PendingTransition
        {
            uint32_t resource;
            uint32_t subresource; // 리소스 안의 D3D12 번호
            D3D12_RESOURCE_STATES before;
            D3D12_RESOURCE_STATES after;
            uint32_t beginPosition = kInvalidIndex; // split barrier의 BEGIN_ONLY 위치 (나누지 않으면 kInvalidIndex)
        };
        struct SplitBegin
        {
            uint32_t position;    // 실행 순서 위치. 그 패스 배치의 끝에 넣는다
            BarrierRecord record;
        };
        D3D12_RESOURCE_STATES TouchState(const Touch& touch) const;
        std::vector<Touch> m_touches;
        std::vector<uint32_t> m_touchBegin;          // 실행 순서 위치마다 (+1)
        std::vector<uint32_t> m_subTouch;            // 서브리소스마다, 지금 패스에서의 Touch 번호 (도장: m_touchPass)
        std::vector<uint32_t> m_runHead;             // 서브리소스마다, 지금 읽기 run의 첫 Touch
        std::vector<D3D12_RESOURCE_STATES> m_subState;
        std::vector<uint8_t> m_subUsed;              // 서브리소스마다, 앞 패스가 이미 썼나 (0 아직, 1 읽기, 2 쓰기. 첫 사용의 UAV 배리어를 막는다)
        std::vector<uint32_t> m_uavStamp;            // 리소스마다, UAV 배리어를 넣은 마지막 패스
        std::vector<uint8_t> m_resourceStarted;      // 리소스마다, transient의 시작 상태를 정했나
        std::vector<PendingTransition> m_pending;
        std::vector<uint32_t> m_lastTouchPosition;   // 서브리소스마다, 마지막으로 쓴 패스의 실행 순서 위치 (split barrier)
        std::vector<SplitBegin> m_splitBegins;
        std::vector<BarrierRecord> m_barrierRebuild; // PlaceSplitBegins 작업 배열
        std::vector<D3D12_RESOURCE_BARRIER> m_barrierScratch;

        // transient 메모리 작업 배열
        std::vector<TransientRequest> m_transientRequests;
        std::vector<TransientAllocation> m_transientAllocations;
        std::vector<uint32_t> m_transientResources;  // 요청 번호 → 리소스 번호
        std::vector<uint32_t> m_activationBegin;     // 실행 순서 위치마다 (+1), m_activations 안의 범위
        std::vector<uint32_t> m_activations;         // 위치별로 모은, 그 위치에서 활성화하는 리소스 번호
        std::vector<uint8_t> m_deactivated;          // 리소스마다

    };

    template <typename F>
    PassBuilder& PassBuilder::Execute(F&& function)
    {
        using Closure = std::decay_t<F>;
        static_assert(std::is_invocable_v<Closure&, ID3D12GraphicsCommandList*>,
            "실행 람다는 void(ID3D12GraphicsCommandList*) 모양이어야 한다");
        if (!m_graph->CheckDeclarable(m_pass, "Execute"))
        {
            return *this;
        }
        void* memory = m_graph->m_arena.Allocate(sizeof(Closure), alignof(Closure));
        Closure* closure = new (memory) Closure(std::forward<F>(function));
        ExecuteThunk thunk;
        thunk.closure = closure;
        thunk.invoke = [](void* c, ID3D12GraphicsCommandList* list) { (*static_cast<Closure*>(c))(list); };
        if constexpr (!std::is_trivially_destructible_v<Closure>)
        {
            thunk.destroy = [](void* c) { static_cast<Closure*>(c)->~Closure(); };
        }
        m_graph->SetExecute(m_pass, thunk);
        return *this;
    }
}
