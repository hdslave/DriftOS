// Stretch kernels (dsp/stretch/StretchKernels.h, StretchFft.h): the scalar references against plain maths, the FFT
// against a direct DFT, and the vector kernels (base::simd: SSE2 here, NEON under scripts/armel-check.sh) against the
// scalar references bit for bit on random data for every length 0…67, aligned and unaligned.
#include "base/os/Fpu.h"
#include "dsp/stretch/StretchFft.h"
#include "dsp/stretch/StretchKernels.h"
#include "dsp/stretch/WsolaStretcher.h"
#include "unit/dsp/StretchHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numeric>
#include <random>
#include <string>
#include <vector>

namespace
{
namespace k = dsp::stretch::kernels;

std::vector<float> noise(int n, unsigned seed, float scale = 1.0f)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-scale, scale);
    std::vector<float> v(static_cast<std::size_t>(n) + 1);
    for (auto& x : v)
        x = d(rng);
    return v;
}
bool close(double a, double b, double tol) { return std::fabs(a - b) <= tol * std::max(1.0, std::fabs(b)); }
} // namespace

TEST_CASE("stretch kernels: scalar references", "[stretch][kernels]")
{
    const auto a = noise(67, 1), b = noise(67, 2), w = noise(67, 3);
    for (int n : {0, 1, 3, 4, 5, 64, 67})
    {
        INFO("n = " << n);
        double ref = 0.0;
        for (int i = 0; i < n; ++i)
            ref += static_cast<double>(a[i]) * static_cast<double>(b[i]);
        CHECK(close(static_cast<double>(k::scalar::dot(a.data(), b.data(), n)), ref, 1e-5));
        std::vector<float> d(68, 0.25f);
        k::scalar::mulWindow(d.data(), a.data(), w.data(), n);
        for (int i = 0; i < n; ++i)
            CHECK(d[i] == a[i] * w[i]);
        k::scalar::addWindowed(d.data(), b.data(), w.data(), n);
        for (int i = 0; i < n; ++i)
            CHECK(d[i] == a[i] * w[i] + b[i] * w[i]);
    }
    // atan2 against the library, every quadrant, the axes and (0, 0).
    std::vector<float> ys, xs;
    for (int i = 0; i < 400; ++i)
    {
        const double ang = -k::kPiD + 2.0 * k::kPiD * i / 399.0;
        const double r = 1.0e-3 + i * 0.01;
        ys.push_back(static_cast<float>(r * std::sin(ang)));
        xs.push_back(static_cast<float>(r * std::cos(ang)));
    }
    for (float v : {0.0f, 1.0f, -1.0f})
        for (float u : {0.0f, 2.0f, -2.0f})
        {
            ys.push_back(v);
            xs.push_back(u);
        }
    std::vector<float> out(ys.size());
    k::scalar::atan2(out.data(), ys.data(), xs.data(), static_cast<int>(ys.size()));
    for (std::size_t i = 0; i < ys.size(); ++i)
    {
        INFO("y " << ys[i] << " x " << xs[i]);
        const double ref = (ys[i] == 0.0f && xs[i] == 0.0f) ? 0.0 : std::atan2(static_cast<double>(ys[i]), static_cast<double>(xs[i]));
        double d = std::fabs(static_cast<double>(out[i]) - ref);
        d = std::min(d, std::fabs(d - 2.0 * k::kPiD)); // ±π is the same angle
        CHECK(d < 1.0e-6);
    }
    // sinCos and princarg.
    for (int i = -1000; i <= 1000; ++i)
    {
        const float th = static_cast<float>(i) * (k::kPi / 1000.0f);
        float s = 0, c = 0;
        k::sinCos(th, s, c);
        CHECK(std::fabs(static_cast<double>(s) - std::sin(static_cast<double>(th))) < 4e-7);
        CHECK(std::fabs(static_cast<double>(c) - std::cos(static_cast<double>(th))) < 4e-7);
        const float wrapped = k::princarg(th + 6.0f * k::kTwoPi);
        const float diff = std::fabs(wrapped - th);
        CHECK((diff < 1e-4f || std::fabs(diff - k::kTwoPi) < 1e-4f)); // ±π are the same angle
        CHECK(std::fabs(k::princarg(th * 37.0f)) <= k::kPi + 1e-5f);
    }
}

TEST_CASE("stretch kernels: the FFT matches a direct DFT and inverts", "[stretch][kernels]")
{
    for (int n : {4, 8, 64, 1024})
    {
        INFO("N = " << n);
        dsp::stretch::StretchFft fft;
        fft.prepare(n);
        REQUIRE(fft.size() == n);
        const auto xr = noise(n, 7u + static_cast<unsigned>(n)), xi = noise(n, 9u + static_cast<unsigned>(n));
        std::vector<float> re(xr.begin(), xr.begin() + n), im(xi.begin(), xi.begin() + n);
        fft.forward(re.data(), im.data());
        double worst = 0.0;
        for (int kk = 0; kk < n; ++kk)
        {
            double sr = 0.0, si = 0.0;
            for (int t = 0; t < n; ++t)
            {
                const double a = -2.0 * k::kPiD * kk * t / n;
                sr += static_cast<double>(xr[static_cast<std::size_t>(t)]) * std::cos(a) - static_cast<double>(xi[static_cast<std::size_t>(t)]) * std::sin(a);
                si += static_cast<double>(xr[static_cast<std::size_t>(t)]) * std::sin(a) + static_cast<double>(xi[static_cast<std::size_t>(t)]) * std::cos(a);
            }
            worst = std::max({worst, std::fabs(sr - static_cast<double>(re[static_cast<std::size_t>(kk)])),
                              std::fabs(si - static_cast<double>(im[static_cast<std::size_t>(kk)]))});
        }
        CHECK(worst < 1e-4 * n);
        fft.inverse(re.data(), im.data());
        for (int t = 0; t < n; ++t)
        {
            CHECK(std::fabs(re[static_cast<std::size_t>(t)] / static_cast<float>(n) - xr[static_cast<std::size_t>(t)]) < 1e-5f);
            CHECK(std::fabs(im[static_cast<std::size_t>(t)] / static_cast<float>(n) - xi[static_cast<std::size_t>(t)]) < 1e-5f);
        }
    }
}

