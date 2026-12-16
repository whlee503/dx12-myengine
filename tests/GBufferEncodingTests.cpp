// G-buffer 노멀 인코딩 후보의 정밀도 (M5-1, 결정 0033). src/Renderer/GBufferEncoding.h (셰이더 판과 같은 식)로
// 단위 노멀을 인코딩 → 타깃 포맷으로 양자화 → 디코딩해 원래 노멀과의 각 오차를 잰다. 결과 표는 MESSAGE로 남는다.
#include "Renderer/GBufferEncoding.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace
{
    using GBufferEncoding::Float2;
    using GBufferEncoding::Float3;

    constexpr uint32_t kSeed = 20261130;
    constexpr int kSamples = 200000;

    // 구 위에 고르게 퍼진 단위 노멀 (가우시안 세 성분을 정규화). 축 근처와 팔면체 접힘선 근처도 섞는다.
    std::vector<Float3> MakeNormals()
    {
        std::mt19937 rng(kSeed);
        std::normal_distribution<float> gaussian(0.0f, 1.0f);
        std::vector<Float3> normals;
        normals.reserve(kSamples + 64);
        for (int i = 0; i < kSamples; ++i)
        {
            Float3 n{ gaussian(rng), gaussian(rng), gaussian(rng) };
            if (n.x * n.x + n.y * n.y + n.z * n.z < 1e-12f)
            {
                continue;
            }
            normals.push_back(GBufferEncoding::Normalize(n));
        }
        // 경계 사례: 축, z = 0 적도(팔면체 접힘선), 남극 근처.
        const Float3 edges[] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 },
            { 0.70710678f, 0.70710678f, 0.0f }, { -0.70710678f, 0.70710678f, 0.0f }, { 0.6f, -0.8f, 0.0f },
            { 0.001f, 0.002f, -1.0f }, { -0.0001f, 0.0f, -1.0f } };
        for (const Float3& e : edges)
        {
            normals.push_back(GBufferEncoding::Normalize(e));
        }
        return normals;
    }

    struct ErrorStats
    {
        double max = 0.0;
        double mean = 0.0;
        double p99 = 0.0;
    };

    template <typename F>
    ErrorStats Measure(const std::vector<Float3>& normals, F&& roundTrip)
    {
        std::vector<double> errors;
        errors.reserve(normals.size());
        double sum = 0.0;
        for (const Float3& n : normals)
        {
            const double e = GBufferEncoding::AngleDegrees(n, roundTrip(n));
            errors.push_back(e);
            sum += e;
        }
        std::sort(errors.begin(), errors.end());
        ErrorStats stats;
        stats.max = errors.back();
        stats.mean = sum / static_cast<double>(errors.size());
        stats.p99 = errors[static_cast<size_t>(0.99 * static_cast<double>(errors.size() - 1))];
        return stats;
    }

    Float3 OctRoundTrip(Float3 n, uint32_t bits)
    {
        const Float2 e = GBufferEncoding::OctEncode(n);
        return GBufferEncoding::OctDecode({ GBufferEncoding::QuantizeUnorm(e.x, bits), GBufferEncoding::QuantizeUnorm(e.y, bits) });
    }

    Float3 XyzUnormRoundTrip(Float3 n, uint32_t bits)
    {
        const auto q = [bits](float v) { return GBufferEncoding::QuantizeUnorm(v * 0.5f + 0.5f, bits) * 2.0f - 1.0f; };
        return GBufferEncoding::Normalize({ q(n.x), q(n.y), q(n.z) });
    }

    Float3 XyzHalfRoundTrip(Float3 n)
    {
        return GBufferEncoding::Normalize({ GBufferEncoding::QuantizeHalf(n.x), GBufferEncoding::QuantizeHalf(n.y), GBufferEncoding::QuantizeHalf(n.z) });
    }

    std::string Row(const char* name, const char* bytes, const ErrorStats& s)
    {
        char line[256];
        std::snprintf(line, sizeof(line), "%-28s %-6s max %.5f deg  p99 %.5f deg  mean %.5f deg", name, bytes, s.max, s.p99, s.mean);
        return line;
    }
}

