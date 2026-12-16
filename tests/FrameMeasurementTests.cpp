// --measure의 GPU 구간 기록 (src/App/FrameMeasurement, 결정 0035). GPU 없이 돈다: FrameTiming을 직접 채워 넣고 파일을 읽는다.
// - 기존 CSV 열은 그대로이고 새 열(gpu_scopes, gpu_scopes_dropped, gpu_outside_ms)은 뒤에 붙는다.
// - 패스마다의 시간은 _gpu_scopes.csv 긴 형식에 (프레임, 구간)마다 한 행. 같은 이름은 occurrence로, 쉼표가 든 이름은 따옴표로.
// - FrameTiming의 도우미(GpuScopeOccurrence, GpuOutsideScopesMs), Percentiles의 평균.
#include "App/FrameMeasurement.h"
#include "App/Percentiles.h"
#include "Renderer/FrameTiming.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <process.h>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    // M4까지의 CSV 머리 (main a094396). 이 앞부분은 바뀌면 안 된다.
    constexpr const char* kM4Header =
        "frame,section,phase,fif,width,height,flags,cpu_interval_ms,cpu_work_ms,latency_wait_ms,fence_wait_ms,present_ms,"
        "gpu_frame_ms,start_qpc,submit_qpc,gpu_begin_qpc,gpu_end_qpc,"
        "input_qpc,input_latency_ms,gpu_clear_ms,gpu_mesh_ms,gpu_ui_ms,present_id,display_qpc,"
        "cpu_load_ms,objects,draw_mode,ps_iterations,ui,cmd_enqueue_ms,cmd_execute_ms,cmd_count,cmd_bytes,"
        "render_thread,game_lead,game_start_qpc,game_work_ms,game_wait_ms,render_work_ms,render_idle_ms,lead_wait_begun,"
        "barrier_calls,barriers,graph_declare_ms,graph_compile_ms,graph_execute_ms,"
        "transients,transient_heap_bytes,transient_unaliased_bytes,transient_cache_hits,transient_cache_misses,aliasing_barriers,"
        "transient_discards";

    std::vector<std::string> ReadLines(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        std::vector<std::string> lines;
        std::string line;
        while (std::getline(file, line))
        {
            lines.push_back(line);
        }
        return lines;
    }

    std::vector<std::string> SplitCsv(const std::string& line)
    {
        std::vector<std::string> fields;
        std::string field;
        bool quoted = false;
        for (size_t i = 0; i < line.size(); ++i)
        {
            const char c = line[i];
            if (quoted)
            {
                if (c == '"' && i + 1 < line.size() && line[i + 1] == '"')
                {
                    field += '"';
                    ++i;
                }
                else if (c == '"')
                {
                    quoted = false;
                }
                else
                {
                    field += c;
                }
            }
            else if (c == '"')
            {
                quoted = true;
            }
            else if (c == ',')
            {
                fields.push_back(field);
                field.clear();
            }
            else
            {
                field += c;
            }
        }
        fields.push_back(field);
        return fields;
    }

    void SetScope(FrameTiming& timing, uint32_t index, const char* name, double ms, int64_t begin)
    {
        RHI::GpuTimer::Scope& scope = timing.gpu.scopes[index];
        scope.name = name;
        scope.milliseconds = ms;
        scope.qpcBegin = begin;
        scope.qpcEnd = begin + 10;
        timing.gpu.scopeCount = std::max(timing.gpu.scopeCount, index + 1);
    }

    // 프레임 하나: Frame 1.0 ms 안에 Clear 0.1, Shadow 0.2, Shadow 0.3, "Odd, name" 0.05 (+ dropped 2).
    FrameTiming MakeFrame(uint64_t frameIndex)
    {
        FrameTiming timing;
        timing.frameIndex = frameIndex;
        timing.framesInFlight = 2;
        timing.width = 1920;
        timing.height = 1080;
        timing.startQpc = 1000 + static_cast<int64_t>(frameIndex) * 1000;
        timing.nextStartQpc = timing.startQpc + 1000;
        timing.inputSampleQpc = timing.startQpc + 1;
        timing.submitQpc = timing.startQpc + 2;
        timing.collectQpc = timing.startQpc + 5000;
        SetScope(timing, 0, "Frame", 1.0, timing.submitQpc + 1);
        SetScope(timing, 1, "Clear", 0.1, timing.submitQpc + 1);
        SetScope(timing, 2, "Shadow", 0.2, timing.submitQpc + 2);
        SetScope(timing, 3, "Shadow", 0.3, timing.submitQpc + 3);
        SetScope(timing, 4, "Odd, name", 0.05, timing.submitQpc + 4);
        timing.gpu.droppedScopes = 2;
        return timing;
    }
}