TEST_CASE("stretch kernels: the vector kernels match the scalar references bit for bit", "[stretch][kernels][simd]")
{
    // The engine's FPU mode: ARMv7 NEON always flushes denormals, so the scalar VFP must too for equal bits.
    const base::os::ScopedDenormalsOff ftz;
    namespace s = k::scalar;
    namespace v = k::vector;
    const auto same = [](const std::vector<float>& a, const std::vector<float>& b) {
        REQUIRE(a.size() == b.size());
        for (std::size_t i = 0; i < a.size(); ++i)
            if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]))
                return false;
        return true;
    };
    for (int n = 0; n <= 67; ++n)
        for (int offset = 0; offset <= 1; ++offset)
        {
            INFO("n = " << n << ", offset = " << offset);
            const auto x = noise(n, 11u + static_cast<unsigned>(n)), y = noise(n, 13u + static_cast<unsigned>(n));
            const auto w = noise(n, 17u + static_cast<unsigned>(n)), z = noise(n, 19u + static_cast<unsigned>(n));
            const float* a = x.data() + offset;
            const float* b = y.data() + offset;
            CHECK(std::bit_cast<std::uint32_t>(s::dot(a, b, n)) == std::bit_cast<std::uint32_t>(v::dot(a, b, n)));
            std::vector<float> d1(x.size(), 0.5f), d2(x.size(), 0.5f);
            s::mulWindow(d1.data() + offset, a, w.data() + offset, n);
            v::mulWindow(d2.data() + offset, a, w.data() + offset, n);
            CHECK(d1 == d2);
            s::addWindowed(d1.data() + offset, b, w.data() + offset, n);
            v::addWindowed(d2.data() + offset, b, w.data() + offset, n);
            CHECK(d1 == d2);
            std::vector<float> m1(x.size()), m2(x.size());
            s::magSq(m1.data(), a, b, n);
            v::magSq(m2.data(), a, b, n);
            CHECK(same(m1, m2));
            s::atan2(m1.data(), a, b, n);
            v::atan2(m2.data(), a, b, n);
            CHECK(same(m1, m2));
            std::vector<float> r1(x.begin(), x.end()), i1(y.begin(), y.end()), r2 = r1, i2 = i1;
            s::rotate(r1.data() + offset, i1.data() + offset, w.data() + offset, z.data() + offset, n);
            v::rotate(r2.data() + offset, i2.data() + offset, w.data() + offset, z.data() + offset, n);
            CHECK(same(r1, r2));
            CHECK(same(i1, i2));
        }
    // One FFT stage: half = 4, 8, 32 over 64 points.
    for (int half : {4, 8, 32})
    {
        INFO("half = " << half);
        const auto xr = noise(64, 23), xi = noise(64, 29), wr = noise(half, 31), wi = noise(half, 37);
        std::vector<float> r1(xr.begin(), xr.begin() + 64), i1(xi.begin(), xi.begin() + 64), r2 = r1, i2 = i1;
        s::butterflies(r1.data(), i1.data(), wr.data(), wi.data(), half, 64);
        v::butterflies(r2.data(), i2.data(), wr.data(), wi.data(), half, 64);
        CHECK(same(r1, r2));
        CHECK(same(i1, i2));
    }
    // atan2 at the special values: zeros of both signs, the axes, equal magnitudes, tiny and large values.
    const float vals[] = {0.0f, -0.0f, 1.0f, -1.0f, 1e-30f, -1e-30f, 1e-20f, 3.0f, -3.0f, 1e20f, -1e20f, 0.5f};
    std::vector<float> ys, xs;
    for (const float yv : vals)
        for (const float xv : vals)
        {
            ys.push_back(yv);
            xs.push_back(xv);
        }
    std::vector<float> o1(ys.size()), o2(ys.size());
    s::atan2(o1.data(), ys.data(), xs.data(), static_cast<int>(ys.size()));
    v::atan2(o2.data(), ys.data(), xs.data(), static_cast<int>(ys.size()));
    CHECK(same(o1, o2));
}

