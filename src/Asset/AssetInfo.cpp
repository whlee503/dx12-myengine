// glTF 로드 확인용 콘솔 도구. 씬 통계와 단계별 로드 시간을 출력한다.
//
// 사용: myengine_asset_info <file.gltf> [--reps N] [--threads N] [--no-decode] [--csv <경로>] [--check]
//                             [--skin-bench [--skin-samples N] [--skin-passes N] [--skin-csv <경로>] [--skin-affinity MASK]]
//                             [--anim-stats [--anim-csv <경로>]]
//   --reps N     : 워밍업 1회를 버리고 N회 로드해 단계별 중앙값, 최소, 최대를 낸다 (기본 1)
//   --threads N  : 이미지 디코드 스레드 수 (0 = 하드웨어 스레드 수, 기본 0)
//   --no-decode  : 이미지 디코드를 건너뛴다 (파일 읽기까지만)
//   --csv <경로> : 회차별 단계 시간을 CSV로 남긴다
//   --check      : 감기 순서(면 노멀 대 정점 노멀)와 탄젠트 부호(내장 탄젠트 대 생성 탄젠트)를 확인한다
//   --skin-bench : 첫 스킨으로 모든 클립을 재생하며 CPU 포즈 샘플링, 팔레트, 스키닝 시간과 오차 비교를 낸다 (결정 0069)
//                  --skin-samples 클립당 시각 수(기본 240), --skin-passes 반복 수(첫 번은 워밍업, 기본 5), --skin-csv 프레임별 시간,
//                  --skin-affinity 측정 스레드의 논리 프로세서 마스크 (16진수 가능, 기본 0 = 고정 안 함)
//   --anim-stats : 클립의 루트 이동, run 클립의 보폭과 idle과 섞은 보폭, 블렌드 회전 slerp/nlerp 차이 (결정 0078). --anim-csv 발 궤적
// 스킨이나 애니메이션이 있으면 그 요약(관절, 정점 영향, 클립 길이, 휴지·바인드 포즈 팔레트)을 함께 출력한다.
// 측정 규칙: docs/measurements/README.md (release 프리셋)

