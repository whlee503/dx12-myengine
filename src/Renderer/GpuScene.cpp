#include "Renderer/GpuScene.h"

#include "Asset/MipGen.h"
#include "Asset/SceneData.h"
#include "Core/Clock.h"
#include "Core/Log.h"
#include "Core/Text.h"
#include "RHI/CommandQueue.h"
#include "RHI/DeferredRelease.h"
#include "RHI/DescriptorHeap.h"
#include "RHI/PixEvents.h"
#include "Renderer/MipGenPass.h"
#include "Renderer/StagingUploader.h"
#include "RenderGraph/RenderGraph.h"
#include "RenderGraph/RenderGraphDot.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <thread>

namespace
{
    constexpr uint32_t kInvalidIndex = RHI::DescriptorHeap::kInvalidIndex;
    // 버퍼 복사를 나누는 크기. 버퍼 둘 방식에서 정점 버퍼(Sponza 8.8MiB)가 원본 버퍼 하나보다 클 수 있다.
    constexpr uint64_t kBufferChunkBytes = 4ull * 1024 * 1024;
    // 원본 버퍼 둘 방식의 최소 크기. 버퍼 하나에 가장 큰 복사 단위(텍스처 서브리소스 하나, 버퍼 조각 하나)가 들어가야 하므로
    // 실제 크기는 max(요청, 이 값, 가장 큰 복사 단위)다.
    constexpr uint64_t kMinStagingBufferBytes = 8ull * 1024 * 1024;