TEST_CASE("stretch kernels: the overlap, the sums, the powers and the steepest step match their references bit for bit",
          "[stretch][kernels][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    namespace s = k::scalar;
    namespace v = k::vector;
    constexpr float kUntouched = 7.0f;
    const auto same = [](const std::vector<float>& a, const std::vector<float>& b) {
        return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
    };
    for (int n = 0; n <= 67; ++n)
        for (int offset = 0; offset <= 1; ++offset)
        {
            INFO("n = " << n << ", offset = " << offset);
            const auto u = static_cast<unsigned>(n);
            auto x = noise(2 * n + 1, 51u + u);
            const auto w = noise(2 * n + 1, 53u + u), t = noise(n + 1, 57u + u), y = noise(n + 1, 59u + u);
            if (n > 0) // a silent end: its products are zeros of either sign, and the tail never has a −0
                std::fill(x.begin() + 2 * n - n / 2, x.end(), 0.0f);
            std::vector<float> o1(t.size() + 1, kUntouched), o2 = o1, t1 = t, t2 = t;
            s::overlapAdd(o1.data() + offset, t1.data() + offset, x.data() + offset, w.data() + offset, n);
            v::overlapAdd(o2.data() + offset, t2.data() + offset, x.data() + offset, w.data() + offset, n);
            CHECK(same(o1, o2));
            CHECK(same(t1, t2));
            CHECK(o2[static_cast<std::size_t>(n + offset)] == kUntouched);
            for (int i = 0; i < n; ++i)
            {
                const auto at = static_cast<std::size_t>(i + offset), later = at + static_cast<std::size_t>(n);
                REQUIRE(o1[at] == t[at] + x[at] * w[at]);
                REQUIRE(t1[at] == x[later] * w[later]);
                REQUIRE((t2[at] != 0.0f || ! std::signbit(t2[at])));
            }
            s::sum(o1.data() + offset, t.data() + offset, y.data() + offset, n);
            v::sum(o2.data() + offset, t.data() + offset, y.data() + offset, n);
            CHECK(same(o1, o2));
            CHECK(o2[static_cast<std::size_t>(n + offset)] == kUntouched);
            for (int i = offset; i < n + offset; ++i)
                REQUIRE(o1[static_cast<std::size_t>(i)] == t[static_cast<std::size_t>(i)] + y[static_cast<std::size_t>(i)]);
        }
    for (int n = 0; n <= 68; n += 4)
        for (int offset = 0; offset <= 1; ++offset)
        {
            INFO("n = " << n << ", offset = " << offset);
            const auto x = noise(4 * n + 1, 71u + static_cast<unsigned>(n));
            std::vector<float> o1(static_cast<std::size_t>(n) + 2, kUntouched), o2 = o1;
            s::quarter(o1.data() + offset, x.data() + offset, n);
            v::quarter(o2.data() + offset, x.data() + offset, n);
            CHECK(same(o1, o2));
            CHECK(o2[static_cast<std::size_t>(n + offset)] == kUntouched);
            for (int window : {4, 12, 32, 64, 128})
            {
                const auto y = noise(window + n + 1, 73u + static_cast<unsigned>(window));
                std::vector<float> p1(static_cast<std::size_t>(n) + 3, kUntouched), p2 = p1;
                s::windowPowers(p1.data() + offset, y.data() + offset, window, n);
                v::windowPowers(p2.data() + offset, y.data() + offset, window, n);
                CHECK(same(p1, p2));
                CHECK(p2[static_cast<std::size_t>(n + offset) + 1] == kUntouched);
                for (int m = 0; m <= n; ++m)
                {
                    const float* const from = y.data() + offset + m;
                    REQUIRE(p1[static_cast<std::size_t>(offset + m)] ==
                            Catch::Approx(s::dot(from, from, window)).epsilon(1e-5));
                }
            }
        }
    for (int n : {0, 8, 16, 64, 128})
        for (int peak = 0; peak < n; ++peak) // the steepest step at every place in turn
        {
            INFO("n = " << n << ", peak = " << peak);
            auto l = noise(n + 1, 61u, 0.1f), r = noise(n + 1, 67u, 0.1f);
            for (int i = peak + 1; i <= n; ++i)
                l[static_cast<std::size_t>(i)] += 1.0f;
            float most = 0.0f;
            for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i)
                most = std::max(most, std::fabs(l[i + 1] - l[i]) + std::fabs(r[i + 1] - r[i]));
            REQUIRE(s::steepest(l.data(), r.data(), n) == most);
            REQUIRE(v::steepest(l.data(), r.data(), n) == most);
        }
}

TEST_CASE("stretch kernels: dotRun is dot at every offset of the run, bit for bit", "[stretch][kernels][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    namespace s = k::scalar;
    namespace v = k::vector;
    const auto bits = [](float x) { return std::bit_cast<std::uint32_t>(x); };
    int fours = 0, leftovers = 0, tails = 0;
    for (int n : {0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 67})
        for (int stride : {1, 2, 3, 4})
            for (int count : {0, 1, 2, 3, 4, 5, 7, 8, 9, 13})
                for (int offset = 0; offset <= 1; ++offset)
                {
                    INFO("n = " << n << ", stride = " << stride << ", count = " << count << ", offset = " << offset);
                    const auto x = noise(n + stride * count + 2, 41u + static_cast<unsigned>(n * 7 + stride));
                    const auto y = noise(n + 2, 43u + static_cast<unsigned>(n + count));
                    const float* a = x.data() + offset;
                    const float* b = y.data() + offset;
                    std::vector<float> o1(static_cast<std::size_t>(count) + 1, 7.0f), o2 = o1;
                    s::dotRun(a, stride, b, n, o1.data(), count);
                    v::dotRun(a, stride, b, n, o2.data(), count);
                    for (int j = 0; j < count; ++j)
                    {
                        const std::uint32_t one = bits(s::dot(a + j * stride, b, n));
                        REQUIRE(bits(v::dot(a + j * stride, b, n)) == one);
                        REQUIRE(bits(o1[static_cast<std::size_t>(j)]) == one);
                        REQUIRE(bits(o2[static_cast<std::size_t>(j)]) == one);
                    }
                    CHECK(o1[static_cast<std::size_t>(count)] == 7.0f); // nothing written past the run
                    CHECK(o2[static_cast<std::size_t>(count)] == 7.0f);
                    fours += count / 4;
                    leftovers += count % 4;
                    tails += n % 4 != 0 && count > 0 ? 1 : 0;
                }
    CHECK(fours > 1000);     // groups of four sums side by side
    CHECK(leftovers > 1000); // the sums after the last whole group
    CHECK(tails > 500);      // lengths that are not whole vectors
}