#include "Asset/AssetInfoSkin.h"
#include "Asset/GltfLoader.h"
#include "Asset/MeshUtil.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace
{
    double Median(std::vector<double> v)
    {
        std::sort(v.begin(), v.end());
        const size_t n = v.size();
        return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
    }

    void PrintStats(const Asset::Scene& scene, const Asset::GltfLoadStats& s)
    {
        std::printf("meshes %u, primitives %u, materials %u, textures %u, samplers %u, images %u, nodes %u (mesh nodes %zu)\n",
                    s.meshes, s.primitives, s.materials, s.textures, s.samplers, s.images, s.nodes, scene.meshNodes.size());
        std::printf("vertices %llu (%.2f MiB), indices %llu (%.2f MiB), triangles %llu\n",
                    static_cast<unsigned long long>(s.vertices), s.vertexBytes / 1048576.0,
                    static_cast<unsigned long long>(s.indices), s.indexBytes / 1048576.0,
                    static_cast<unsigned long long>(s.indices / 3));
        std::printf("images: encoded %.2f MiB, RGBA8 %.2f MiB (mip 없음), decode threads %u\n", s.imageEncodedBytes / 1048576.0,
                    s.imagePixelBytes / 1048576.0, s.decodeThreads);

        std::map<std::pair<uint32_t, uint32_t>, int> sizes;
        int srgb = 0;
        int channels[5] = {};
        for (const auto& img : scene.images)
        {
            ++sizes[{img.width, img.height}];
            srgb += img.srgb ? 1 : 0;
            if (img.sourceChannels <= 4)
                ++channels[img.sourceChannels];
        }
        std::printf("image sizes:");
        for (const auto& [wh, count] : sizes)
            std::printf(" %ux%u x%d", wh.first, wh.second, count);
        std::printf("\nimage color space: sRGB %d, linear %d, mixed %u; source channels: 1=%d 2=%d 3=%d 4=%d\n", srgb,
                    static_cast<int>(scene.images.size()) - srgb, s.mixedColorSpaceImages, channels[1], channels[2], channels[3],
                    channels[4]);

        int alpha[3] = {};
        int doubleSided = 0;
        for (const auto& m : scene.materials)
        {
            ++alpha[static_cast<int>(m.alphaMode)];
            doubleSided += m.doubleSided ? 1 : 0;
        }
        std::printf("materials: opaque %d, mask %d, blend %d, doubleSided %d\n", alpha[0], alpha[1], alpha[2], doubleSided);
        std::printf("generated normals %u prims, generated tangents %u prims, skipped %u prims\n", s.generatedNormalPrimitives,
                    s.generatedTangentPrimitives, s.skippedPrimitives);
        const auto& b = scene.worldBounds;
        std::printf("world bounds: (%.3f, %.3f, %.3f) - (%.3f, %.3f, %.3f)\n", b.min.x, b.min.y, b.min.z, b.max.x, b.max.y,
                    b.max.z);
        for (const auto& w : s.warnings)
            std::printf("warning: %s\n", w.c_str());
    }

    void PrintTimings(const Asset::GltfLoadTimings& t)
    {
        std::printf("time ms: parse %.2f, buffers %.2f, scene %.2f, image read %.2f, image decode %.2f, total %.2f\n", t.parseMs,
                    t.buffersMs, t.sceneMs, t.imageReadMs, t.imageDecodeMs, t.totalMs);
    }

    // 감기 순서: 엔진 규약에서 앞면 삼각형의 Cross(p1 - p0, p2 - p0)는 바깥(정점 노멀 쪽)을 향한다.
    // 탄젠트: 내장 탄젠트가 있는 primitive에서 GenerateTangents를 다시 돌려 w 부호와 방향이 같은지 본다.
    void Check(const Asset::Scene& scene)
    {
        uint64_t agree = 0;
        uint64_t disagree = 0;
        uint64_t degenerate = 0;
        for (const auto& prim : scene.primitives)
        {
            for (uint32_t t = 0; t < prim.indexCount; t += 3)
            {
                const Asset::Vertex* v[3];
                for (int k = 0; k < 3; ++k)
                    v[k] = &scene.vertices[prim.baseVertex + scene.indices[prim.firstIndex + t + k]];
                const Math::Vec3 p0{v[0]->position[0], v[0]->position[1], v[0]->position[2]};
                const Math::Vec3 p1{v[1]->position[0], v[1]->position[1], v[1]->position[2]};
                const Math::Vec3 p2{v[2]->position[0], v[2]->position[1], v[2]->position[2]};
                const Math::Vec3 face = Math::Cross(p1 - p0, p2 - p0);
                Math::Vec3 n = Math::Vec3::Zero();
                for (int k = 0; k < 3; ++k)
                    n += Math::Vec3{v[k]->normal[0], v[k]->normal[1], v[k]->normal[2]};
                const float d = Math::Dot(face, n);
                if (Math::LengthSquared(face) < 1e-20f)
                    ++degenerate;
                else if (d > 0.0f)
                    ++agree;
                else
                    ++disagree;
            }
        }
        std::printf("check winding: face normal agrees with vertex normal %llu, disagrees %llu, degenerate %llu (%.3f%% agree)\n",
                    static_cast<unsigned long long>(agree), static_cast<unsigned long long>(disagree),
                    static_cast<unsigned long long>(degenerate), 100.0 * double(agree) / double(std::max<uint64_t>(1, agree + disagree)));

        uint64_t wSame = 0;
        uint64_t wDiff = 0;
        double dotSum = 0.0;
        uint64_t compared = 0;
        for (const auto& prim : scene.primitives)
        {
            if (prim.generatedTangents)
                continue;
            std::vector<Asset::Vertex> copy(scene.vertices.begin() + prim.baseVertex,
                                            scene.vertices.begin() + prim.baseVertex + prim.vertexCount);
            const std::span<const uint32_t> idx(scene.indices.data() + prim.firstIndex, prim.indexCount);
            Asset::GenerateTangents(copy, idx);
            for (uint32_t i = 0; i < prim.vertexCount; ++i)
            {
                const auto& a = scene.vertices[prim.baseVertex + i].tangent;
                const auto& b = copy[i].tangent;
                (a[3] == b[3] ? wSame : wDiff)++;
                dotSum += a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
                ++compared;
            }
        }
        std::printf("check tangents (내장 대 생성, 내장 탄젠트가 있는 primitive): w same %llu, w differs %llu (%.3f%% same), mean dot(t) %.4f\n",
                    static_cast<unsigned long long>(wSame), static_cast<unsigned long long>(wDiff),
                    100.0 * double(wSame) / double(std::max<uint64_t>(1, compared)), dotSum / double(std::max<uint64_t>(1, compared)));
    }
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: myengine_asset_info <file.gltf> [--reps N] [--threads N] [--no-decode] [--csv path] [--check] "
                    "[--skin-bench [--skin-samples N] [--skin-passes N] [--skin-csv path] [--skin-affinity MASK]]\n");
        return 1;
    }
    const std::filesystem::path path = std::filesystem::path(argv[1]);
    Asset::GltfLoadOptions options;
    int reps = 1;
    std::string csvPath;
    bool check = false;
    bool skinBench = false;
    int skinSamples = 240;
    int skinPasses = 5;
    std::string skinCsv;
    unsigned long long skinAffinity = 0;
    bool animStats = false;
    std::string animCsv;
    for (int i = 2; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--reps") && i + 1 < argc)
            reps = std::max(1, std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--threads") && i + 1 < argc)
            options.decodeThreads = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--no-decode"))
            options.decodeImages = false;
        else if (!std::strcmp(argv[i], "--csv") && i + 1 < argc)
            csvPath = argv[++i];
        else if (!std::strcmp(argv[i], "--check"))
            check = true;
        else if (!std::strcmp(argv[i], "--skin-bench"))
            skinBench = true;
        else if (!std::strcmp(argv[i], "--skin-samples") && i + 1 < argc)
            skinSamples = std::max(2, std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--skin-passes") && i + 1 < argc)
            skinPasses = std::max(2, std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--skin-csv") && i + 1 < argc)
            skinCsv = argv[++i];
        else if (!std::strcmp(argv[i], "--skin-affinity") && i + 1 < argc)
            skinAffinity = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--anim-stats"))
            animStats = true;
        else if (!std::strcmp(argv[i], "--anim-csv") && i + 1 < argc)
            animCsv = argv[++i];
        else
        {
            std::printf("unknown argument: %s\n", argv[i]);
            return 1;
        }
    }

    std::printf("Build: %s\n", MYENGINE_BUILD_CONFIG);

    Asset::Scene scene;
    Asset::GltfLoadStats stats;
    std::string error;
    if (!Asset::LoadGltfFile(path, options, scene, stats, error))
    {
        std::printf("load failed: %s\n", error.c_str());
        return 2;
    }
    PrintStats(scene, stats);
    AssetInfo::PrintSkinSummary(scene);
    PrintTimings(stats.timings);
    if (check)
        Check(scene);
    if (skinBench && !AssetInfo::RunSkinBench(scene, skinSamples, skinPasses, skinCsv, skinAffinity))
        return 3;
    if (animStats && !AssetInfo::RunAnimStats(scene, animCsv))
        return 4;

    if (reps > 1 || !csvPath.empty())
    {
        std::vector<Asset::GltfLoadTimings> runs;
        for (int r = 0; r < reps; ++r)
        {
            scene = Asset::Scene{};
            if (!Asset::LoadGltfFile(path, options, scene, stats, error))
            {
                std::printf("load failed: %s\n", error.c_str());
                return 2;
            }
            runs.push_back(stats.timings);
        }

        auto column = [&](double Asset::GltfLoadTimings::*field) {
            std::vector<double> v;
            for (const auto& t : runs)
                v.push_back(t.*field);
            return v;
        };
        struct Field
        {
            const char* name;
            double Asset::GltfLoadTimings::*ptr;
        };
        const Field fields[] = {
            {"parse", &Asset::GltfLoadTimings::parseMs},
            {"buffers", &Asset::GltfLoadTimings::buffersMs},
            {"scene", &Asset::GltfLoadTimings::sceneMs},
            {"image_read", &Asset::GltfLoadTimings::imageReadMs},
            {"image_decode", &Asset::GltfLoadTimings::imageDecodeMs},
            {"total", &Asset::GltfLoadTimings::totalMs},
        };
        std::printf("reps %d (워밍업 1회 제외), threads %u:\n", reps, stats.decodeThreads);
        for (const auto& f : fields)
        {
            const std::vector<double> v = column(f.ptr);
            std::printf("  %-12s median %8.2f ms  min %8.2f  max %8.2f\n", f.name, Median(v),
                        *std::min_element(v.begin(), v.end()), *std::max_element(v.begin(), v.end()));
        }

        if (!csvPath.empty())
        {
            std::ofstream csv{std::filesystem::path(csvPath)};
            csv << "rep,decode_threads,parse_ms,buffers_ms,scene_ms,image_read_ms,image_decode_ms,total_ms\n";
            for (size_t r = 0; r < runs.size(); ++r)
            {
                const auto& t = runs[r];
                csv << r << ',' << stats.decodeThreads << ',' << t.parseMs << ',' << t.buffersMs << ',' << t.sceneMs << ','
                    << t.imageReadMs << ',' << t.imageDecodeMs << ',' << t.totalMs << '\n';
            }
        }
    }
    return 0;
}