TEST_CASE("GBuffer octahedral encoding round trip without quantization")
{
    const std::vector<Float3> normals = MakeNormals();
    const ErrorStats s = Measure(normals, [](Float3 n) { return GBufferEncoding::OctDecode(GBufferEncoding::OctEncode(n)); });
    MESSAGE(Row("oct float32 (no quantize)", "-", s));
    CHECK(s.max < 1e-3);
}

TEST_CASE("GBuffer normal precision of layout candidates")
{
    const std::vector<Float3> normals = MakeNormals();
    const ErrorStats oct16 = Measure(normals, [](Float3 n) { return OctRoundTrip(n, 16); });
    const ErrorStats oct10 = Measure(normals, [](Float3 n) { return OctRoundTrip(n, 10); });
    const ErrorStats oct8 = Measure(normals, [](Float3 n) { return OctRoundTrip(n, 8); });
    const ErrorStats xyz10 = Measure(normals, [](Float3 n) { return XyzUnormRoundTrip(n, 10); });
    const ErrorStats xyz8 = Measure(normals, [](Float3 n) { return XyzUnormRoundTrip(n, 8); });
    const ErrorStats xyzHalf = Measure(normals, [](Float3 n) { return XyzHalfRoundTrip(n); });

    MESSAGE("samples " << normals.size() << ", seed " << kSeed);
    MESSAGE(Row("oct R16G16_UNORM (oct-rg16)", "4 B", oct16));
    MESSAGE(Row("xyz R10G10B10A2 (xyz-rgb10a2)", "4 B", xyz10));
    MESSAGE(Row("xyz RGBA16F (xyz-rgba16f)", "8 B", xyzHalf));
    MESSAGE(Row("oct 10+10 in R10G10B10A2", "4 B", oct10));
    MESSAGE(Row("oct R8G8_UNORM", "2 B", oct8));
    MESSAGE(Row("xyz R8G8B8A8_UNORM", "4 B", xyz8));

    // 순서 (결정 0033의 근거): 같은 4바이트에서 octahedral 16+16비트가 xyz 10+10+10비트보다, 8바이트 half xyz보다도 낫다.
    // 채널당 비트가 같으면(10+10 대 10+10+10, 8+8 대 8+8+8) xyz가 낫다: octahedral은 채널 둘에 비트를 모아야 이긴다.
    CHECK(oct16.max < xyz10.max);
    CHECK(oct16.max < xyzHalf.max);
    CHECK(xyz10.max < oct10.max);
    CHECK(xyz8.max < oct8.max);
    // 상한: 양자화 간격에서 나오는 값의 몇 배 안쪽 (회귀 방지).
    CHECK(oct16.max < 0.01);
    CHECK(xyz10.max < 0.5);
    CHECK(xyzHalf.max < 0.1);
}

TEST_CASE("GBuffer half quantization matches float16 spacing")
{
    // [0.5, 1)에서 간격 2^-11, [0.25, 0.5)에서 2^-12.
    CHECK(GBufferEncoding::QuantizeHalf(1.0f) == 1.0f);
    CHECK(GBufferEncoding::QuantizeHalf(0.75f + 1.0f / 8192.0f) == 0.75f);
    CHECK(GBufferEncoding::QuantizeHalf(0.75f + 3.0f / 4096.0f) == 0.75f + 2.0f / 2048.0f); // 1.5칸 → 짝수 칸으로
    CHECK(GBufferEncoding::QuantizeHalf(-0.3f) == -GBufferEncoding::QuantizeHalf(0.3f));
    CHECK(GBufferEncoding::QuantizeUnorm(0.5f, 8) == doctest::Approx(128.0f / 255.0f));
}