TEST_CASE("stretch: the WSOLA search finds the same offset from runs of correlations as from one at a time",
          "[stretch][wsola][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    namespace w = dsp::stretch::wsola;
    struct Geo
    {
        int overlap, delta, step;
    };
    // The stretcher's four (two tiers at W = 1024 and 2048), then shapes it does not use: a search that is not a
    // whole number of steps wide, an odd step (the run does not apply to the coarse pass), a small one.
    const Geo geos[] = {{512, 256, 4}, {512, 128, 8}, {1024, 512, 4}, {1024, 256, 8}, {64, 30, 4}, {64, 32, 5}, {48, 16, 2}};
    std::mt19937 rng(77);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    int moved = 0, atEdge = 0, searches = 0;
    for (const Geo& g : geos)
    {
        const int span = 2 * g.delta + g.overlap;
        std::vector<float> region(static_cast<std::size_t>(span) + 1), tmpl(static_cast<std::size_t>(g.overlap));
        std::vector<float> rd1(static_cast<std::size_t>(span / 2)), td1(static_cast<std::size_t>(g.overlap / 2)), rd2 = rd1, td2 = td1;
        std::vector<double> ed1(static_cast<std::size_t>(span / 2) + 1), e1(static_cast<std::size_t>(span) + 1), ed2 = ed1, e2 = e1;
        std::vector<float> c1(static_cast<std::size_t>(w::corrSize(g.delta, g.step)) + 1, 9.0f), c2 = c1;
        const int trials = g.overlap >= 512 ? 10 : 60;
        for (int kind = 0; kind < 8; ++kind)
            for (int trial = 0; trial < trials; ++trial)
            {
                INFO("overlap " << g.overlap << ", delta " << g.delta << ", step " << g.step << ", kind " << kind << ", trial " << trial);
                const float period = 16.0f + 200.0f * (uni(rng) + 1.0f), phase = 3.0f * uni(rng);
                // Where the template lies in the region. Kind 5 puts it on a coarse candidate (the coarse pass looks
                // every `step` frames, and noise matches at one offset only).
                int shift = static_cast<int>(static_cast<float>(g.delta) * uni(rng));
                if (kind == 5)
                    shift = -g.delta + g.step * static_cast<int>(rng() % static_cast<unsigned>(2 * g.delta / g.step + 1));
                for (int i = 0; i <= span; ++i)
                {
                    const float t = static_cast<float>(i);
                    float v = 0.0f;
                    switch (kind)
                    {
                        case 0: v = uni(rng); break;                                                  // noise
                        case 1: v = std::sin(6.2831853f * t / period + phase) + 0.01f * uni(rng); break; // a tone
                        case 2: v = std::sin(6.2831853f * t / period) + 0.7f * std::sin(6.2831853f * t / (0.37f * period)); break;
                        case 3: v = uni(rng) * std::exp(-t / (0.3f * static_cast<float>(span))); break; // a decay
                        case 4: v = 1.0e-7f * uni(rng); break;                                        // near silence
                        case 5: v = uni(rng); break;                                                  // the template cut out of it
                        case 6: v = std::sin(6.2831853f * t / 32.0f); break; // an exact period: equal scores many times
                        default: v = (i / 24) % 2 == 0 ? 0.5f : -0.5f; break; // a square: ties and flat stretches
                    }
                    region[static_cast<std::size_t>(i)] = v;
                }
                for (int i = 0; i < g.overlap; ++i)
                    tmpl[static_cast<std::size_t>(i)] =
                        kind == 5 || kind == 1 || kind == 6 ? region[static_cast<std::size_t>(g.delta + shift + i)] : uni(rng);
                // Scratch memory as the last search left it, or dirtied: neither form may read what it did not write.
                if (trial % 3 == 0)
                {
                    std::fill(c1.begin(), c1.end(), 9.0f);
                    std::fill(c2.begin(), c2.end(), -9.0f);
                    std::fill(e1.begin(), e1.end(), 123.0);
                    std::fill(ed2.begin(), ed2.end(), -55.0);
                }
                const w::Scratch s1 {rd1.data(), td1.data(), ed1.data(), e1.data(), c1.data()};
                const w::Scratch s2 {rd2.data(), td2.data(), ed2.data(), e2.data(), c2.data()};
                const int run = w::bestOffset(tmpl.data(), region.data(), g.overlap, g.delta, g.step, s1);
                const int direct = w::bestOffsetDirect(tmpl.data(), region.data(), g.overlap, g.delta, g.step, s2);
                REQUIRE(run == direct);
                REQUIRE(run >= -g.delta);
                REQUIRE(run <= g.delta);
                if (kind == 5 && g.step % 2 == 0)
                    REQUIRE(run == shift); // the cut-out is found where it was taken
                moved += run != 0 ? 1 : 0;
                atEdge += run == -g.delta || run == g.delta ? 1 : 0;
                ++searches;
            }
    }
    CHECK(searches == 8 * (4 * 10 + 3 * 60));
    CHECK(moved > searches / 2); // most searches move the grain
    CHECK(atEdge > 0);           // some to the search's limit
}

