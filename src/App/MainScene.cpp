// 씬 로드 보조: --scene 경로 찾기(ResolveScenePath), 씬 로드 CSV 한 줄 쓰기(AppendSceneLoadCsv), 씬 프록시와 GPU 씬 내리기
// (ReleaseLoadedScene) (결정 0048). 이것들을 부르는 템플릿 LoadScene은 flush 콜백 때문에 MainInternal.h에 있다.

#include "App/MainInternal.h"

#include "Core/Paths.h"
#include "Core/Log.h"

#include <filesystem>
#include <fstream>
#include <format>
#include <string>
#include <system_error>

namespace MainInternal
{
    // "sponza"면 실행 파일 폴더에서 위로 올라가며 assets/external/Sponza/glTF/Sponza.gltf를 찾는다 (build/<preset>/bin → 저장소).
    std::filesystem::path ResolveScenePath(const std::filesystem::path& argument)
    {
        if (argument != L"sponza")
        {
            return argument;
        }
        const std::filesystem::path relative = std::filesystem::path(L"assets") / L"external" / L"Sponza" / L"glTF" / L"Sponza.gltf";
        std::filesystem::path dir = Paths::ExecutableDir();
        for (int depth = 0; depth < 6 && !dir.empty(); ++depth)
        {
            std::error_code ec;
            if (std::filesystem::exists(dir / relative, ec))
            {
                return dir / relative;
            }
            const std::filesystem::path parent = dir.parent_path();
            if (parent == dir)
            {
                break;
            }
            dir = parent;
        }
        return relative; // 없으면 작업 디렉터리 기준 경로 그대로 (로드가 실패하고 큐브로 간다)
    }

    // cycle: 처음 로드 0, 재로드 1~. cpuSource: disk(파싱 + 디코드) 또는 memory(들고 있던 CPU 씬, CPU 시간 0).
    // loadTotalMs: CPU 로드 시작부터 업로드가 GPU에서 끝날 때까지의 벽시계 시간.
    void AppendSceneLoadCsv(const std::filesystem::path& path, const std::filesystem::path& scenePath, const SceneUploadOptions& upload,
        const Asset::GltfLoadStats& load, const SceneUploadStats& stats, uint32_t cycle, const char* cpuSource, double loadTotalMs)
    {
        std::error_code ec;
        const bool exists = std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 0;
        std::ofstream file(path, std::ios::app);
        if (!file)
        {
            Log::Error("Cannot open scene load CSV {}", path.string());
            return;
        }
        constexpr double kMiB = 1024.0 * 1024.0;
        if (!exists)
        {
            file << "scene,build,mip_gen,staging_mib,decode_threads,cpu_load_ms,cpu_decode_ms,textures,mip_levels,texture_pixel_mib,"
                    "texture_alloc_mib,committed_textures,buffer_alloc_mib,cpu_mip_ms,cpu_mip_threads,create_ms,record_ms,wait_ms,"
                    "upload_total_ms,gpu_copy_ms,gpu_mip_ms,gpu_span_ms,submits,staging_capacity_mib,staging_written_mib,staging_stalls,"
                    "staging_stall_ms,local_before_mib,local_after_mib,nonlocal_before_mib,nonlocal_peak_mib,descriptors,mipgen_descriptors,"
                    "mipgen_dispatches,mipgen_barriers,draws,materials,cycle,cpu_source,load_total_ms,replace_wait_ms,"
                    "rt_blas,rt_blas_unit,rt_compaction,rt_scratch_budget_kib,rt_temporaries,blas_count,blas_geometries,blas_instances,blas_triangles,"
                    "blas_result_mib,blas_result_alloc_mib,blas_compacted_mib,blas_compacted_alloc_mib,blas_scratch_mib,blas_scratch_sum_mib,"
                    "blas_scratch_batches,blas_gpu_build_ms,blas_gpu_compact_ms,blas_cpu_ms,blas_prebuild_ms,blas_create_ms,"
                    "blas_record_ms,blas_wait_ms,blas_total_ms\n";
        }
        file << std::format("{},{},{},{},{},{:.3f},{:.3f},{},{},{:.3f},{:.3f},{},{:.3f},{:.3f},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.4f},{:.4f},{:.4f},"
                            "{},{:.3f},{:.3f},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{},{},{},{},{},{},{},{},{:.3f},{:.3f},"
                            "{},{},{},{},{},{},{},{},{},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{},{:.4f},{:.4f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}\n",
            scenePath.filename().string(), MYENGINE_BUILD_CONFIG, MipGenerationName(upload.mips),
            upload.stagingBufferBytes / (1024 * 1024), load.decodeThreads, load.timings.totalMs, load.timings.imageDecodeMs,
            stats.textures, stats.mipLevels, static_cast<double>(stats.texturePixelBytes) / kMiB,
            static_cast<double>(stats.textureAllocatedBytes) / kMiB, stats.committedTextures, static_cast<double>(stats.bufferAllocatedBytes) / kMiB,
            stats.cpuMipMs, stats.cpuMipThreads, stats.createMs, stats.recordMs, stats.waitMs, stats.totalMs,
            stats.gpuCopyMs, stats.gpuMipMs, stats.gpuSpanMs, stats.submits,
            static_cast<double>(stats.stagingCapacity) / kMiB, static_cast<double>(stats.stagingBytes) / kMiB, stats.stagingStalls, stats.stagingStallMs,
            static_cast<double>(stats.localBefore) / kMiB, static_cast<double>(stats.localAfter) / kMiB,
            static_cast<double>(stats.nonLocalBefore) / kMiB, static_cast<double>(stats.nonLocalPeak) / kMiB,
            stats.descriptors, stats.mipGenDescriptors, stats.mipGenDispatches, stats.mipGenBarriers, stats.draws, stats.materials,
            cycle, cpuSource, loadTotalMs, stats.replaceWaitMs,
            stats.blas.built ? "on" : "off", RayTracing::BlasGranularityName(upload.rayTracing.granularity),
            upload.rayTracing.compaction ? "on" : "off", upload.rayTracing.scratchBudgetBytes / 1024,
            upload.rayTracing.committedTemporaries ? "committed" : "placed",
            stats.blas.blases, stats.blas.geometries, stats.blas.instances, stats.blas.triangles,
            static_cast<double>(stats.blas.resultBytes) / kMiB, static_cast<double>(stats.blas.resultAllocatedBytes) / kMiB,
            static_cast<double>(stats.blas.compactedBytes) / kMiB, static_cast<double>(stats.blas.compactedAllocatedBytes) / kMiB,
            static_cast<double>(stats.blas.scratchBufferBytes) / kMiB, static_cast<double>(stats.blas.scratchTotalBytes) / kMiB,
            stats.blas.scratchBatches, stats.blas.gpuBuildMs, stats.blas.gpuCompactMs, stats.blas.cpuMs, stats.blas.prebuildMs,
            stats.blas.createMs, stats.blas.recordMs, stats.blas.waitMs, stats.blas.totalMs);
    }

    // 씬의 프록시를 파괴하고 GPU 씬을 내리는 명령을 넣는다. GPU가 아직 그 씬을 그리는 프레임이 있어도 된다 (지연 삭제 큐).
    void ReleaseLoadedScene(RenderCommands& commands, LoadedScene& loaded)
    {
        commands.DestroyProxies(loaded.proxies);
        commands.UnloadScene();
        loaded = {};
    }
}
