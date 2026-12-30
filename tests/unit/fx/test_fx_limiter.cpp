// LIMITER (fx/effects/Limiter.*; ported from tristantinus's SP-16 APP): never above CEILING, bit-transparent
// below it (just the look-ahead delay), the reported latency at each rate, the gain-reduction telemetry, and exact
// zero out for zero in.
#include "unit/fx/FxTestUtil.h"

#include "fx/effects/Limiter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using Catch::Approx;
using fx::Limiter;

namespace
{
constexpr int N = base::kBlockFrames;

struct Noise // xorshift32, uniform in (−a, a)
{
    std::uint32_t s = 0x1A2B3C4Du;
    float next(float a)
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return a * (static_cast<float>(s >> 8) * (2.0f / 16777216.0f) - 1.0f);
    }
};

// GAIN dB, CEILING dB (0.1 steps), RELEASE ms as the catalogue's step fractions.
void set(Limiter& lim, int gainDb, double ceilingDb, int releaseMs)
{
    lim.setParam(0, static_cast<float>(gainDb) / 24.0f);
    lim.setParam(1, static_cast<float>((ceilingDb + 12.0) / 12.0));
    lim.setParam(2, static_cast<float>(releaseMs - 5) / 995.0f);
}
} // namespace

TEST_CASE("fx.limiter: the output never exceeds CEILING, whatever the drive", "[fx][limiter]")
{
    for (double fs : {44100.0, 48000.0, 96000.0})
        for (int gain : {0, 12, 24})
        {
            INFO("fs " << fs << " gain " << gain);
            Limiter lim;
            lim.prepare(fs, N);
            set(lim, gain, -6.0, 50);
            lim.reset();
            const float ceil = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
            const auto ctx = fxtest::context(fs);
            Noise n;
            float peak = 0.0f;
            for (int b = 0; b < 400; ++b)
            {
                float l[N], r[N];
                for (int i = 0; i < N; ++i)
                {
                    l[i] = n.next(1.0f);
                    r[i] = b % 7 == 0 ? 4.0f * n.next(1.0f) : n.next(0.2f); // hot bursts on one side
                }
                lim.process(l, r, ctx);
                for (int i = 0; i < N; ++i)
                    peak = std::max(peak, std::max(std::fabs(l[i]), std::fabs(r[i])));
            }
            CHECK(peak <= ceil);
            CHECK(lim.telemetry(Limiter::kTelGainReduction) > 0.0f);
        }
}

TEST_CASE("fx.limiter: below CEILING the output is the input, delayed by the reported look-ahead", "[fx][limiter]")
{
    CHECK(
        []
        {
            Limiter l;
            l.prepare(44100.0, N);
            return l.latencySamples();
        }() == 66);
    CHECK(
        []
        {
            Limiter l;
            l.prepare(48000.0, N);
            return l.latencySamples();
        }() == 72);
    CHECK(
        []
        {
            Limiter l;
            l.prepare(96000.0, N);
            return l.latencySamples();
        }() == 144);
    Limiter lim;
    lim.prepare(44100.0, N);
    set(lim, 0, 0.0, 100);
    lim.reset();
    const int la = lim.latencySamples();
    const auto ctx = fxtest::context();
    std::vector<float> in, out;
    for (int b = 0; b < 40; ++b)
    {
        float l[N], r[N];
        for (int i = 0; i < N; ++i)
            l[i] = r[i] = 0.1f * static_cast<float>(std::sin(0.05 * (b * N + i)));
        in.insert(in.end(), l, l + N);
        lim.process(l, r, ctx);
        out.insert(out.end(), l, l + N);
    }
    for (std::size_t i = static_cast<std::size_t>(la); i < out.size(); ++i)
        REQUIRE(out[i] == in[i - static_cast<std::size_t>(la)]);
    CHECK(lim.telemetry(Limiter::kTelGainReduction) == 0.0f);
    CHECK(lim.gain() == 1.0f);
}

TEST_CASE("fx.limiter: the gain releases after a peak; zero in gives exactly zero out", "[fx][limiter]")
{
    Limiter lim;
    lim.prepare(44100.0, N);
    set(lim, 12, -1.0, 20);
    lim.reset();
    const auto ctx = fxtest::context();
    auto block = [&](float level)
    {
        float l[N], r[N];
        std::fill(l, l + N, level);
        std::fill(r, r + N, level);
        lim.process(l, r, ctx);
        return std::all_of(l, l + N, [](float x) { return x == 0.0f; }) &&
               std::all_of(r, r + N, [](float x) { return x == 0.0f; });
    };
    CHECK(block(0.0f)); // fresh
    block(0.9f);
    CHECK(lim.lastReductionDb() < -10.0f); // 0.9 · 12 dB ≈ +11 dBFS into a −1 dB ceiling
    CHECK(lim.telemetry(Limiter::kTelGainReduction) == Catch::Approx(-lim.lastReductionDb() / 52.0f)); // the bar's dB
    CHECK_FALSE(block(0.0f)); // the look-ahead (66 samples, more than a block) still holds the burst
    CHECK_FALSE(block(0.0f)); // its last 2 samples
    CHECK(block(0.0f));       // then only zeros come out, while the gain still recovers
    for (int b = 0; b < 200; ++b)
        block(0.0f);
    CHECK(lim.gain() == 1.0f); // landed on unity, not a float step below it
    CHECK(block(0.0f));
}