TEST_CASE("stretch kernels: hermiteRun in four lanes is the frame-by-frame resampler, bit for bit",
          "[stretch][kernels][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    namespace s = k::scalar;
    namespace v = k::vector;
    std::mt19937_64 rng(91);
    // Pitch steps: the stretcher's range and its ends, one just off 1, and steps far outside it.
    const double steps[] = {0.5, 0.7071067811865476, 0.999, 1.0, 1.0000001, 1.3348398541700344, 2.0, 0.013, 7.9};
    int groups = 0, tails = 0, wholeStarts = 0;
    for (int n : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 16, 17, 31, 32, 33, 63, 64, 65, 67})
        for (const double step : steps)
            for (int channels = 1; channels <= 2; ++channels)
                for (int offset = 0; offset <= 1; ++offset)
                {
                    INFO("n = " << n << ", step = " << step << ", channels = " << channels << ", offset = " << offset);
                    const auto st = static_cast<std::int64_t>(step * 4294967296.0);
                    std::int64_t pos = (static_cast<std::int64_t>(1 + rng() % 3) << 32) | static_cast<std::int64_t>(rng() & 0xffffffffu);
                    // Exercise both octave shortcuts at every run length, including
                    // scalar tails, and keep fractional starts for the general path.
                    if ((offset == 0 && (step == 0.5 || step == 2.0)) || rng() % 5 == 0)
                        pos &= ~std::int64_t {0xffffffff}; // on a frame: the fraction is 0
                    else if (rng() % 7 == 0)
                        pos |= 0xffffffff; // the largest fraction
                    wholeStarts += (pos & 0xffffffff) == 0 ? 1 : 0;
                    const int frames = static_cast<int>((pos + std::max(n - 1, 0) * st) >> 32) + 4;
                    const auto xl = noise(frames + 2, static_cast<unsigned>(rng())), xr = noise(frames + 2, static_cast<unsigned>(rng()));
                    const float* x[2] = {xl.data() + offset, xr.data() + offset};
                    std::vector<float> a1(static_cast<std::size_t>(n) + 1, 5.0f), b1 = a1, a2 = a1, b2 = a1;
                    float* d1[2] = {a1.data(), b1.data()};
                    float* d2[2] = {a2.data(), b2.data()};
                    s::hermiteRun(d1, x, channels, pos, st, n);
                    v::hermiteRun(d2, x, channels, pos, st, n);
                    for (int i = 0; i < n; ++i)
                    {
                        const auto u = static_cast<std::size_t>(i);
                        REQUIRE(std::bit_cast<std::uint32_t>(a1[u]) == std::bit_cast<std::uint32_t>(a2[u]));
                        REQUIRE(std::bit_cast<std::uint32_t>(b1[u]) == std::bit_cast<std::uint32_t>(b2[u]));
                        if (channels == 1)
                            REQUIRE(b2[u] == 5.0f); // the second channel is not touched
                    }
                    CHECK(a2[static_cast<std::size_t>(n)] == 5.0f); // nothing written past the run
                    CHECK(b2[static_cast<std::size_t>(n)] == 5.0f);
                    groups += n / 4;
                    tails += n % 4;
                }
    CHECK(groups > 2000);
    CHECK(tails > 500);
    CHECK(wholeStarts > 50);
}

TEST_CASE("stretch: the grouped resampler and search give the reference paths' output, bit for bit",
          "[stretch][wsola][simd]")
{
    using dsp::stretch::GrainStretcher;
    struct Config
    {
        const char* backend;
        double rate;
        int channels, tier;
    };
    // WSOLA in its four geometries (two tiers, W = 1024 and 2048), mono and stereo; the other grain backend once (it
    // shares the resampler).
    const Config configs[] = {{"wsola", 44100.0, 2, 0}, {"wsola", 44100.0, 2, 1}, {"wsola", 44100.0, 1, 0},
                              {"wsola", 96000.0, 2, 0}, {"wsola", 96000.0, 1, 1}, {"pvoc", 44100.0, 2, 0}};
    // Tones, a noise burst, a quiet stretch and an onset, different in the two channels.
    constexpr int kIn = 200000;
    std::vector<float> inL(kIn), inR(kIn);
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    for (int i = 0; i < kIn; ++i)
    {
        const auto t = static_cast<float>(i);
        const bool burst = (i / 9000) % 4 == 1, quiet = (i / 9000) % 4 == 3;
        const float tone = 0.4f * std::sin(0.031f * t) + 0.2f * std::sin(0.0731f * t + 1.0f);
        inL[static_cast<std::size_t>(i)] = quiet ? 0.0f : (burst ? 0.5f * uni(rng) : tone);
        // A silent inverted channel exercises the sign of zero in the fused overlap.
        inR[static_cast<std::size_t>(i)] = quiet ? -0.0f : (burst ? 0.5f * uni(rng) : 0.3f * std::sin(0.047f * t));
    }
    for (const Config& c : configs)
    {
        INFO(c.backend << " at " << c.rate << " Hz, " << c.channels << " channel(s), tier " << c.tier);
        const auto make = dsp::stretch::findBackend(c.backend);
        REQUIRE(make != nullptr);
        std::unique_ptr<dsp::stretch::TimeStretcher> grouped = make(), reference = make();
        auto* ref = dynamic_cast<GrainStretcher*>(reference.get());
        REQUIRE(ref != nullptr);
        ref->useReferencePaths(true);
        // Pitch 1 (the copy), time only, pitch only, both, the range's corners, then both sweeping every block; a
        // new note (reset) twice on the way.
        const auto schedule = [&](int b, dsp::stretch::TimeStretcher& s)
        {
            if (b == 0)
            {
                s.setQuality(c.tier);
                s.setRatios(1.0, 1.0);
                s.reset();
            }
            else if (b == 60)
                s.setRatios(1.25, 1.0);
            else if (b == 120)
                s.setRatios(1.0, 1.3348398541700344);
            else if (b == 180)
                s.setRatios(0.8, 0.7071067811865476);
            else if (b == 240)
                s.setRatios(0.25, 2.0);
            else if (b == 270)
                s.setRatios(4.0, 0.5);
            else if (b == 300 || b == 520)
                s.reset();
            else if (b > 330)
                s.setRatios(0.5 + 1.5 * (0.5 + 0.5 * std::sin(b * 0.05)), std::exp2((b % 97 - 48) / 48.0));
        };
        for (auto* s : {grouped.get(), reference.get()})
            s->prepare(c.rate, 64, c.channels);
        constexpr int kOut = 64 * 640;
        const auto a = stretchtest::run(*grouped, inL, inR, kOut, 64, schedule);
        const auto b = stretchtest::run(*reference, inL, inR, kOut, 64, schedule);
        CHECK_FALSE(a.allocated);
        REQUIRE(a.consumedAt == b.consumedAt);
        int differing = 0;
        double energy = 0.0;
        for (std::size_t i = 0; i < a.l.size(); ++i)
        {
            differing += std::bit_cast<std::uint32_t>(a.l[i]) != std::bit_cast<std::uint32_t>(b.l[i]) ? 1 : 0;
            if (c.channels == 2)
                differing += std::bit_cast<std::uint32_t>(a.r[i]) != std::bit_cast<std::uint32_t>(b.r[i]) ? 1 : 0;
            energy += static_cast<double>(a.l[i]) * static_cast<double>(a.l[i]);
        }
        CHECK(differing == 0);
        CHECK(energy > 100.0); // it sounded
    }
}

