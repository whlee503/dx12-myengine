#pragma once

// render graph의 기본 타입: 핸들, 접근(용도), 서브리소스 범위, 리소스 desc, 오류 코드.
// 설계: docs/decisions/0026-pass-declaration-and-order.md
//
// d3d12 계열 헤더는 RHI/RHICommon.h를 통해서만 포함한다 (DirectX-Headers 판).
#include "RHI/RHICommon.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace RG
{
    inline constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;

    // 그래프 안의 리소스 하나. 그래프를 Reset하면 무효가 된다 (프레임마다 다시 만든다).
    struct ResourceHandle
    {
        uint32_t index = kInvalidIndex;

        constexpr bool IsValid() const { return index != kInvalidIndex; }
        friend constexpr bool operator==(const ResourceHandle&, const ResourceHandle&) = default;
    };

    // 그래프 안의 패스 하나. 값은 선언 순서다.
    struct PassHandle
    {
        uint32_t index = kInvalidIndex;

        constexpr bool IsValid() const { return index != kInvalidIndex; }
        friend constexpr bool operator==(const PassHandle&, const PassHandle&) = default;
    };

    // 패스가 리소스를 어떻게 쓰나. legacy 리소스 상태 하나에 대응한다 (ToResourceState, 결정 0027).
    // 읽기 전용 접근은 한 선언에 여러 개를 OR로 묶을 수 있다 (예: DepthRead | SrvPixel).
    // 쓰기 접근(UAV 포함, 읽기-쓰기)은 한 선언에 하나만 쓴다.
    enum class Access : uint32_t
    {
        None = 0,

        // 읽기 전용
        SrvPixel = 1u << 0,      // PIXEL_SHADER_RESOURCE
        SrvNonPixel = 1u << 1,   // NON_PIXEL_SHADER_RESOURCE (compute, VS 등)
        DepthRead = 1u << 2,     // DEPTH_READ (깊이 테스트만, 쓰지 않음)
        CopySrc = 1u << 3,       // COPY_SOURCE
        IndirectArgs = 1u << 4,  // INDIRECT_ARGUMENT
        VertexOrConstant = 1u << 5, // VERTEX_AND_CONSTANT_BUFFER
        IndexBuffer = 1u << 6,   // INDEX_BUFFER
        // 가속 구조를 읽는다: RayQuery/TraceRay의 TLAS, TLAS 빌드 입력의 BLAS (M6-2, 결정 0044).
        AccelerationStructureRead = 1u << 7,  // RAYTRACING_ACCELERATION_STRUCTURE

        // 쓰기 (이전 내용을 읽을 수 있다고 본다: 읽기-수정-쓰기)
        Uav = 1u << 8,           // UNORDERED_ACCESS
        RenderTarget = 1u << 9,  // RENDER_TARGET
        DepthWrite = 1u << 10,   // DEPTH_WRITE
        CopyDst = 1u << 11,      // COPY_DEST
        // 가속 구조 빌드·갱신의 대상 (BuildRaytracingAccelerationStructure의 Dest, refit의 Source도 같은 버퍼). M6-2, 결정 0044.
        AccelerationStructureBuild = 1u << 12, // RAYTRACING_ACCELERATION_STRUCTURE
    };

    constexpr Access operator|(Access a, Access b) { return static_cast<Access>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b)); }
    constexpr Access operator&(Access a, Access b) { return static_cast<Access>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b)); }
    constexpr Access& operator|=(Access& a, Access b) { return a = a | b; }
    constexpr Access operator~(Access a) { return static_cast<Access>(~static_cast<uint32_t>(a)); }

    inline constexpr Access kReadAccessMask = Access::SrvPixel | Access::SrvNonPixel | Access::DepthRead | Access::CopySrc
        | Access::IndirectArgs | Access::VertexOrConstant | Access::IndexBuffer | Access::AccelerationStructureRead;
    inline constexpr Access kWriteAccessMask = Access::Uav | Access::RenderTarget | Access::DepthWrite | Access::CopyDst
        | Access::AccelerationStructureBuild;

    // 가속 구조 접근 (결정 0044). 가속 구조 버퍼는 만들 때부터 RAYTRACING_ACCELERATION_STRUCTURE 상태이고 바뀌지 않는다.
    // 그래서 전이 대상이 아니고, 빌드(쓰기)와 사용(읽기) 사이, 빌드와 빌드 사이에는 UAV 배리어로 순서를 잡는다.
    // - 다른 접근 비트와 한 선언에 묶지 않는다 (RAYTRACING_ACCELERATION_STRUCTURE는 다른 상태와 OR할 수 없다).
    // - import한 버퍼에만 쓴다. ImportState는 Keep(RAYTRACING_ACCELERATION_STRUCTURE)이어야 한다 (transient 가속 구조는 없다).
    inline constexpr Access kAccelerationStructureAccessMask = Access::AccelerationStructureRead | Access::AccelerationStructureBuild;

    constexpr bool Any(Access a) { return a != Access::None; }
    constexpr bool HasWrite(Access a) { return Any(a & kWriteAccessMask); }
    constexpr bool IsAccelerationStructureAccess(Access a) { return Any(a & kAccelerationStructureAccessMask); }
    // 읽기 선언에 쓸 수 있는가: 읽기 비트만 있고 하나 이상.
    constexpr bool IsReadOnlyAccess(Access a) { return Any(a) && !Any(a & ~kReadAccessMask); }
    // 쓰기 선언에 쓸 수 있는가: 쓰기 비트 정확히 하나, 다른 비트 없음.
    constexpr bool IsSingleWriteAccess(Access a)
    {
        const uint32_t bits = static_cast<uint32_t>(a);
        return Any(a) && !Any(a & ~kWriteAccessMask) && (bits & (bits - 1)) == 0;
    }

    // "SrvPixel|DepthRead" 형태. None은 "None".
    std::string AccessToString(Access access);

    // --- legacy 리소스 상태 (결정 0027) -------------------------------------------------

    // 접근 → legacy 상태. 읽기 비트 여럿은 상태 비트의 OR(읽기 상태끼리는 합칠 수 있다). 쓰기는 비트 하나.
    // None은 COMMON.
    D3D12_RESOURCE_STATES ToResourceState(Access access);

    // 읽기 전용 상태 비트. 이 비트만 있는 상태(COMMON 제외)끼리는 OR로 합친 한 상태로 둘 수 있다.
    inline constexpr uint32_t kReadOnlyStateBits = static_cast<uint32_t>(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER)
        | static_cast<uint32_t>(D3D12_RESOURCE_STATE_INDEX_BUFFER) | static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
        | static_cast<uint32_t>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) | static_cast<uint32_t>(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)
        | static_cast<uint32_t>(D3D12_RESOURCE_STATE_COPY_SOURCE) | static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_READ);

    constexpr bool IsReadOnlyState(D3D12_RESOURCE_STATES state)
    {
        const uint32_t bits = static_cast<uint32_t>(state);
        return bits != 0 && (bits & ~kReadOnlyStateBits) == 0;
    }

    // a가 b의 상태 비트를 모두 가진다 (읽기 상태가 이미 필요한 읽기를 덮는지).
    constexpr bool StateContains(D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
    {
        return (static_cast<uint32_t>(a) & static_cast<uint32_t>(b)) == static_cast<uint32_t>(b);
    }

    // "RENDER_TARGET", "PIXEL_SHADER_RESOURCE|NON_PIXEL_SHADER_RESOURCE" 형태 (로그, 테스트 메시지).
    // 0은 "COMMON"(= PRESENT).
    std::string ResourceStateToString(D3D12_RESOURCE_STATES state);

    // import한 리소스의 그래프 시작 상태와 끝 상태. 그래프는 끝에서 리소스를 final로 돌려놓는다.
    // 기본은 COMMON → COMMON. 그래프 밖에서 상태가 고정된 리소스는 Keep(그 상태)로 준다.
    // back buffer는 Keep(PRESENT), readback 버퍼는 Keep(COPY_DEST), 씬 텍스처(로드 그래프)는 {COPY_DEST, NON_PIXEL|PIXEL}.
    struct ImportState
    {
        D3D12_RESOURCE_STATES initial = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES final = D3D12_RESOURCE_STATE_COMMON;

        static constexpr ImportState Keep(D3D12_RESOURCE_STATES state) { return { state, state }; }
    };

    enum class BarrierType : uint8_t
    {
        Transition,
        Uav,
        // transient 메모리를 다른 리소스가 쓰기 시작한다 (legacy D3D12_RESOURCE_BARRIER_TYPE_ALIASING, 결정 0028).
        // resource가 이 메모리를 쓰기 시작하는 리소스(after), aliasBefore가 앞서 쓰던 리소스다 (무효면 NULL: 어느 리소스든).
        Aliasing,
    };

    // split barrier (결정 0036). Transition에만 쓴다. Begin(BEGIN_ONLY)은 그 서브리소스의 앞 사용 바로 뒤 패스의 배치에,
    // End(END_ONLY)는 다음 사용 패스(또는 그래프 끝)의 배치에 들어간다. 둘은 before, after, subresource가 같다.
    enum class BarrierSplit : uint8_t
    {
        None,
        Begin,
        End,
    };

    // 컴파일이 만든 배리어 하나. Execute가 D3D12_RESOURCE_BARRIER로 바꿔 패스 앞에서 한 번에 넣는다.
    // subresource가 D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES면 리소스 전체 (모든 서브리소스가 같은 전이일 때 하나로 묶는다).
    struct BarrierRecord
    {
        BarrierType type = BarrierType::Transition;
        BarrierSplit split = BarrierSplit::None;
        ResourceHandle resource;
        uint32_t subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        D3D12_RESOURCE_STATES before = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES after = D3D12_RESOURCE_STATE_COMMON;
        ResourceHandle aliasBefore; // Aliasing만
    };

    // 한 번의 ResourceBarrier 호출로 넣는 배리어 범위 (BarrierRecord 배열 안).
    struct BarrierBatch
    {
        uint32_t begin = 0;
        uint32_t count = 0;
    };

    // 밉과 배열 슬라이스 범위. 기본값은 리소스 전체다. 선언할 때 리소스 크기로 풀어 둔다.
    struct SubresourceRange
    {
        static constexpr uint16_t kAll = 0xFFFF;

        uint16_t firstMip = 0;
        uint16_t mipCount = kAll;
        uint16_t firstSlice = 0;
        uint16_t sliceCount = kAll;

        static constexpr SubresourceRange All() { return {}; }
        static constexpr SubresourceRange Mip(uint16_t mip) { return { mip, 1, 0, kAll }; }
        static constexpr SubresourceRange Mips(uint16_t first, uint16_t count) { return { first, count, 0, kAll }; }

        friend constexpr bool operator==(const SubresourceRange&, const SubresourceRange&) = default;
    };

    enum class ResourceType : uint8_t
    {
        Texture,
        Buffer,
    };

    // 렌더 타깃과 깊이의 최적화 clear 값 (transient를 만들 때 D3D12_CLEAR_VALUE로 넘긴다). 같은 값으로 Clear해야 빠른 경로를 탄다.
    struct ClearValue
    {
        bool valid = false;
        float color[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        float depth = 1.0f;
        uint8_t stencil = 0;

        static ClearValue Color(float r, float g, float b, float a) { return { true, { r, g, b, a }, 1.0f, 0 }; }
        static ClearValue Depth(float depth, uint8_t stencil = 0) { return { true, { 0.0f, 0.0f, 0.0f, 0.0f }, depth, stencil }; }
    };

    // 2D 텍스처 (배열 포함). 3D와 큐브는 필요할 때 넣는다.
    struct TextureDesc
    {
        uint32_t width = 1;
        uint32_t height = 1;
        uint16_t arraySize = 1;
        uint16_t mipLevels = 1;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        uint32_t sampleCount = 1;
        // transient만. 렌더 타깃이나 깊이로 쓰면 주는 것이 좋다 (없으면 D3D12 debug layer가 Clear마다 경고한다).
        ClearValue clear;
    };

    struct BufferDesc
    {
        uint64_t size = 0;
    };

    struct ResourceDesc
    {
        ResourceType type = ResourceType::Texture;
        TextureDesc texture;
        BufferDesc buffer;

        uint32_t MipCount() const { return type == ResourceType::Texture ? texture.mipLevels : 1u; }
        uint32_t SliceCount() const { return type == ResourceType::Texture ? texture.arraySize : 1u; }
        uint32_t SubresourceCount() const { return MipCount() * SliceCount(); }
    };

    // 패스가 기록하는 큐 작업 종류. 지금은 시각화와 M4-2의 구간 이름에만 쓴다 (리스트는 direct 하나).
    enum class PassType : uint8_t
    {
        Raster,
        Compute,
        Copy,
    };

    enum class PassFlags : uint32_t
    {
        None = 0,
        // 출력에 기여하지 않아도 culling하지 않는다 (readback, 통계 쿼리 같은 그래프 밖 부수 효과).
        NeverCull = 1u << 0,
    };

    constexpr PassFlags operator|(PassFlags a, PassFlags b) { return static_cast<PassFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b)); }
    constexpr bool HasFlag(PassFlags flags, PassFlags flag) { return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(flag)) != 0; }

    // 의존 간선 종류. 컴파일이 선언 순서로 패스를 훑으며 서브리소스마다 만든다.
    enum class EdgeKind : uint8_t
    {
        ReadAfterWrite,  // 앞 패스가 쓴 것을 읽는다 (데이터 의존)
        WriteAfterWrite, // 앞 패스가 쓴 것에 덧쓴다. 쓰기는 읽기-수정-쓰기로 보므로 데이터 의존이다
        WriteAfterRead,  // 앞 패스가 읽은 뒤에 쓴다 (순서만, culling에서 앞 패스를 살리지 않는다)
    };

    constexpr bool IsDataEdge(EdgeKind kind) { return kind != EdgeKind::WriteAfterRead; }
    const char* EdgeKindName(EdgeKind kind);

    struct Edge
    {
        PassHandle from;
        PassHandle to;
        EdgeKind kind = EdgeKind::ReadAfterWrite;
        // 이 간선을 처음 만든 리소스 (같은 두 패스 사이에 리소스가 여럿이면 가장 강한 종류의 첫 리소스).
        ResourceHandle resource;
    };

    enum class ErrorCode : uint8_t
    {
        InvalidHandle,          // 범위 밖 핸들 (다른 그래프나 Reset 전 프레임의 핸들)
        InvalidSubresource,     // 밉/슬라이스 범위가 리소스 밖
        InvalidAccess,          // Read에 쓰기 접근, Write에 읽기 접근이나 쓰기 비트 여럿
        DeclarationOutOfOrder,  // 마지막으로 추가한 패스가 아닌 패스에 선언을 덧붙임
        GraphAlreadyCompiled,   // Compile 뒤에 선언을 바꿈 (Reset으로 새 프레임을 시작한다)
        DuplicateExecute,       // 실행 람다를 두 번 붙임
        ReadBeforeWrite,        // 어느 패스도 쓰지 않은 transient 서브리소스를 읽음
        ConflictingAccessInPass,// 한 패스가 같은 서브리소스를 쓰면서 다른 접근으로도 씀 (자기 순환)
        ExportNotWritten,       // 내보내는 transient를 어느 패스도 쓰지 않음
        TransientAllocationFailed, // transient 힙이나 리소스를 만들지 못함 (Compile(allocator))
        // 가속 구조 접근을 다른 접근과 묶거나, transient·텍스처·Keep(RAYTRACING_ACCELERATION_STRUCTURE)이 아닌 import에 씀 (결정 0044)
        InvalidAccelerationStructureUsage,
    };

    const char* ErrorCodeName(ErrorCode code);

    struct GraphError
    {
        ErrorCode code = ErrorCode::InvalidHandle;
        PassHandle pass;
        ResourceHandle resource;
        std::string message;
    };
}