TEST_CASE("fx.limiter: individual and simultaneous edits match a full refresh", "[fx][limiter][automation]")
{
    Limiter cached, reference;
    Noise noise;
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        float controls[] = {0.1f, 0.6f, 0.25f};
        for (auto* p : {&cached, &reference})
        {
            p->prepare(fs, N);
            for (int i = 0; i < 3; ++i)
                p->setParam(i, controls[i]);
            p->reset();
        }
        auto ctx = fxtest::context(fs);
        for (int block = 0; block < 160; ++block)
        {
            ctx.blockIndex = block;
            for (int k = 0; k < 3; ++k)
            {
                if ((block / 4) & (1 << k))
                {
                    controls[k] = static_cast<float>((17 * block + 31 * k) % 101) * 0.01f;
                    cached.setParam(k, controls[k]);
                }
                // Force all coefficients to refresh, ending on the same knob values.
                reference.setParam(k, controls[k] < 0.5f ? 1.0f : 0.0f);
                reference.setParam(k, controls[k]);
            }
            if (block == 57)
            {
                cached.reset();
                reference.reset();
            }
            float l[N], r[N], x[N], y[N];
            for (int i = 0; i < N; ++i)
            {
                l[i] = x[i] = noise.next(block % 13 == 0 ? 1.0f : 0.025f);
                r[i] = y[i] = noise.next(block % 19 == 0 ? 0.75f : 0.05f);
            }
            cached.process(l, r, ctx);
            reference.process(x, y, ctx);
            CAPTURE(fs, block);
            REQUIRE(std::equal(l, l + N, x));
            REQUIRE(std::equal(r, r + N, y));
            REQUIRE(cached.lastReductionDb() == reference.lastReductionDb());
            REQUIRE(cached.ceiling() == reference.ceiling());
        }
    }
}

TEST_CASE("fx.limiter: driven blocks follow the scalar envelope across look-ahead wraps", "[fx][limiter][automation]")
{
    // Delays shorter than a block, exactly one block, all four vector offsets and a multi-block delay.
    for (double fs : {32000.0, 43000.0, 44000.0, 44500.0, 45500.0, 46000.0, 48000.0, 96000.0})
    {
        Limiter lim;
        lim.prepare(fs, N);
        set(lim, 0, -6.0, 5);
        lim.reset();
        const int delay = lim.latencySamples();
        const float release = static_cast<float>(std::exp(-1.0 / (0.005 * fs)));
        const auto ctx = fxtest::context(fs);
        Noise noise;
        float g = 1.0f, target = 1.0f;
        int hold = 0;
        std::vector<float> x(delay, 0.0f), y(delay, 0.0f);
        for (int block = 0; block < 72; ++block)
        {
            CAPTURE(fs, block);
            if (block == 33)
            {
                lim.setOption(fx::kClearState, 1);
                x.assign(delay, 0.0f);
                y.assign(delay, 0.0f);
                hold = 0;
                g = target = 1.0f;
            }
            lim.setParam(1, (block / 7) % 2 ? 1.0f : 0.5f);
            float l[N], r[N], expectedL[N], expectedR[N];
            const auto start = x.size() - delay;
            for (int i = 0; i < N; ++i)
            {
                x.push_back(l[i] = noise.next(block % 5 ? 2.0f : 0.1f));
                y.push_back(r[i] = i == N - 1 ? 2.25f : noise.next(0.8f));
            }
            lim.process(l, r, ctx);
            const float ceiling = lim.ceiling();
            for (int i = 0; i < N; ++i)
            {
                const auto k = start + i;
                const float peak = std::max(std::fabs(x[k + delay]), std::fabs(y[k + delay]));
                const float need = peak > ceiling ? ceiling / peak : 1.0f;
                if (need < target)
                {
                    target = need;
                    hold = delay;
                }
                else if (hold > 0)
                    --hold;
                else
                    target = need;
                if (target < g)
                    g -= (g - target) * (1.0f / static_cast<float>(std::max(1, hold)));
                else
                {
                    const float next = target + (g - target) * release;
                    g = next == g ? target : next;
                }
                expectedL[i] = std::clamp(x[k] * g, -ceiling, ceiling);
                expectedR[i] = std::clamp(y[k] * g, -ceiling, ceiling);
            }
            REQUIRE(lim.gain() == g);
            REQUIRE(std::equal(l, l + N, expectedL));
            REQUIRE(std::equal(r, r + N, expectedR));
        }
    }
}
