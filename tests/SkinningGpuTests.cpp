// GPU compute 스키닝(shaders/Skinning.hlsl, SkinningPass) 결과를 CPU 기준 구현(Anim::SkinVertices, 결정 0069)과 비교한다
// (M10-2, 결정 0070). 렌더러가 쓰는 것과 같은 SkinningPass와 .cso로 dispatch하고 readback으로 읽는다.
//
// 기준: CPU 기준 구현이 같은 바인드 정점·관절 영향·팔레트로 낸 Asset::Vertex. 영향은 GPU에도 24 B 원본 그대로 올린다
// (양자화 없음, 결정 0070). 그래서 차이는 float 연산 순서(GPU의 곱셈-덧셈 합치기, rsqrt 근사)에서만 온다.
//
// 허용 오차 (관측값은 결정 0070과 검사 기록에 적는다)
//   위치: 1e-5 m (Mannequiny 키 약 1.8 m에서 float 상대 오차 약 6e-6에 해당. 관측 최대 1e-6대)
//   노멀·탄젠트: 단위 벡터 성분 차이 1e-4 (normalize의 rsqrt 근사. 관측 최대 1e-6~1e-5대). 탄젠트 w(손잡이)와 uv는 같아야 한다.
//
// 장치: 하드웨어 어댑터, 없으면 WARP. 둘 다 없으면 건너뛴다. Mannequiny 검사는 assets/external/Mannequiny가 없으면 건너뛴다.

#include "Anim/Skeleton.h"
#include "Anim/Skinning.h"
#include "Asset/GltfLoader.h"
#include "Renderer/SkinningPass.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <dxgi1_6.h>

namespace
{
    using RHI::ComPtr;

    constexpr float kPositionTol = 1e-5f;
    constexpr float kDirectionTol = 1e-4f;

    struct Gpu
    {
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> fence;
        HANDLE event = nullptr;
        uint64_t fenceValue = 0;
        bool warp = false;

        ~Gpu()
        {
            if (event != nullptr)
            {
                CloseHandle(event);
            }
        }

