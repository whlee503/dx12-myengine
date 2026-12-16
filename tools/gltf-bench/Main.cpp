// glTF 파서(cgltf, fastgltf, tinygltf)와 이미지 디코더(stb_image, WIC) 비교.
// 사용: gltf_bench <Sponza.gltf> <CSV 출력 폴더> [파싱 반복 30] [디코드 반복 5]
//
// - 파싱: 워밍업 3회를 버리고, 라운드마다 세 파서를 번갈아 돌린다 (파일 캐시가 데워진 상태).
// - 디코드: 이미지 파일을 메모리에 미리 읽고, 라운드마다 stb_image 전체 → WIC 전체 순서로 디코드한다.
//   출력은 모두 RGBA8이다. 두 디코더의 픽셀 차이(최대, 평균)도 남긴다.
// - 병렬 디코드: hardware_concurrency 스레드가 이미지 인덱스를 원자 카운터로 나눠 가진다.

#include "Bench.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace
{
    using Clock = std::chrono::steady_clock;

    double MsSince(Clock::time_point t0)
    {
        return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    }

    double Median(std::vector<double> v)
    {
        std::sort(v.begin(), v.end());
        const size_t n = v.size();
        return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
    }

    double Min(const std::vector<double>& v) { return *std::min_element(v.begin(), v.end()); }
    double Max(const std::vector<double>& v) { return *std::max_element(v.begin(), v.end()); }

    std::vector<uint8_t> ReadFile(const std::filesystem::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }

    void PrintSummary(const char* name, const ParseSummary& s)
    {
        std::printf("%-10s ok=%d meshes=%zu prims=%zu mats=%zu tex=%zu images=%zu accessors=%zu verts=%zu indices=%zu bufferBytes=%zu %s\n",
                    name, s.ok ? 1 : 0, s.meshes, s.primitives, s.materials, s.textures, s.images, s.accessors, s.vertices,
                    s.indices, s.bufferBytes, s.error.c_str());
    }

    template <typename Fn>
    double ParallelDecode(const std::vector<std::vector<uint8_t>>& files, unsigned threads, bool wic, Fn decode)
    {
        std::atomic<size_t> next{0};
        std::atomic<size_t> failures{0};
        const auto t0 = Clock::now();
        std::vector<std::thread> workers;
        for (unsigned t = 0; t < threads; ++t)
        {
            workers.emplace_back([&] {
                if (wic)
                    WicThreadInit();
                for (size_t i = next++; i < files.size(); i = next++)
                {
                    if (!decode(files[i].data(), files[i].size()).ok)
                        ++failures;
                }
                if (wic)
                    WicThreadShutdown();
            });
        }
        for (auto& w : workers)
            w.join();
        const double ms = MsSince(t0);
        if (failures)
            std::printf("parallel decode failures: %zu\n", failures.load());
        return ms;
    }
}

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::printf("usage: gltf_bench <file.gltf> <csv dir> [parse reps] [decode reps]\n");
        return 1;
    }
    const std::string path = argv[1];
    const std::filesystem::path outDir = argv[2];
    const int parseReps = argc > 3 ? std::atoi(argv[3]) : 30;
    const int decodeReps = argc > 4 ? std::atoi(argv[4]) : 5;
    const char* datePrefix = "2026-11-16";

    // --- 파싱 -----------------------------------------------------------------------
    struct Case
    {
        const char* name;
        const char* mode;
        ParseSummary (*fn)(const std::string&);
        std::vector<double> ms;
    };
    std::vector<Case> cases = {
        {"cgltf", "json", [](const std::string& p) { return ParseCgltf(p, false); }, {}},
        {"cgltf", "json+bin", [](const std::string& p) { return ParseCgltf(p, true); }, {}},
        {"fastgltf", "json", [](const std::string& p) { return ParseFastgltf(p, false); }, {}},
        {"fastgltf", "json+bin", [](const std::string& p) { return ParseFastgltf(p, true); }, {}},
        {"tinygltf", "json+bin", [](const std::string& p) { return ParseTinygltf(p); }, {}},
    };

    for (auto& c : cases)
    {
        const ParseSummary s = c.fn(path);
        std::printf("[%s] ", c.mode);
        PrintSummary(c.name, s);
        if (!s.ok)
            return 2;
    }

    for (int r = -3; r < parseReps; ++r)
    {
        for (auto& c : cases)
        {
            const auto t0 = Clock::now();
            const ParseSummary s = c.fn(path);
            const double ms = MsSince(t0);
            if (r >= 0)
                c.ms.push_back(ms);
            (void)s;
        }
    }

    {
        std::ofstream csv(outDir / (std::string(datePrefix) + "_gltf-parse_release.csv"));
        csv << "parser,mode,rep,ms\n";
        for (const auto& c : cases)
        {
            for (size_t i = 0; i < c.ms.size(); ++i)
                csv << c.name << ',' << c.mode << ',' << i << ',' << c.ms[i] << '\n';
            std::printf("parse %-9s %-9s median %.3f ms  min %.3f  max %.3f  (n=%zu)\n", c.name, c.mode, Median(c.ms), Min(c.ms),
                        Max(c.ms), c.ms.size());
        }
    }

    // --- 이미지 디코드 ------------------------------------------------------------------
    const ParseSummary ref = ParseCgltf(path, false);
    const std::filesystem::path dir = std::filesystem::path(path).parent_path();
    std::vector<std::vector<uint8_t>> files;
    size_t fileBytes = 0;
    for (const auto& uri : ref.imageUris)
    {
        files.push_back(ReadFile(dir / uri));
        fileBytes += files.back().size();
    }

    if (!WicInit())
    {
        std::printf("WIC init failed\n");
        return 3;
    }

    const size_t n = files.size();
    std::vector<std::vector<double>> stbMs(n);
    std::vector<std::vector<double>> wicMs(n);
    std::vector<double> stbTotal;
    std::vector<double> wicTotal;
    std::vector<DecodedImage> stbRef(n);
    std::vector<DecodedImage> wicRef(n);

    for (int r = -1; r < decodeReps; ++r)
    {
        double total = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            const auto t0 = Clock::now();
            DecodedImage img = DecodeStb(files[i].data(), files[i].size());
            const double ms = MsSince(t0);
            if (!img.ok)
            {
                std::printf("stb failed: %s\n", ref.imageUris[i].c_str());
                return 4;
            }
            total += ms;
            if (r >= 0)
                stbMs[i].push_back(ms);
            else
                stbRef[i] = std::move(img);
        }
        if (r >= 0)
            stbTotal.push_back(total);

        total = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            const auto t0 = Clock::now();
            DecodedImage img = DecodeWic(files[i].data(), files[i].size());
            const double ms = MsSince(t0);
            if (!img.ok)
            {
                std::printf("wic failed: %s\n", ref.imageUris[i].c_str());
                return 4;
            }
            total += ms;
            if (r >= 0)
                wicMs[i].push_back(ms);
            else
                wicRef[i] = std::move(img);
        }
        if (r >= 0)
            wicTotal.push_back(total);
    }

    size_t rgbaBytes = 0;
    {
        std::ofstream csv(outDir / (std::string(datePrefix) + "_image-decode_release.csv"));
        csv << "uri,file_bytes,width,height,channels_stb,channels_wic,rgba8_bytes,stb_ms_median,wic_ms_median,max_abs_diff,mean_abs_diff\n";
        for (size_t i = 0; i < n; ++i)
        {
            const DecodedImage& a = stbRef[i];
            const DecodedImage& b = wicRef[i];
            int maxDiff = -1;
            double meanDiff = -1.0;
            if (a.width == b.width && a.height == b.height)
            {
                uint64_t sum = 0;
                maxDiff = 0;
                for (size_t k = 0; k < a.rgba.size(); ++k)
                {
                    const int d = std::abs(int(a.rgba[k]) - int(b.rgba[k]));
                    sum += d;
                    maxDiff = std::max(maxDiff, d);
                }
                meanDiff = double(sum) / double(a.rgba.size());
            }
            rgbaBytes += a.rgba.size();
            csv << ref.imageUris[i] << ',' << files[i].size() << ',' << a.width << ',' << a.height << ',' << a.sourceChannels << ','
                << b.sourceChannels << ',' << a.rgba.size() << ',' << Median(stbMs[i]) << ',' << Median(wicMs[i]) << ',' << maxDiff
                << ',' << meanDiff << '\n';
        }
    }

    const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    std::vector<double> stbPar;
    std::vector<double> wicPar;
    for (int r = 0; r < decodeReps; ++r)
    {
        stbPar.push_back(ParallelDecode(files, threads, false, DecodeStb));
        wicPar.push_back(ParallelDecode(files, threads, true, DecodeWic));
    }

    std::printf("images %zu, file bytes %zu, rgba8 bytes %zu\n", n, fileBytes, rgbaBytes);
    std::printf("decode 1 thread  stb median %.1f ms (min %.1f max %.1f)  wic median %.1f ms (min %.1f max %.1f)  n=%d\n",
                Median(stbTotal), Min(stbTotal), Max(stbTotal), Median(wicTotal), Min(wicTotal), Max(wicTotal), decodeReps);
    std::printf("decode %u threads stb median %.1f ms (min %.1f max %.1f)  wic median %.1f ms (min %.1f max %.1f)\n", threads,
                Median(stbPar), Min(stbPar), Max(stbPar), Median(wicPar), Min(wicPar), Max(wicPar));

    {
        std::ofstream csv(outDir / (std::string(datePrefix) + "_image-decode-total_release.csv"));
        csv << "decoder,threads,rep,ms\n";
        for (size_t i = 0; i < stbTotal.size(); ++i)
            csv << "stb_image,1," << i << ',' << stbTotal[i] << '\n';
        for (size_t i = 0; i < wicTotal.size(); ++i)
            csv << "wic,1," << i << ',' << wicTotal[i] << '\n';
        for (size_t i = 0; i < stbPar.size(); ++i)
            csv << "stb_image," << threads << ',' << i << ',' << stbPar[i] << '\n';
        for (size_t i = 0; i < wicPar.size(); ++i)
            csv << "wic," << threads << ',' << i << ',' << wicPar[i] << '\n';
    }

    WicShutdown();
    return 0;
}