// Spread mode (DECK tracks): the caller has resampled to the pitch already, `l` and `r` are at that.
namespace
{
struct Spread
{
    std::vector<float> l, r;
    int mostFed = 0;       // input frames in one call
    std::size_t fed = 0;
};

// Fed what framesNeeded() and framesToSpare() say, or (late, after the start) only the first; now and then in odd blocks.
Spread runSpread(const std::vector<float>& l, const std::vector<float>& r, double ratio, int tier, int frames,
                 bool late = false, bool odd = false)
{
    dsp::stretch::WsolaStretcher s;
    s.setSpread(true);
    s.setQuality(tier);
    s.prepare(44100.0, 64, 2);
    s.setRatios(ratio, 1.0);
    s.reset();
    Spread out;
    std::mt19937 cut(3);
    for (int made = 0; made < frames;)
    {
        const int n = odd && cut() % 8 == 0 ? 1 + static_cast<int>(cut() % 64) : 64;
        const auto fed = out.fed;
        float a[64], b[64];
        float* const to[2] = {a, b};
        const auto give = [&](int count, bool ahead) {
            CHECK(count <= s.maxInputFrames());
            REQUIRE(out.fed + static_cast<std::size_t>(count) <= l.size());
            const float* const in[2] = {l.data() + out.fed, r.data() + out.fed};
            CHECK(std::abs(s.soundsIn() - (static_cast<double>(out.fed) * ratio - made)) < 1.0); // a mean pace of `ratio`
            if (ahead)
                s.feed(in, count);
            else
                REQUIRE(s.process(in, count, to, n) == n);
            out.fed += static_cast<std::size_t>(count);
        };
        const bool most = late && ! s.starting();
        give(s.framesNeeded(n), false);
        made += n;
        for (int more = most ? 0 : s.framesToSpare(); more > 0; more = s.framesToSpare())
            give(more, true);
        out.mostFed = std::max(out.mostFed, static_cast<int>(out.fed - fed));
        out.l.insert(out.l.end(), a, a + n);
        out.r.insert(out.r.end(), b, b + n);
    }
    return out;
}
} // namespace

TEST_CASE("stretch: in spread mode the output does not depend on when the parts of a grain are made", "[stretch][wsola]")
{
    constexpr int kIn = 200000;
    std::vector<float> l(kIn), r(kIn);
    std::mt19937 rng(8);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    for (int i = 0; i < kIn; ++i)
    {
        // Bass alone, tones with drums, and opposite channels: the ways a grain's place is found.
        const auto t = static_cast<float>(i);
        const int what = (i / 20000) % 3;
        const float hit = what == 1 ? std::exp(-static_cast<float>(i % 7000) / 600.0f) * uni(rng) : 0.0f;
        const float x = 0.4f * std::sin((what == 0 ? 0.006f : 0.031f) * t) + 0.4f * hit;
        l[static_cast<std::size_t>(i)] = x;
        r[static_cast<std::size_t>(i)] = what == 2 ? -x : 0.8f * x + 0.1f * std::sin(0.047f * t);
    }
    for (const int tier : {0, 1})
        for (const int key : {-15, -12, -5, 1, 7, 12, 15})
        {
            CAPTURE(tier, key);
            const double ratio = std::exp2(key / 12.0);
            const int frames = std::min(90000, static_cast<int>(185000 * ratio)); // of what kIn holds
            const auto early = runSpread(l, r, ratio, tier, frames, false, true);
            const auto late = runSpread(l, r, ratio, tier, frames, true, true);
            CHECK(early.fed > late.fed);
            CHECK(std::memcmp(early.l.data(), late.l.data(), late.l.size() * sizeof(float)) == 0);
            CHECK(std::memcmp(early.r.data(), late.r.data(), late.r.size() * sizeof(float)) == 0);
        }
}

TEST_CASE("stretch: the deck keeps a bass fundamental under bright centred harmonics", "[stretch][wsola]")
{
    constexpr int frames = 44100;
    for (const bool wide : {false, true})
        for (const int key : {-3, 3, 7})
        {
            CAPTURE(wide, key);
            // The deck has already resampled the file to the new pitch. Stretch
            // back to the original duration, retaining the same bass frequency.
            const double ratio = std::exp2(key / 12.0);
            const double omega = 2 * k::kPiD * 52 * ratio / 44100;
            std::vector<float> l(66000), r(l.size());
            for (std::size_t i = 0; i < l.size(); ++i)
            {
                const double phase = omega * static_cast<double>(i);
                const double bass = 0.6 * std::sin(phase) + 0.16 * std::sin(2 * phase) + 0.09 * std::sin(3 * phase);
                const double high = 0.07 * std::sin(27 * phase) + 0.05 * std::sin(66 * phase);
                l[i] = static_cast<float>(high + bass);
                r[i] = static_cast<float>(high + (wide ? -bass : bass));
            }
            const auto out = runSpread(l, r, ratio, 0, frames);
            for (const auto* channel : {&out.l, &out.r})
            {
                double real = 0, imag = 0;
                for (int i = 0; i < frames; ++i)
                {
                    const double v = (*channel)[static_cast<std::size_t>(i)];
                    real += v * std::cos(omega * i);
                    imag += v * std::sin(omega * i);
                }
                CHECK(2 * std::hypot(real, imag) / frames > 0.49);
            }
        }
}