TEST_CASE("FrameTiming helpers: same-name occurrences and the part of Frame outside the pass scopes")
{
    const FrameTiming timing = MakeFrame(0);
    CHECK(timing.GpuScopeOccurrence(0) == 1);
    CHECK(timing.GpuScopeOccurrence(1) == 1);
    CHECK(timing.GpuScopeOccurrence(2) == 1);
    CHECK(timing.GpuScopeOccurrence(3) == 2);
    CHECK(timing.GpuOutsideScopesMs() == doctest::Approx(1.0 - 0.65));

    FrameTiming onlyFrame;
    SetScope(onlyFrame, 0, "Frame", 1.0, 0);
    CHECK(onlyFrame.GpuOutsideScopesMs() < 0.0);
}

TEST_CASE("Percentiles: mean next to the median and nearest-rank p95")
{
    std::vector<double> values{ 0.001, 0.001, 0.002, 0.001, 0.002 };
    const Percentiles p = ComputePercentiles(values);
    CHECK(p.median == doctest::Approx(0.001));
    CHECK(p.p95 == doctest::Approx(0.002));
    CHECK(p.mean == doctest::Approx(0.0014));
}

namespace
{
    // 실행마다 다른 임시 폴더 (두 빌드의 ctest를 동시에 돌려도 부딪치지 않게, M5-3).
    std::filesystem::path UniqueTempDirectory(std::string_view prefix)
    {
        const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        return std::filesystem::temp_directory_path() / std::format("{}_{}_{}_{}", prefix, _getpid(), std::random_device{}(), ticks);
    }
}

TEST_CASE("--measure keeps the M4 columns, appends the scope columns and writes every GPU scope to the long file")
{
    const std::filesystem::path dir = UniqueTempDirectory("myengine_measurement_test");
    std::filesystem::remove_all(dir);
    const std::filesystem::path path = dir / "run.csv";
    CHECK(FrameMeasurement::ScopesPathFor(path) == dir / "run_gpu_scopes.csv");

    {
        FrameMeasurement measurement;
        REQUIRE(measurement.Open(path));
        measurement.SetConditions(0, {});
        for (uint64_t frame = 0; frame < 3; ++frame)
        {
            measurement.Add(MakeFrame(frame));
        }
        measurement.Finish();
    }

    const std::vector<std::string> main = ReadLines(path);
    REQUIRE(main.size() == 4);
    CHECK(main[0] == std::string(kM4Header) + ",gpu_scopes,gpu_scopes_dropped,gpu_outside_ms");
    const std::vector<std::string> header = SplitCsv(main[0]);
    const std::vector<std::string> row = SplitCsv(main[1]);
    REQUIRE(row.size() == header.size());
    const auto column = [&](const char* name) -> std::string
    {
        for (size_t i = 0; i < header.size(); ++i)
        {
            if (header[i] == name)
            {
                return row[i];
            }
        }
        FAIL("no column ", name);
        return {};
    };
    CHECK(column("gpu_frame_ms") == "1.0000");
    CHECK(column("gpu_clear_ms") == "0.1000"); // 이름이 같은 패스가 있으면 M1~M4 열이 그대로 찬다
    CHECK(column("gpu_mesh_ms").empty());
    CHECK(column("gpu_scopes") == "5");
    CHECK(column("gpu_scopes_dropped") == "2");
    CHECK(column("gpu_outside_ms") == "0.3500");

    const std::vector<std::string> scopes = ReadLines(FrameMeasurement::ScopesPathFor(path));
    REQUIRE(scopes.size() == 1 + 3 * 5);
    CHECK(scopes[0] == "frame,section,phase,scope,name,occurrence,gpu_ms,gpu_begin_qpc,gpu_end_qpc");
    const std::vector<std::string> first = SplitCsv(scopes[1]);
    REQUIRE(first.size() == 9);
    CHECK(first[0] == "0");
    CHECK(first[3] == "0");
    CHECK(first[4] == "Frame");
    CHECK(first[5] == "1");
    CHECK(first[6] == "1.0000");
    const std::vector<std::string> secondShadow = SplitCsv(scopes[4]);
    CHECK(secondShadow[3] == "3");
    CHECK(secondShadow[4] == "Shadow");
    CHECK(secondShadow[5] == "2");
    CHECK(secondShadow[6] == "0.3000");
    CHECK(scopes[5].find("\"Odd, name\"") != std::string::npos);
    CHECK(SplitCsv(scopes[5])[4] == "Odd, name");
    std::filesystem::remove_all(dir);
}
