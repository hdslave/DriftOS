// Amp-envelope gain kernels: the vector kernels (base::simd: SSE2 here, NEON under scripts/armel-check.sh) against
// the scalar references bit for bit, every length 0…67, aligned and unaligned.
#include "base/os/Fpu.h"
#include "base/simd/Gain.h"
#include "engine/mod/AmpEnvelopeKernels.h"

#include <catch_amalgamated.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace envk = engine::mod::envk;

namespace
{
std::vector<float> noise(int n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    std::vector<float> v(static_cast<std::size_t>(n) + 4);
    for (auto& x : v)
        x = d(rng);
    return v;
}
bool same(const std::vector<float>& a, const std::vector<float>& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]))
            return false;
    return true;
}

void compare(const envk::KernelSet& x, const envk::KernelSet& y)
{
    const envk::GeoSeed seed {{-0.9f * 0.999f, -0.9f * 0.999f * 0.999f, -0.9f * 0.997003f, -0.9f * 0.996006f},
                             0.996006f};
    for (int n = 0; n <= 67; ++n)
        for (int off = 0; off < 2; ++off)
        {
            INFO("n " << n << " offset " << off);
            std::vector<float> g1(80, 7.0f), g2(80, 7.0f);
            x.fillConstant(g1.data() + off, n, 0.3f);
            y.fillConstant(g2.data() + off, n, 0.3f);
            CHECK(g1 == g2);
            x.fillLinear(g1.data() + off, n, 0.25f, -0.0031f, 17.0f);
            y.fillLinear(g2.data() + off, n, 0.25f, -0.0031f, 17.0f);
            CHECK(same(g1, g2));
            x.fillGeometric(g1.data() + off, n, 1.0f, seed);
            y.fillGeometric(g2.data() + off, n, 1.0f, seed);
            CHECK(same(g1, g2));
            for (const float left : {66.0f, 1411199.0f}) // the last frames of an attack, the first of the longest one
            {
                x.fillCubic(g1.data() + off, n, 0.9f, -0.87f, left, 1.0f / (left + 1.0f));
                y.fillCubic(g2.data() + off, n, 0.9f, -0.87f, left, 1.0f / (left + 1.0f));
                CHECK(same(g1, g2));
            }
            auto l1 = noise(n, 1u + static_cast<unsigned>(n)), r1 = noise(n, 99u + static_cast<unsigned>(n));
            auto l2 = l1, r2 = r1;
            x.applyGain(l1.data() + off, r1.data() + off, g1.data(), n);
            y.applyGain(l2.data() + off, r2.data() + off, g1.data(), n);
            CHECK(l1 == l2);
            CHECK(r1 == r2);
            x.applyConstant(l1.data() + off, r1.data() + off, 0.7f, n);
            y.applyConstant(l2.data() + off, r2.data() + off, 0.7f, n);
            CHECK(l1 == l2);
            CHECK(r1 == r2);
        }
}
} // namespace

TEST_CASE("ampenv.kernels: scalar references compute the documented formulas", "[ampenv]")
{
    const auto& k = envk::scalarKernels();
    float g[9];
    k.fillLinear(g, 9, 1.0f, 0.5f, 1.0f);
    CHECK(g[0] == 1.5f);
    CHECK(g[8] == 5.5f);
    const double rho = 0.9;
    const envk::GeoSeed s {{0.9f, 0.81f, 0.729f, 0.6561f}, static_cast<float>(rho * rho * rho * rho)};
    k.fillGeometric(g, 9, 0.0f, s);
    for (int i = 0; i < 9; ++i)
        CHECK(std::fabs(static_cast<double>(g[i]) - std::pow(rho, i + 1)) < 1e-6);
    k.fillCubic(g, 8, 1.0f, -1.0f, 7.0f, 0.125f); // a whole eight-frame rise from silence
    CHECK(g[0] == 1.0f - 0.875f * 0.875f * 0.875f);
    CHECK(g[3] == 0.875f);
    CHECK(g[7] == 1.0f);
    float l[3] = {1, 2, 3}, r[3] = {-1, -2, -3};
    k.applyGain(l, r, g, 3);
    CHECK(l[1] == 2.0f * g[1]);
    CHECK(r[2] == -3.0f * g[2]);
}

TEST_CASE("ampenv.kernels: the vector kernels match the scalar references bit for bit", "[ampenv][simd]")
{
    const base::os::ScopedDenormalsOff ftz; // the engine's FPU mode (ARMv7 NEON flushes denormals)
    compare(envk::vectorKernels(), envk::scalarKernels());
    CHECK(&envk::vectorKernels() != &envk::scalarKernels());
}

TEST_CASE("ampenv: a held gain and a silent tail preserve both operations bit for bit", "[ampenv][kernels]")
{
    using base::simd::F32x4;
    const std::uint32_t bits[] = {0u, 0x80000000u, 0x80000001u, 0x007fffffu, 0x00800000u, 0x80800000u,
                                  0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u, 0x7fc00005u, 0xffc00003u};
    for (float gain : {0.25f, 0.867f, 1.125f})
        for (int i = 0; i < 12; i += 4)
        {
            float in[4], actual[4], expected[4];
            for (int j = 0; j < 4; ++j)
                in[j] = std::bit_cast<float>(bits[i + j]);
            const auto x = F32x4::load(in), g = F32x4::splat(gain);
            (x * g + F32x4::zero()).store(expected);
            gainWithSilentTail(x, g).store(actual);
            for (int j = 0; j < 4; ++j)
                CHECK(std::bit_cast<std::uint32_t>(actual[j]) == std::bit_cast<std::uint32_t>(expected[j]));
        }
}

TEST_CASE("ampenv: block gain keeps lane order and writes only the channel span", "[ampenv][kernels]")
{
    using base::simd::F32x4;
    constexpr int frames = 64;
    const std::uint32_t special[] = {0u, 0x80000000u, 0x80000001u, 0x007fffffu, 0x00800000u, 0x80800000u,
                                     0x7f800000u, 0xff800000u, 0x7fc00005u, 0xffc00003u};
    for (float gain : {0.25f, 0.867f, 1.125f})
        for (int offset = 0; offset < 4; ++offset)
        {
            CAPTURE(gain, offset);
            alignas(16) float actual[frames + 8], expected[frames + 8];
            for (int i = 0; i < frames + 8; ++i)
                actual[i] = expected[i] = static_cast<float>(i - 32) / 31.0f;
            for (int i = 0; i < 10; ++i)
                actual[offset + i] = expected[offset + i] = std::bit_cast<float>(special[i]);
            const auto g = F32x4::splat(gain);
            for (int i = offset; i < offset + frames; i += 4)
                (F32x4::load(expected + i) * g + F32x4::zero()).store(expected + i);
            base::simd::gainWithSilentTailBlock<frames>(actual + offset, g);
            for (int i = 0; i < frames + 8; ++i)
                CHECK(std::bit_cast<std::uint32_t>(actual[i]) == std::bit_cast<std::uint32_t>(expected[i]));
        }
}