    uint64_t AlignUp(uint64_t value, uint64_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    // glTF 샘플러 → static sampler 번호 (MeshCommon.hlsli s0~s3, 결정 0018). 가장 가까운 것.
    // 반복 + 선형 → s0 (트라이리니어 wrap), 가장자리 고정 + 선형 → s2, 가장자리 고정 + 최근접 → s3.
    // 반복 + 최근접, 거울 반복은 맞는 것이 없어 s0으로 두고 센다.
    uint32_t SamplerSlot(const Asset::Scene& scene, const Asset::TextureRef& ref, uint32_t& approximated)
    {
        if (ref.texture < 0)
        {
            return 0;
        }
        const int32_t samplerIndex = scene.textures[static_cast<size_t>(ref.texture)].sampler;
        if (samplerIndex < 0)
        {
            return 0;
        }
        const Asset::Sampler& sampler = scene.samplers[static_cast<size_t>(samplerIndex)];
        const bool clamp = sampler.wrapU == Asset::Wrap::ClampToEdge && sampler.wrapV == Asset::Wrap::ClampToEdge;
        const bool repeat = sampler.wrapU == Asset::Wrap::Repeat && sampler.wrapV == Asset::Wrap::Repeat;
        const bool nearest = sampler.magFilter == Asset::Filter::Nearest;
        if (clamp)
        {
            return nearest ? 3u : 2u;
        }
        if (!repeat || nearest || !sampler.useMips)
        {
            ++approximated;
        }
        return 0;
    }

    uint32_t TextureIndex(const Asset::Scene& scene, const Asset::TextureRef& ref, const std::vector<uint32_t>& imageSrv)
    {
        if (ref.texture < 0)
        {
            return kInvalidIndex;
        }
        const int32_t image = scene.textures[static_cast<size_t>(ref.texture)].image;
        if (image < 0 || static_cast<size_t>(image) >= imageSrv.size())
        {
            return kInvalidIndex;
        }
        return imageSrv[static_cast<size_t>(image)];
    }

    // [0, count)을 threads개 스레드로 나눠 fn(i)를 부른다. 원소마다 일의 양이 비슷하지 않을 수 있어 하나씩 가져간다.
    template <typename Fn>
    void ParallelFor(uint32_t count, uint32_t threads, Fn&& fn)
    {
        threads = std::clamp(threads, 1u, std::max(count, 1u));
        std::atomic<uint32_t> next{ 0 };
        const auto worker = [&]
        {
            for (uint32_t i = next.fetch_add(1); i < count; i = next.fetch_add(1))
            {
                fn(i);
            }
        };
        std::vector<std::thread> pool;
        pool.reserve(threads - 1);
        for (uint32_t t = 1; t < threads; ++t)
        {
            pool.emplace_back(worker);
        }
        worker();
        for (std::thread& thread : pool)
        {
            thread.join();
        }
    }
}

const char* MipGenerationName(MipGeneration mode)
{
    switch (mode)
    {
    case MipGeneration::None: return "none";
    case MipGeneration::Cpu: return "cpu";
    case MipGeneration::Gpu: return "gpu";
    }
    return "?";
}

bool ParseMipGeneration(std::wstring_view name, MipGeneration& out)
{
    if (name == L"none") { out = MipGeneration::None; return true; }
    if (name == L"cpu") { out = MipGeneration::Cpu; return true; }
    if (name == L"gpu") { out = MipGeneration::Gpu; return true; }
    return false;
}

GpuScene::~GpuScene()
{
    if (m_vertexBuffer || m_indexBuffer || m_materialBuffer || !m_textures.empty())
    {
        // 지연 삭제 큐를 거치지 않고 파괴된다. Renderer는 ReleaseTo를 먼저 부른다.
        Log::Warning("GpuScene destroyed without ReleaseTo ({} textures)", m_textures.size());
    }
}

bool GpuScene::Upload(const Context& context, const Asset::Scene& scene, const SceneUploadOptions& options, SceneUploadStats& stats)
{
    const int64_t start = Clock::Now();
    RHI::GpuAllocator& allocator = *context.allocator;
    RHI::DescriptorHeap& heap = *context.bindlessHeap;
    stats = {};
    {
        const RHI::GpuAllocator::MemoryStats memory = allocator.GetMemoryStats();
        stats.localBefore = memory.localUsageBytes;
        stats.nonLocalBefore = memory.nonLocalUsageBytes;
    }
    const uint32_t descriptorsBefore = heap.GetStats().allocator.live;

    // CPU 밉 (Cpu 모드). 텍스처마다 밉 1..n을 만든다. 업로드 전에 모두 끝낸다.
    const size_t imageCount = scene.images.size();
    std::vector<Asset::MipChain> cpuMips(options.mips == MipGeneration::Cpu ? imageCount : 0);
    if (options.mips == MipGeneration::Cpu)
    {
        const int64_t mipStart = Clock::Now();
        stats.cpuMipThreads = options.cpuMipThreads != 0 ? options.cpuMipThreads : std::max(1u, std::thread::hardware_concurrency());
        ParallelFor(static_cast<uint32_t>(imageCount), stats.cpuMipThreads, [&](uint32_t i)
        {
            const Asset::Image& image = scene.images[i];
            if (!image.pixels.empty())
            {
                Asset::GenerateMipChain(image.pixels.data(), image.width, image.height, image.srgb, cpuMips[i]);
            }
        });
        stats.cpuMipMs = Clock::ToMilliseconds(Clock::Now() - mipStart);
    }

    // 리소스 생성.
    const int64_t createStart = Clock::Now();
    const uint64_t vertexBytes = scene.vertices.size() * sizeof(Asset::Vertex);
    const uint64_t indexBytes = scene.indices.size() * sizeof(uint32_t);
    if (vertexBytes == 0 || indexBytes == 0)
    {
        Log::Error("Scene has no vertices or indices");
        return false;
    }
    m_vertexBuffer = allocator.CreateBuffer(vertexBytes, D3D12_HEAP_TYPE_DEFAULT, L"Scene.VB");
    m_indexBuffer = allocator.CreateBuffer(indexBytes, D3D12_HEAP_TYPE_DEFAULT, L"Scene.IB");
    if (!m_vertexBuffer || !m_indexBuffer)
    {
        return false;
    }
    stats.bufferAllocatedBytes += m_vertexBuffer.AllocatedBytes() + m_indexBuffer.AllocatedBytes();

    struct TexturePlan
    {
        uint32_t mipCount = 0;
        uint32_t uploadSubresources = 0; // 원본에서 복사할 밉 수 (Cpu면 전부, 아니면 1)
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[16]{};
        uint32_t rows[16]{};
        uint64_t uploadBytes = 0;
    };
    std::vector<TexturePlan> plans(imageCount);
    std::vector<uint32_t> imageSrv(imageCount, kInvalidIndex);
    m_textures.resize(imageCount);
    uint64_t stagingTotal = 0;
    uint64_t largestCopy = 0;
    const auto planBytes = [&](uint64_t bytes, uint64_t alignment)
    {
        stagingTotal = AlignUp(stagingTotal, alignment) + bytes;
        largestCopy = std::max(largestCopy, bytes);
    };
    for (uint64_t offset = 0; offset < vertexBytes; offset += kBufferChunkBytes) planBytes(std::min(kBufferChunkBytes, vertexBytes - offset), 16);
    for (uint64_t offset = 0; offset < indexBytes; offset += kBufferChunkBytes) planBytes(std::min(kBufferChunkBytes, indexBytes - offset), 16);

    for (size_t i = 0; i < imageCount; ++i)
    {
        const Asset::Image& image = scene.images[i];
        if (image.pixels.empty() || image.format != Asset::PixelFormat::RGBA8)
        {
            Log::Warning("Scene image {} ({}) has no RGBA8 pixels, materials will skip it", i, image.name);
            continue;
        }
        TexturePlan& plan = plans[i];
        plan.mipCount = options.mips == MipGeneration::None ? 1u : Asset::MipCount(image.width, image.height);
        if (plan.mipCount > std::size(plan.footprints))
        {
            Log::Error("Scene image {} is too large ({}x{})", i, image.width, image.height);
            return false;
        }
        plan.uploadSubresources = options.mips == MipGeneration::Cpu ? plan.mipCount : 1u;
        const bool gpuMips = options.mips == MipGeneration::Gpu && plan.mipCount > 1;

        // GPU 밉: UAV가 필요하다. sRGB 텍스처는 UAV를 _SRGB로 열 수 없으므로 TYPELESS로 만들고 뷰마다 포맷을 정한다.
        D3D12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(
            gpuMips && image.srgb ? DXGI_FORMAT_R8G8B8A8_TYPELESS
                : (image.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM),
            image.width, image.height, 1, static_cast<UINT16>(plan.mipCount));
        if (gpuMips)
        {
            desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        const std::wstring name = L"SceneTexture" + std::to_wstring(i);
        GpuTexture& texture = m_textures[i];
        texture.resource = allocator.CreateTexture(desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, name.c_str());
        if (!texture.resource)
        {
            return false;
        }
        texture.srv = heap.CreateTexture2DSrv(texture.resource.Get(),
            image.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM, plan.mipCount);
        imageSrv[i] = texture.srv;
        stats.textureAllocatedBytes += texture.resource.AllocatedBytes();
        stats.committedTextures += texture.resource.IsCommitted() ? 1u : 0u;
        ++stats.textures;
        stats.mipLevels += plan.mipCount;

        context.device->GetCopyableFootprints(&desc, 0, plan.uploadSubresources, 0, plan.footprints, plan.rows, nullptr, nullptr);
        for (uint32_t mip = 0; mip < plan.uploadSubresources; ++mip)
        {
            const uint64_t bytes = static_cast<uint64_t>(plan.footprints[mip].Footprint.RowPitch) * plan.rows[mip];
            plan.uploadBytes += bytes;
            planBytes(bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        }
        for (uint32_t mip = 0; mip < plan.mipCount; ++mip)
        {
            stats.texturePixelBytes += static_cast<uint64_t>(std::max(1u, image.width >> mip)) * std::max(1u, image.height >> mip) * 4;
        }
    }

    // 머티리얼 버퍼. scene.materials 뒤에 기본 머티리얼(primitive.material == -1) 하나.
    std::vector<MaterialData> materials;
    materials.reserve(scene.materials.size() + 1);
    uint32_t approximatedSamplers = 0;
    for (const Asset::Material& source : scene.materials)
    {
        MaterialData m{};
        std::memcpy(m.baseColorFactor, source.baseColorFactor, sizeof(m.baseColorFactor));
        m.baseColorTexture = TextureIndex(scene, source.baseColorTexture, imageSrv);
        m.normalTexture = TextureIndex(scene, source.normalTexture, imageSrv);
        m.metallicRoughnessTexture = TextureIndex(scene, source.metallicRoughnessTexture, imageSrv);
        m.occlusionTexture = TextureIndex(scene, source.occlusionTexture, imageSrv);
        m.alphaCutoff = source.alphaCutoff;
        m.normalScale = source.normalScale;
        m.metallicFactor = source.metallicFactor;
        m.roughnessFactor = source.roughnessFactor;
        m.occlusionStrength = source.occlusionStrength;
        m.samplers = SamplerSlot(scene, source.baseColorTexture, approximatedSamplers)
            | (SamplerSlot(scene, source.normalTexture, approximatedSamplers) << 2)
            | (SamplerSlot(scene, source.metallicRoughnessTexture, approximatedSamplers) << 4)
            | (SamplerSlot(scene, source.occlusionTexture, approximatedSamplers) << 6);
        m.flags = (source.alphaMode == Asset::AlphaMode::Mask ? kMaterialFlagAlphaMask : 0u)
            | (source.alphaMode == Asset::AlphaMode::Blend ? kMaterialFlagAlphaBlend : 0u)
            | (source.doubleSided ? kMaterialFlagDoubleSided : 0u);
        materials.push_back(m);
    }
    {
        MaterialData fallback{};
        for (float& f : fallback.baseColorFactor) f = 1.0f;
        fallback.baseColorTexture = fallback.normalTexture = fallback.metallicRoughnessTexture = fallback.occlusionTexture = kInvalidIndex;
        fallback.alphaCutoff = 0.5f;
        fallback.normalScale = 1.0f;
        fallback.metallicFactor = 1.0f;
        fallback.roughnessFactor = 1.0f;
        fallback.occlusionStrength = 1.0f;
        materials.push_back(fallback);
    }
    if (approximatedSamplers != 0)
    {
        Log::Warning("Scene: {} material texture samplers have no matching static sampler, using trilinear wrap", approximatedSamplers);
    }
    const uint64_t materialBytes = materials.size() * sizeof(MaterialData);
    m_materialBuffer = allocator.CreateBuffer(materialBytes, D3D12_HEAP_TYPE_DEFAULT, L"Scene.Materials");
    if (!m_materialBuffer)
    {
        return false;
    }
    stats.bufferAllocatedBytes += m_materialBuffer.AllocatedBytes();
    m_materialSrv = heap.CreateStructuredBufferSrv(m_materialBuffer.Get(), 0, static_cast<uint32_t>(materials.size()), sizeof(MaterialData));
    planBytes(materialBytes, 16);
    stats.materials = static_cast<uint32_t>(materials.size());
    stats.createMs = Clock::ToMilliseconds(Clock::Now() - createStart);

    // 그리기 목록. 메시 노드마다 오브젝트 번호 하나, primitive마다 draw 하나. 트랜스폼은 게임 쪽 프록시가 갖는다.
    const uint32_t fallbackMaterial = static_cast<uint32_t>(materials.size() - 1);
    for (const uint32_t nodeIndex : scene.meshNodes)
    {
        const Asset::Node& node = scene.nodes[nodeIndex];
        const uint32_t objectIndex = m_objectCount++;
        const Asset::Mesh& mesh = scene.meshes[static_cast<size_t>(node.mesh)];
        for (uint32_t p = 0; p < mesh.primitiveCount; ++p)
        {
            const Asset::Primitive& primitive = scene.primitives[mesh.firstPrimitive + p];
            Draw draw;
            draw.indexCount = primitive.indexCount;
            draw.firstIndex = primitive.firstIndex;
            draw.baseVertex = static_cast<int32_t>(primitive.baseVertex);
            draw.objectIndex = objectIndex;
            draw.materialIndex = primitive.material >= 0 ? static_cast<uint32_t>(primitive.material) : fallbackMaterial;
            const uint32_t flags = materials[draw.materialIndex].flags;
            const bool masked = (flags & (kMaterialFlagAlphaMask | kMaterialFlagAlphaBlend)) != 0;
            const bool doubleSided = (flags & kMaterialFlagDoubleSided) != 0;
            draw.pipeline = static_cast<Pipeline>((masked ? 2 : 0) + (doubleSided ? 1 : 0));
            m_draws.push_back(draw);
        }
    }
    // 불투명을 먼저 (알파 테스트는 이른 깊이 검사가 약하므로 뒤에서 깊이를 받는다). 같은 파이프라인끼리 묶는다.
    std::stable_sort(m_draws.begin(), m_draws.end(), [](const Draw& a, const Draw& b) { return a.pipeline < b.pipeline; });
    stats.draws = static_cast<uint32_t>(m_draws.size());

    // 업로드. 원본 버퍼 하나면 전체 크기, 둘이면 지정한 크기 두 개.
    const int64_t recordStart = Clock::Now();
    StagingUploader uploader(context.device, allocator, *context.queue, *context.releaseQueue, heap);
    StagingUploader::Desc stagingDesc;
    if (options.stagingBufferBytes == 0)
    {
        stagingDesc.bufferCount = 1;
        stagingDesc.bufferBytes = AlignUp(stagingTotal, 64 * 1024);
    }
    else
    {
        stagingDesc.bufferCount = 2;
        stagingDesc.bufferBytes = AlignUp(std::max({ options.stagingBufferBytes, kMinStagingBufferBytes, largestCopy }), 64 * 1024);
        if (stagingDesc.bufferBytes > AlignUp(options.stagingBufferBytes, 64 * 1024))
        {
            Log::Info("Scene staging buffers enlarged to {} bytes each (largest copy {} bytes)", stagingDesc.bufferBytes, largestCopy);
        }
    }

    // 이번 제출에서 복사를 끝낸 텍스처. 제출 직전에 로드 그래프로 밉 생성(Gpu)과 상태 전환을 기록한다 (M4-3).
    // 텍스처는 import {COPY_DEST → kSceneTextureState}다. 밉을 만들지 않는 텍스처는 패스 없이 끝 전이만 받는다.
    // 복사 자체는 StagingUploader가 원본 버퍼를 바꿀 때 제출하므로 그래프 밖에서 같은 리스트에 먼저 기록된다 (import의 initial이 그 결과).
    // 그래프 하나 = 리스트 하나 (제출마다 Reset): 버퍼 decay 전제(결정 0027)를 지킨다. 로드 그래프에는 버퍼가 없다.
    struct PendingTexture
    {
        ID3D12Resource* resource = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t mipCount = 1;
        bool srgb = false;
        bool generateMips = false;
    };
    std::vector<PendingTexture> pendingTextures;
    std::vector<MipGenPass::Job> mipJobs;
    std::vector<RG::ResourceHandle> mipHandles;
    MipGenPass::Stats mipStats;
    bool loadGraphDotWritten = false;
    const auto beforeSubmit = [&](ID3D12GraphicsCommandList* list)
    {
        if (pendingTextures.empty())
        {
            return;
        }
        RG::RenderGraph& graph = *context.loadGraph;
        const int64_t graphStart = Clock::Now();
        mipJobs.clear();
        mipHandles.clear();
        for (const PendingTexture& texture : pendingTextures)
        {
            RG::TextureDesc desc;
            desc.width = texture.width;
            desc.height = texture.height;
            desc.mipLevels = static_cast<uint16_t>(texture.mipCount);
            desc.format = texture.srgb ? DXGI_FORMAT_R8G8B8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_UNORM;
            const RG::ResourceHandle handle = graph.ImportTexture("SceneTexture", texture.resource, desc,
                { D3D12_RESOURCE_STATE_COPY_DEST, kSceneTextureState });
            if (texture.generateMips)
            {
                mipJobs.push_back({ texture.resource, texture.width, texture.height, texture.mipCount, texture.srgb });
                mipHandles.push_back(handle);
            }
        }
        if (!mipJobs.empty())
        {
            context.mipGenPass->Declare(graph, heap, mipJobs, mipHandles, mipStats);
        }
        if (!graph.Compile())
        {
            for (const RG::GraphError& error : graph.Errors())
            {
                Log::Error("Load graph error {}: {}", RG::ErrorCodeName(error.code), error.message);
            }
            Log::Fatal("Load graph compile failed ({} textures)", pendingTextures.size());
        }
        const RG::CompileStats& graphStats = graph.Stats();
        stats.loadGraphPasses += graphStats.passes - graphStats.culledPasses;
        stats.loadGraphBarrierCalls += graphStats.barrierBatches;
        mipStats.barriers += graphStats.barriers;
        mipStats.barrierBatches += graphStats.barrierBatches;
        stats.loadGraphMs += Clock::ToMilliseconds(Clock::Now() - graphStart);
        if (!loadGraphDotWritten && !context.loadGraphDot.empty() && graphStats.passes != 0)
        {
            // 측정 출력 (--graph-dot). 위 로드 그래프 시간 밖에서 쓴다.
            loadGraphDotWritten = true;
            if (RG::WriteDot(graph, context.loadGraphDot))
            {
                Log::Info("Load graph written to {} ({} passes, {} textures)", Text::ToUtf8(context.loadGraphDot.wstring()), graphStats.passes,
                    pendingTextures.size());
            }
            else
            {
                Log::Error("Failed to write the load graph to {}", Text::ToUtf8(context.loadGraphDot.wstring()));
            }
        }
        {
            PIX_GPU_SCOPE(list, RHI::PixColor::Upload, "Generate mips and transitions (%u textures)",
                static_cast<uint32_t>(pendingTextures.size()));
            graph.Execute(list, context.loadObserver);
        }
        graph.Reset();
        if (!mipJobs.empty())
        {
            context.mipGenPass->ReleaseDescriptors(heap);
        }
        pendingTextures.clear();
    };
    if (!uploader.Begin(stagingDesc, beforeSubmit))
    {
        return false;
    }

    const auto copyBuffer = [&](ID3D12Resource* destination, const void* data, uint64_t bytes)
    {
        const uint8_t* source = static_cast<const uint8_t*>(data);
        for (uint64_t offset = 0; offset < bytes; offset += kBufferChunkBytes)
        {
            const uint64_t size = std::min(kBufferChunkBytes, bytes - offset);
            const StagingUploader::Region region = uploader.Allocate(size, 16);
            std::memcpy(region.cpu, source + offset, size);
            // 버퍼는 COMMON에서 COPY_DEST로 암묵적으로 승격되고, 제출이 끝나면 COMMON으로 돌아간다 (Mesh.h와 같다).
            uploader.List()->CopyBufferRegion(destination, offset, region.resource, region.offset, size);
        }
    };
    copyBuffer(m_vertexBuffer.Get(), scene.vertices.data(), vertexBytes);
    copyBuffer(m_indexBuffer.Get(), scene.indices.data(), indexBytes);
    copyBuffer(m_materialBuffer.Get(), materials.data(), materialBytes);

    for (size_t i = 0; i < imageCount; ++i)
    {
        const TexturePlan& plan = plans[i];
        if (plan.mipCount == 0)
        {
            continue;
        }
        const Asset::Image& image = scene.images[i];
        ID3D12Resource* resource = m_textures[i].resource.Get();
        for (uint32_t mip = 0; mip < plan.uploadSubresources; ++mip)
        {
            const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint = plan.footprints[mip];
            const uint64_t bytes = static_cast<uint64_t>(footprint.Footprint.RowPitch) * plan.rows[mip];
            const StagingUploader::Region region = uploader.Allocate(bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            const uint8_t* source = mip == 0 ? image.pixels.data() : cpuMips[i].pixels.data() + cpuMips[i].levels[mip - 1].offset;
            const uint32_t width = footprint.Footprint.Width;
            const size_t rowBytes = static_cast<size_t>(width) * 4;
            if (footprint.Footprint.RowPitch == rowBytes)
            {
                std::memcpy(region.cpu, source, rowBytes * plan.rows[mip]);
            }
            else
            {
                for (uint32_t row = 0; row < plan.rows[mip]; ++row)
                {
                    std::memcpy(region.cpu + static_cast<size_t>(row) * footprint.Footprint.RowPitch, source + row * rowBytes, rowBytes);
                }
            }
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed = footprint;
            placed.Offset = region.offset;
            const CD3DX12_TEXTURE_COPY_LOCATION dst(resource, mip);
            const CD3DX12_TEXTURE_COPY_LOCATION src(region.resource, placed);
            uploader.List()->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        pendingTextures.push_back({ resource, image.width, image.height, plan.mipCount, image.srgb,
            options.mips == MipGeneration::Gpu && plan.mipCount > 1 });
    }

    {
        const RHI::GpuAllocator::MemoryStats memory = allocator.GetMemoryStats();
        stats.nonLocalPeak = memory.nonLocalUsageBytes;
    }
    const int64_t finishStart = Clock::Now();
    uploader.Finish();
    const int64_t end = Clock::Now();
    const StagingUploader::Stats& staging = uploader.GetStats();
    stats.recordMs = Clock::ToMilliseconds(finishStart - recordStart);
    stats.waitMs = Clock::ToMilliseconds(staging.finishWaitTicks);
    stats.totalMs = Clock::ToMilliseconds(end - start);
    stats.gpuCopyMs = staging.gpuCopyMs;
    stats.gpuMipMs = staging.gpuAfterCopyMs;
    stats.gpuSpanMs = staging.gpuSpanMs;
    stats.submits = staging.submits;
    stats.stagingCapacity = staging.stagingCapacity;
    stats.stagingBytes = staging.allocatedBytes;
    stats.stagingStalls = staging.stalls;
    stats.stagingStallMs = Clock::ToMilliseconds(staging.stallTicks);
    stats.mipGenDispatches = static_cast<uint32_t>(mipStats.dispatches);
    stats.mipGenBarriers = static_cast<uint32_t>(mipStats.barriers);
    stats.mipGenDescriptors = static_cast<uint32_t>(mipStats.descriptors);
    stats.localAfter = allocator.GetMemoryStats().localUsageBytes;
    // 밉 생성 인덱스는 이미 Release했지만 GPU 완료 뒤 Retire까지 live에 남는다. 씬이 쥐는 것만 센다.
    stats.descriptors = heap.GetStats().allocator.live - descriptorsBefore - stats.mipGenDescriptors;

    m_vbv.BufferLocation = m_vertexBuffer.GpuAddress();
    m_vbv.SizeInBytes = static_cast<UINT>(vertexBytes);
    m_vbv.StrideInBytes = sizeof(Asset::Vertex);
    m_ibv.BufferLocation = m_indexBuffer.GpuAddress();
    m_ibv.SizeInBytes = static_cast<UINT>(indexBytes);
    m_ibv.Format = DXGI_FORMAT_R32_UINT;

    if (options.rayTracing.enabled)
    {
        // BLAS (M6-1, 결정 0042). 업로드가 끝난(GPU 완료) 정점·인덱스 버퍼를 입력으로 쓴다.
        std::vector<RayTracing::PrimitiveInput> primitives(scene.primitives.size());
        for (size_t p = 0; p < scene.primitives.size(); ++p)
        {
            const Asset::Primitive& source = scene.primitives[p];
            RayTracing::PrimitiveInput& primitive = primitives[p];
            primitive.firstIndex = source.firstIndex;
            primitive.indexCount = source.indexCount;
            primitive.baseVertex = source.baseVertex;
            primitive.vertexCount = source.vertexCount;
            primitive.materialIndex = source.material >= 0 ? static_cast<uint32_t>(source.material) : fallbackMaterial;
            const uint32_t flags = materials[primitive.materialIndex].flags;
            // 그리기(Draw::pipeline)와 같은 기준: BLEND도 MASK처럼 알파 테스트.
            primitive.alphaTested = (flags & (kMaterialFlagAlphaMask | kMaterialFlagAlphaBlend)) != 0;
            primitive.doubleSided = (flags & kMaterialFlagDoubleSided) != 0;
        }
        std::vector<RayTracing::MeshInput> meshes(scene.meshes.size());
        for (size_t m = 0; m < scene.meshes.size(); ++m)
        {
            meshes[m] = { scene.meshes[m].firstPrimitive, scene.meshes[m].primitiveCount };
        }
        std::vector<uint32_t> objectMeshes;
        objectMeshes.reserve(scene.meshNodes.size());
        for (const uint32_t nodeIndex : scene.meshNodes)
        {
            objectMeshes.push_back(static_cast<uint32_t>(scene.nodes[nodeIndex].mesh));
        }
        const RayTracing::ScenePlan plan = RayTracing::PlanScene(primitives, meshes, objectMeshes, options.rayTracing.granularity);
        if (plan.blases.empty() && !plan.geometries.empty())
        {
            Log::Error("Ray tracing: the geometry table does not fit 24-bit instance IDs");
            return false;
        }
        RayTracingGeometry::Context rtContext;
        rtContext.device = context.device;
        rtContext.allocator = context.allocator;
        rtContext.queue = context.queue;
        rtContext.releaseQueue = context.releaseQueue;
        rtContext.bindlessHeap = context.bindlessHeap;
        RayTracingGeometry::SceneBuffers buffers;
        buffers.vertexBuffer = m_vertexBuffer.Get();
        buffers.vertexBytes = vertexBytes;
        buffers.vertexStride = sizeof(Asset::Vertex);
        buffers.indexBuffer = m_indexBuffer.Get();
        buffers.indexBytes = indexBytes;
        if (!m_rayTracing.Build(rtContext, buffers, plan, primitives, options.rayTracing, stats.blas))
        {
            return false;
        }
        stats.totalMs = Clock::ToMilliseconds(Clock::Now() - start);
        stats.localAfter = allocator.GetMemoryStats().localUsageBytes;
    }
    return true;
}

void GpuScene::ReleaseTo(RHI::DeferredReleaseQueue& queue, RHI::DescriptorHeap& heap)
{
    // BLAS의 정점·인덱스 SRV가 아래 버퍼를 가리킨다. 둘 다 같은 Commit 펜스 값에 묶이므로 순서는 상관없다.
    m_rayTracing.ReleaseTo(queue, heap);
    for (GpuTexture& texture : m_textures)
    {
        heap.Release(texture.srv);
        queue.Release(std::move(texture.resource));
    }
    m_textures.clear();
    heap.Release(m_materialSrv);
    m_materialSrv = kInvalidIndex;
    queue.Release(std::move(m_materialBuffer));
    queue.Release(std::move(m_vertexBuffer));
    queue.Release(std::move(m_indexBuffer));
    m_vbv = {};
    m_ibv = {};
    m_draws.clear();
    m_objectCount = 0;
}