        bool Create()
        {
            if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))))
            {
                ComPtr<IDXGIFactory4> factory;
                ComPtr<IDXGIAdapter> adapter;
                if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))
                    || FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))))
                {
                    return false;
                }
                warp = true;
            }
            D3D12_COMMAND_QUEUE_DESC queueDesc{};
            queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            return SUCCEEDED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)))
                && SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
                && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))
                && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))
                && (event = CreateEventW(nullptr, FALSE, FALSE, nullptr)) != nullptr;
        }

        ComPtr<ID3D12Resource> Buffer(uint64_t bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
            D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
        {
            const CD3DX12_HEAP_PROPERTIES properties(heap);
            const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(std::max<uint64_t>(bytes, 256), flags);
            ComPtr<ID3D12Resource> resource;
            if (FAILED(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource))))
            {
                return nullptr;
            }
            return resource;
        }

        ComPtr<ID3D12Resource> Upload(const void* data, uint64_t bytes)
        {
            ComPtr<ID3D12Resource> resource = Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            void* mapped = nullptr;
            if (resource && SUCCEEDED(resource->Map(0, nullptr, &mapped)))
            {
                std::memcpy(mapped, data, bytes);
                resource->Unmap(0, nullptr);
            }
            return resource;
        }

        void SubmitAndWait()
        {
            list->Close();
            ID3D12CommandList* lists[] = { list.Get() };
            queue->ExecuteCommandLists(1, lists);
            queue->Signal(fence.Get(), ++fenceValue);
            fence->SetEventOnCompletion(fenceValue, event);
            WaitForSingleObject(event, INFINITE);
            allocator->Reset();
            list->Reset(allocator.Get(), nullptr);
        }
    };

    // GPU로 스키닝한 정점들. 업로드 힙 입력을 루트 SRV로 읽고 DEFAULT 출력에 쓴 뒤 readback으로 복사한다.
    std::vector<Asset::Vertex> SkinOnGpu(Gpu& gpu, const SkinningPass& pass, std::span<const Asset::Vertex> bind,
        std::span<const Asset::SkinVertex> influences, std::span<const Math::Mat4> palette)
    {
        const uint64_t vertexBytes = bind.size_bytes();
        const ComPtr<ID3D12Resource> bindBuffer = gpu.Upload(bind.data(), vertexBytes);
        const ComPtr<ID3D12Resource> influenceBuffer = gpu.Upload(influences.data(), influences.size_bytes());
        const ComPtr<ID3D12Resource> paletteBuffer = gpu.Upload(palette.data(), palette.size_bytes());
        const ComPtr<ID3D12Resource> output =
            gpu.Buffer(vertexBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        const ComPtr<ID3D12Resource> readback = gpu.Buffer(vertexBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        REQUIRE((bindBuffer && influenceBuffer && paletteBuffer && output && readback));

        SkinningPass::Job job;
        job.bindVertices = bindBuffer->GetGPUVirtualAddress();
        job.influences = influenceBuffer->GetGPUVirtualAddress();
        job.palette = paletteBuffer->GetGPUVirtualAddress();
        job.output = output->GetGPUVirtualAddress();
        job.vertexCount = static_cast<uint32_t>(bind.size());
        job.jointCount = static_cast<uint32_t>(palette.size());
        pass.Bind(gpu.list.Get());
        pass.Dispatch(gpu.list.Get(), job);
        const D3D12_RESOURCE_BARRIER barrier =
            CD3DX12_RESOURCE_BARRIER::Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.list->ResourceBarrier(1, &barrier);
        gpu.list->CopyBufferRegion(readback.Get(), 0, output.Get(), 0, vertexBytes);
        gpu.SubmitAndWait();

        std::vector<Asset::Vertex> result(bind.size());
        void* mapped = nullptr;
        const D3D12_RANGE range{ 0, static_cast<SIZE_T>(vertexBytes) };
        REQUIRE(SUCCEEDED(readback->Map(0, &range, &mapped)));
        std::memcpy(result.data(), mapped, vertexBytes);
        const D3D12_RANGE written{ 0, 0 };
        readback->Unmap(0, &written);
        return result;
    }

    struct Difference
    {
        float position = 0.0f;
        float normal = 0.0f;
        float tangent = 0.0f;
        uint32_t handednessMismatches = 0;
        uint32_t uvMismatches = 0;

        void Add(const Asset::Vertex& a, const Asset::Vertex& b)
        {
            for (int i = 0; i < 3; ++i)
            {
                position = std::max(position, std::fabs(a.position[i] - b.position[i]));
                normal = std::max(normal, std::fabs(a.normal[i] - b.normal[i]));
                tangent = std::max(tangent, std::fabs(a.tangent[i] - b.tangent[i]));
            }
            handednessMismatches += a.tangent[3] != b.tangent[3] ? 1u : 0u;
            uvMismatches += (a.uv[0] != b.uv[0] || a.uv[1] != b.uv[1]) ? 1u : 0u;
        }
    };

    Difference Compare(std::span<const Asset::Vertex> gpu, std::span<const Asset::Vertex> cpu)
    {
        Difference difference;
        for (size_t i = 0; i < gpu.size(); ++i)
        {
            difference.Add(gpu[i], cpu[i]);
        }
        return difference;
    }

    bool CreateGpu(Gpu& gpu, SkinningPass& pass)
    {
        if (!gpu.Create())
        {
            MESSAGE("D3D12 장치(하드웨어, WARP)를 만들지 못해 건너뛴다");
            return false;
        }
        REQUIRE(pass.Initialize(gpu.device.Get()));
        return true;
    }

    Math::Mat4 Affine(const Math::Vec3& r0, const Math::Vec3& r1, const Math::Vec3& r2, const Math::Vec3& t)
    {
        Math::Mat4 m = Math::Mat4::Identity();
        const Math::Vec3 rows[4] = { r0, r1, r2, t };
        for (int r = 0; r < 4; ++r)
        {
            m.m[r][0] = rows[r].x;
            m.m[r][1] = rows[r].y;
            m.m[r][2] = rows[r].z;
        }
        return m;
    }
}

TEST_CASE("Skinning GPU: hand-made palette matches the CPU reference (blend, mirror, zero weights)")
{
    Gpu gpu;
    SkinningPass pass;
    if (!CreateGpu(gpu, pass))
    {
        return;
    }
    // 관절 3개: 0 평행 이동, 1 Z축 90도 회전 + 비균등 스케일 (뼈 늘이기), 2 X축 거울상(det < 0).
    const Math::Mat4 palette[3] = {
        Affine({ 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1, 2, 3 }),
        Affine({ 0, 2.5f, 0 }, { -1, 0, 0 }, { 0, 0, 1 }, { 0.5f, 0, -1 }),
        Affine({ -1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 0 }),
    };
    std::vector<Asset::Vertex> bind(5);
    std::vector<Asset::SkinVertex> influences(5);
    for (size_t i = 0; i < bind.size(); ++i)
    {
        const float f = static_cast<float>(i);
        bind[i] = { { 0.1f * f, 1.0f - 0.2f * f, 0.3f }, { 0.0f, 0.6f, 0.8f }, { 1.0f, 0.0f, 0.0f, i % 2 == 0 ? 1.0f : -1.0f }, { f, 0.5f } };
    }
    influences[0] = { { 0, 0, 0, 0 }, { 1.0f, 0.0f, 0.0f, 0.0f } };
    influences[1] = { { 1, 0, 0, 0 }, { 1.0f, 0.0f, 0.0f, 0.0f } };
    influences[2] = { { 0, 1, 2, 0 }, { 0.25f, 0.5f, 0.25f, 0.0f } };
    influences[3] = { { 2, 0, 0, 0 }, { 1.0f, 0.0f, 0.0f, 0.0f } };     // 거울상: 탄젠트 w가 뒤집힌다
    influences[4] = { { 7, 9, 0, 0 }, { 0.0f, 0.0f, 0.0f, 0.0f } };     // 가중치 0: 바인드 정점 그대로 (관절 인덱스는 읽지 않는다)

    const std::vector<Asset::Vertex> result = SkinOnGpu(gpu, pass, bind, influences, palette);
    // CPU 기준 (가중치 0인 정점은 SkinVertices가 다루지 않으므로 바인드 정점이 기준이다: 렌더러의 CPU 경로도 같다).
    std::vector<Asset::Vertex> expected(bind.size());
    Anim::SkinVertices(std::span(bind).first(4), std::span(influences).first(4), palette, std::span(expected).first(4));
    expected[4] = bind[4];
    const Difference difference = Compare(result, expected);
    MESSAGE("hand-made (", std::string(gpu.warp ? "WARP" : "hardware"), "): position ", difference.position, " normal ", difference.normal,
        " tangent ", difference.tangent);
    CHECK(difference.position <= kPositionTol);
    CHECK(difference.normal <= kDirectionTol);
    CHECK(difference.tangent <= kDirectionTol);
    CHECK(difference.handednessMismatches == 0);
    CHECK(difference.uvMismatches == 0);
    CHECK(result[3].tangent[3] == -bind[3].tangent[3]);
    CHECK(std::memcmp(&result[4], &bind[4], sizeof(Asset::Vertex)) == 0);
}

TEST_CASE("Skinning GPU: Mannequiny clips match the CPU reference (skipped without assets/external/Mannequiny)")
{
    const std::filesystem::path path =
        std::filesystem::path(MYENGINE_SOURCE_DIR) / "assets/external/Mannequiny/mannequiny-0.3.0.glb";
    if (!std::filesystem::exists(path))
    {
        MESSAGE("Mannequiny가 없어 건너뛴다: tools/fetch-mannequiny.ps1");
        return;
    }
    Gpu gpu;
    SkinningPass pass;
    if (!CreateGpu(gpu, pass))
    {
        return;
    }
    Asset::Scene scene;
    Asset::GltfLoadStats stats;
    std::string error;
    Asset::GltfLoadOptions options;
    options.decodeImages = false;
    REQUIRE_MESSAGE(Asset::LoadGltfFile(path, options, scene, stats, error), error);
    Anim::Skeleton skeleton;
    REQUIRE_MESSAGE(Anim::BuildSkeleton(scene, 0, skeleton, error), error);
    REQUIRE(scene.skinVertices.size() == scene.vertices.size()); // 모든 primitive가 스킨드 (0068)

    std::vector<Math::Transform> local(skeleton.JointCount());
    std::vector<Math::Mat4> world(skeleton.JointCount());
    std::vector<Math::Mat4> palette(skeleton.JointCount());
    std::vector<Asset::Vertex> expected(scene.vertices.size());
    Difference total;
    uint32_t poses = 0;
    // 클립 10개 × 클립 길이 안 다섯 시각. 바인드 포즈도 하나.
    for (size_t c = 0; c <= scene.animations.size(); ++c)
    {
        const bool bindPose = c == scene.animations.size();
        const Anim::Clip clip = bindPose ? Anim::Clip{} : Anim::BuildClip(scene, scene.animations[c], skeleton);
        for (int s = 0; s < (bindPose ? 1 : 5); ++s)
        {
            if (bindPose)
            {
                Anim::BindPoseLocal(skeleton, local);
            }
            else
            {
                Anim::SampleClip(skeleton, clip, clip.startTime + clip.Duration() * (static_cast<float>(s) + 0.37f) / 5.0f, local);
            }
            Anim::ComputeJointWorlds(skeleton, local, world);
            Anim::ComputeSkinPalette(skeleton, world, palette);
            std::copy(scene.vertices.begin(), scene.vertices.end(), expected.begin());
            Anim::SkinMesh(scene, 0, palette, expected);
            const std::vector<Asset::Vertex> result = SkinOnGpu(gpu, pass, scene.vertices, scene.skinVertices, palette);
            const Difference difference = Compare(result, expected);
            total.position = std::max(total.position, difference.position);
            total.normal = std::max(total.normal, difference.normal);
            total.tangent = std::max(total.tangent, difference.tangent);
            total.handednessMismatches += difference.handednessMismatches;
            total.uvMismatches += difference.uvMismatches;
            ++poses;
        }
    }
    MESSAGE("Mannequiny ", poses, " poses (", std::string(gpu.warp ? "WARP" : "hardware"), "): max position ", total.position, " m, normal ",
        total.normal, ", tangent ", total.tangent);
    CHECK(total.position <= kPositionTol);
    CHECK(total.normal <= kDirectionTol);
    CHECK(total.tangent <= kDirectionTol);
    CHECK(total.handednessMismatches == 0);
    CHECK(total.uvMismatches == 0);
}