TEST_CASE("stretch: in spread mode a start plays the input as it comes and goes on without a step", "[stretch][wsola]")
{
    constexpr int kIn = 20000;
    std::vector<float> l(kIn), r(kIn);
    for (int i = 0; i < kIn; ++i)
    {
        const auto t = static_cast<float>(i);
        l[static_cast<std::size_t>(i)] = 0.3f * std::cos(0.04f * t) + 0.2f * std::sin(0.013f * t + 0.5f);
        r[static_cast<std::size_t>(i)] = 0.3f * std::cos(0.04f * t + 1.0f) - 0.2f * std::sin(0.013f * t);
    }
    const auto steepest = [](const std::vector<float>& x) {
        float step = 0.0f;
        for (std::size_t i = 1; i < x.size(); ++i)
            step = std::max(step, std::abs(x[i] - x[i - 1]));
        return step;
    };
    const auto loudest = [](const std::vector<float>& x, std::size_t from) {
        float peak = 0.0f;
        for (std::size_t i = from; i < x.size(); ++i)
            peak = std::max(peak, std::abs(x[i]));
        return peak;
    };
    for (const int key : {-15, -12, -7, -1, 1, 7, 12, 15})
    {
        CAPTURE(key);
        const double ratio = std::exp2(key / 12.0);
        const auto out = runSpread(l, r, ratio, 0, 6400);
        CHECK(std::memcmp(out.l.data(), l.data(), 512 * sizeof(float)) == 0);
        CHECK(std::memcmp(out.r.data(), r.data(), 512 * sizeof(float)) == 0);
        CHECK(steepest(out.l) < 1.15f * steepest(l));
        CHECK(steepest(out.r) < 1.15f * steepest(r));
        CHECK(loudest(out.l, 3000) > 0.9f * loudest(l, 0)); // both go on sounding
        CHECK(loudest(out.r, 3000) > 0.9f * loudest(r, 0));
        CHECK(out.mostFed <= (key < -12 ? 680 : 600)); // of 1,540 to 3,660 for the first grain
    }
}

TEST_CASE("stretch: in spread mode a reset() at any part of a grain leaves nothing of it", "[stretch][wsola]")
{
    // Tones with drums, which grains go by; and louder ones, with the drums elsewhere, before the reset().
    std::vector<float> song[2], other[2];
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    for (int i = 0; i < 40000; ++i)
    {
        const auto t = static_cast<float>(i);
        const auto drum = [&](int at) { return std::exp(-static_cast<float>((i + at) % 1900) / 200.0f) * uni(rng); };
        for (int c = 0; c < 2; ++c)
        {
            const float x = std::sin((c == 0 ? 0.031f : 0.047f) * t) + 0.2f * uni(rng);
            song[c].push_back(0.2f * x + 0.5f * drum(700));
            other[c].push_back(0.5f * x + 0.9f * drum(1500));
        }
    }
    const auto play = [](dsp::stretch::WsolaStretcher& s, const std::vector<float>* from, int calls) {
        std::vector<float> out;
        std::size_t fed = 0;
        for (int call = 0; call < calls; ++call)
        {
            float a[64], b[64];
            float* const to[2] = {a, b};
            const auto give = [&](int n, bool ahead) {
                const float* const in[2] = {from[0].data() + fed, from[1].data() + fed};
                fed += static_cast<std::size_t>(n);
                ahead ? s.feed(in, n) : static_cast<void>(s.process(in, n, to, 64));
            };
            give(s.framesNeeded(64), false);
            for (int more = s.framesToSpare(); more > 0; more = s.framesToSpare())
                give(more, true);
            out.insert(out.end(), a, a + 64);
            out.insert(out.end(), b, b + 64);
        }
        return out;
    };
    for (const bool reference : {false, true})
        for (const int key : {-15, -12, -7, -3, 3, 4, 7, 12, 15}) // each with its parts at other calls
        {
            const auto ready = [&](dsp::stretch::WsolaStretcher& s) {
                s.setSpread(true);
                s.useReferencePaths(reference);
                s.prepare(44100.0, 64, 2);
                s.setRatios(std::exp2(key / 12.0), 1.0);
                s.reset();
            };
            dsp::stretch::WsolaStretcher fresh, used;
            ready(fresh);
            ready(used);
            const auto meant = play(fresh, song, 60);
            for (int calls = 1; calls < 34; ++calls) // (a grain takes 8)
            {
                CAPTURE(reference, key, calls);
                (void) play(used, other, calls);
                used.reset();
                CHECK(play(used, song, 60) == meant);
                used.reset();
            }
        }
}

TEST_CASE("stretch: in spread mode a hit in the first hops sounds when the ratio says", "[stretch][wsola]")
{
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    for (const int key : {-15, -12, -5, -2, 2, 5, 12, 15})
        for (int k = 0; k < 46; ++k)
        {
            const double ratio = std::exp2(key / 12.0);
            const int at = 40 + k / 2 * 97;
            const bool high = k % 2 != 0; // the song starts at the top of a slow swell, which is no hit
            CAPTURE(key, at, high);
            std::vector<float> l(20000), r(20000);
            for (int i = 0; i < static_cast<int>(l.size()); ++i)
            {
                const auto t = static_cast<float>(i);
                const float hit = i < at ? 0.0f : std::exp(-static_cast<float>(i - at) / 300.0f) * uni(rng);
                l[static_cast<std::size_t>(i)] = r[static_cast<std::size_t>(i)] =
                    (high ? 0.1f * std::cos(0.002f * t) : 0.05f * std::sin(0.02f * t)) + 0.7f * hit;
            }
            const auto out = runSpread(l, r, ratio, 0, 6400);
            // Once, and within 1 ms.
            const auto hit = [&](std::size_t from) {
                std::size_t i = from;
                while (i < out.l.size() && std::abs(out.l[i]) < 0.12f)
                    ++i;
                return static_cast<double>(i);
            };
            const double first = hit(0);
            CHECK(std::abs(first - at * ratio) < 44.0);
            const double decayed = first + (high ? 1200.0 : 900.0) * std::max(1.0, ratio);
            CHECK(hit(static_cast<std::size_t>(decayed)) >= static_cast<double>(out.l.size()));
        }
    // On a song that is loud from its first frame on. What it starts from is no hit.
    std::vector<float> click(4000, 0.3f);
    click[40] = 0.8f;
    const auto out = runSpread(click, click, 2.0, 0, 640);
    CHECK(std::max_element(out.l.begin(), out.l.end()) - out.l.begin() == 80);
}

TEST_CASE("stretch: in spread mode reading and the parts of grains are shared out evenly over the calls", "[stretch]")
{
    // Parts as unequal as WSOLA's; of the easy grains three in four turn out to need two only.
    static constexpr int kWork[8] {45, 55, 25, 50, 50, 50, 75, 50};
    struct Parts final : dsp::stretch::GrainStretcher
    {
        int made = 0, now = 0, grain = 0;
        bool easy = false;
        Geometry geometryFor(int, double) const noexcept override { return {1024, 512, 0, 0}; }
        void allocateCore(int) override {}
        void resetCore() noexcept override {}
        void synthesise(std::int64_t, int) noexcept override { made += 400; }
        int grainWork(std::int64_t, int, bool) const noexcept override { return 400; }
        int partWork() const noexcept override { return kWork[began() ? now : 0]; }
        int synthesisePart(int part, std::int64_t, int) noexcept override
        {
            now = part == 0 ? 0 : now;
            grain += part == 0;
            made += kWork[now++];
            if (easy && grain % 4 != 0 && now == 2)
                now = 7;
            return std::accumulate(kWork + now, kWork + 8, 0);
        }
    };
    const std::vector<float> silence(4096, 0.0f);
    const float* const in[2] = {silence.data(), silence.data()};
    float a[64], b[64];
    float* const to[2] = {a, b};
    for (const bool easy : {false, true})
        for (const double ratio : {0.4204, 0.5, 0.75, 1.2, 1.5, 2.0, 2.3784})
        {
            CAPTURE(easy, ratio);
            Parts s;
            s.easy = easy;
            s.setSpread(true);
            s.prepare(44100.0, 64, 2);
            s.setRatios(ratio, 1.0);
            s.reset();
            double first = 0.0, firstMost = 0.0, all = 0.0, most = 0.0;
            for (int call = 0; call < 408; ++call)
            {
                s.made = 0;
                const bool quick = s.starting();
                int read = s.framesNeeded(64);
                s.process(in, read, to, 64);
                for (int more = s.framesToSpare(); more > 0; more = s.framesToSpare())
                    s.feed(in, more), read += more;
                const double work = read * (quick ? 0.21 : 0.6) + s.made;
                (call < 8 ? first : all) += work;
                (call < 8 ? firstMost : most) = std::max(call < 8 ? firstMost : most, work);
            }
            if (! easy)
                CHECK(std::abs(all - 50.0 * (400.0 + 512.0 / ratio * 0.6)) < 800.0); // (a grain's: 512 frames out)
            CHECK(most < all / 400.0 + (easy ? 40.0 : 60.0)); // (the largest part is 75)
            CHECK(firstMost < first / 8.0 + 50.0); // the first call after a reset() too
        }
    // Without it a grain is made in the call that needs it.
    Parts s;
    s.prepare(44100.0, 64, 2);
    int most = 0;
    for (int call = 0; call < 40; ++call)
    {
        s.made = 0;
        s.process(in, s.framesNeeded(64), to, 64);
        most = std::max(most, s.made);
    }
    CHECK(most >= 400);
}

TEST_CASE("stretch: in spread mode the shares make room for other work of the caller's", "[stretch][wsola]")
{
    const std::vector<float> silence(4096, 0.0f);
    const float* const in[2] = {silence.data(), silence.data()};
    float a[64], b[64];
    float* const to[2] = {a, b};
    int read[2][8] {};
    for (const int aside : {0, 1})
    {
        dsp::stretch::WsolaStretcher s;
        s.setSpread(true);
        s.prepare(44100.0, 64, 2);
        s.setRatios(0.5, 1.0);
        s.reset();
        for (int call = 0; call < 8; ++call)
        {
            s.setAside(aside * std::max(0, 256 - 64 * call));
            const int need = s.framesNeeded(64);
            s.process(in, need, to, 64);
            read[aside][call] = need;
            for (int more = s.framesToSpare(); more > 0; more = s.framesToSpare())
                s.feed(in, more), read[aside][call] += more;
        }
    }
    CHECK(read[1][0] < read[0][0] - 60); // less while there is other work,
    CHECK(read[1][4] > read[0][4] + 60); // more after it
}

TEST_CASE("stretch kernels: the division-free reciprocal", "[stretch][kernels]")
{
    double worst = 0.0;
    for (float x = 1e-30f; x < 1e30f; x *= 1.0137f)
    {
        const double e = std::fabs(static_cast<double>(k::reciprocal(x)) * static_cast<double>(x) - 1.0);
        worst = e > worst ? e : worst;
    }
    INFO("worst relative error " << worst);
    CHECK(worst < 2.5e-7);
}
