// dsp/Asrc: the polyphase sinc / Hermite converter of the hybrid clock bridge (plan §8.4). Quality gate: THD+N
// < −84 dB up to 15 kHz at clock ratios within ±300 ppm (Standard), and for the fixed 48 → 44.1 kHz master path (High).
#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"
#include "base/simd/F32x4.h"
#include "dsp/Asrc.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;

// THD+N (dB) of `out[k]` against the best-fitting sine at input positions t0 + Σ steps (least squares on a·sin + b·cos,
// so gain and phase are free: only noise, distortion and images count).
double thdn(const std::vector<float>& out, const std::vector<double>& at, double w)
{
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0;
    for (std::size_t k = 0; k < out.size(); ++k)
    {
        const double s = std::sin(w * at[k]), c = std::cos(w * at[k]), y = static_cast<double>(out[k]);
        ss += s * s, cc += c * c, sc += s * c, ys += y * s, yc += y * c;
    }
    const double det = ss * cc - sc * sc, a = (ys * cc - yc * sc) / det, b = (yc * ss - ys * sc) / det;
    double err = 0, sig = 0;
    for (std::size_t k = 0; k < out.size(); ++k)
    {
        const double fit = a * std::sin(w * at[k]) + b * std::cos(w * at[k]);
        const double e = static_cast<double>(out[k]) - fit;
        err += e * e;
        sig += fit * fit;
    }
    return 10.0 * std::log10(err / sig);
}

// Converts a 0.5-amplitude sine at fsIn period by period (`period` outputs per call, step drifting from s0 to s1
// across the run) and returns its THD+N.
double run(dsp::AsrcQuality q, double freq, double fsIn, double s0, double s1, int period = 128, int periods = 200)
{
    dsp::AsrcTable table;
    table.build(q, dsp::AsrcTable::cutoffFor(s0));
    dsp::Asrc asrc;
    asrc.prepare(table, s0);
    const int total = period * periods;
    std::vector<float> in(static_cast<std::size_t>(total * 2 + 256));
    for (std::size_t i = 0; i < in.size(); ++i)
        in[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * freq * static_cast<double>(i) / fsIn));
    std::vector<float> out;
    std::vector<double> at;
    std::vector<float> chunk(static_cast<std::size_t>(period));
    std::size_t base = 64;
    // The input position of each output frame, in the converter's own 32.32 arithmetic (a truncated per-sample slew
    // increment is a timing detail the drift controller absorbs, not a quality defect).
    const auto fixed = [](double s) { return static_cast<std::int64_t>(s * 4294967296.0 + 0.5); };
    std::int64_t exact = static_cast<std::int64_t>(base) << 32;
    double step = s0;
    for (int p = 0; p < periods; ++p)
    {
        const double next = s0 + (s1 - s0) * (p + 1) / periods;
        const float* ip[1] = {in.data() + base};
        float* op[1] = {chunk.data()};
        REQUIRE(base + static_cast<std::size_t>(asrc.framesNeeded(period, next)) <= in.size());
        const std::int64_t f0 = fixed(step), f1 = fixed(next), d = (f1 - f0) / period;
        const int adv = asrc.process(ip, op, 1, period, next);
        for (int i = 0; i < period; ++i)
        {
            if (p >= periods / 8) // past the start
            {
                out.push_back(chunk[static_cast<std::size_t>(i)]);
                at.push_back(static_cast<double>(exact) / 4294967296.0);
            }
            exact += i + 1 < period ? f0 + d * (i + 1) : f1;
        }
        step = next;
        base += static_cast<std::size_t>(adv);
    }
    return thdn(out, at, 2.0 * kPi * freq / fsIn);
}
} // namespace

TEST_CASE("asrc: Standard stays below −84 dB THD+N up to 15 kHz at ±300 ppm", "[dsp][asrc]")
{
    for (const double ppm : {-300.0, 0.0, 300.0})
        for (const double f : {100.0, 1000.0, 5000.0, 10000.0, 12500.0, 15000.0})
        {
            const double s = 1.0 + ppm * 1e-6;
            INFO("ppm " << ppm << " f " << f);
            CHECK(run(dsp::AsrcQuality::Standard, f, 44100.0, s, s) < -88.0);
        }
}

TEST_CASE("asrc: a step slewing across a period (controller update) adds no zipper", "[dsp][asrc]")
{
    // 600 ppm of travel over the run, slewed per sample: still clean.
    CHECK(run(dsp::AsrcQuality::Standard, 10000.0, 44100.0, 1.0 - 300e-6, 1.0 + 300e-6) < -88.0);
    CHECK(run(dsp::AsrcQuality::Standard, 15000.0, 44100.0, 1.0 + 300e-6, 1.0 - 300e-6) < -88.0);
}

TEST_CASE("asrc: High converts 48 → 44.1 kHz below −84 dB to 15 kHz", "[dsp][asrc]")
{
    for (const double f : {1000.0, 5000.0, 10000.0, 15000.0})
    {
        INFO("f " << f);
        CHECK(run(dsp::AsrcQuality::High, f, 48000.0, 48000.0 / 44100.0, 48000.0 / 44100.0) < -88.0);
        // and back (44.1 → 48: a desktop master at 48 kHz playing the engine)
        CHECK(run(dsp::AsrcQuality::High, f, 44100.0, 44100.0 / 48000.0, 44100.0 / 48000.0) < -88.0);
    }
}

TEST_CASE("asrc: LowCpu (Hermite) is the cheap option, clean at low frequencies only", "[dsp][asrc]")
{
    CHECK(run(dsp::AsrcQuality::LowCpu, 500.0, 44100.0, 1.0001, 1.0001) < -60.0);
    CHECK(run(dsp::AsrcQuality::LowCpu, 10000.0, 44100.0, 1.0001, 1.0001) > -40.0); // why Standard is the default
}

TEST_CASE("asrc: step 1 at phase 0 passes the input through with the table's unity DC gain", "[dsp][asrc]")
{
    for (const auto q : {dsp::AsrcQuality::LowCpu, dsp::AsrcQuality::Standard, dsp::AsrcQuality::High})
    {
        dsp::AsrcTable t;
        t.build(q);
        dsp::Asrc a;
        a.prepare(t, 1.0);
        std::vector<float> in(256, 0.25f), out(64);
        const float* ip[1] = {in.data() + 32};
        float* op[1] = {out.data()};
        CHECK(a.framesNeeded(64, 1.0) == 63 + t.lookahead());
        CHECK(a.advance(64, 1.0) == 64);
        CHECK(a.process(ip, op, 1, 64, 1.0) == 64);
        for (float v : out)
            CHECK(v == Catch::Approx(0.25f).margin(1e-6));
        // An impulse comes out centred where it went in: no delay beyond the window (symmetric around frame 10).
        std::fill(in.begin(), in.end(), 0.0f);
        in[32 + 10] = 1.0f;
        a.reset(1.0);
        a.process(ip, op, 1, 64, 1.0);
        for (int i = 0; i < 64; ++i)
            CHECK(out[static_cast<std::size_t>(i)] <= out[10]);
        CHECK(out[9] == Catch::Approx(out[11]).margin(1e-6));
        CHECK(out[5] == Catch::Approx(out[15]).margin(1e-6));
    }
}

namespace
{
// The 32.32 form a converter keeps for `step`.
std::uint64_t fixedOf(double step)
{
    dsp::Asrc a;
    a.reset(step);
    return static_cast<std::uint64_t>(a.step() * 4294967296.0);
}
// a·b compared with 2⁶⁴ (−1, 0, +1), by long multiplication: the ARM test build has no 128-bit integers.
int compareWith2To64(std::uint64_t a, std::uint64_t b)
{
    const std::uint64_t lo = (a & 0xffffffffu) * (b & 0xffffffffu);
    const std::uint64_t mid1 = (a >> 32) * (b & 0xffffffffu), mid2 = (a & 0xffffffffu) * (b >> 32);
    std::uint64_t high = (a >> 32) * (b >> 32) + (mid1 >> 32) + (mid2 >> 32);
    std::uint64_t low = lo;
    for (const std::uint64_t m : {mid1 << 32, mid2 << 32})
    {
        low += m;
        high += low < m ? 1 : 0;
    }
    if (high == 0)
        return -1;
    return high == 1 && low == 0 ? 0 : 1;
}
} // namespace

TEST_CASE("asrc: inverseStep is the largest step whose 32.32 product with the step is at most 1", "[dsp][asrc]")
{
    std::vector<double> steps;
    for (const double rate : {8000.0, 11025.0, 16000.0, 22050.0, 32000.0, 44100.0, 48000.0, 64000.0, 88200.0, 96000.0,
                              176400.0, 192000.0, 352800.0, 384000.0})
        steps.push_back(44100.0 / rate);
    for (int i = 0; i < 2000; ++i) // spread over the whole range, 1/16 … 16
        steps.push_back(0.0625 * std::pow(256.0, i / 1999.0) * (1.0 + 1e-7 * (i % 7)));
    for (const double step : steps)
    {
        CAPTURE(step);
        const std::uint64_t f = fixedOf(step);
        const std::uint64_t q = fixedOf(dsp::Asrc::inverseStep(step));
        CHECK(compareWith2To64(f, q) <= 0);
        CHECK(compareWith2To64(f, q + 1) > 0);
    }
    CHECK(compareWith2To64(fixedOf(0.5), fixedOf(dsp::Asrc::inverseStep(0.5))) == 0); // exact: 2.0
    CHECK(dsp::Asrc::inverseStep(1.0) == 1.0);
}

namespace
{
// The windowed-sinc path one output frame at a time, as process() ran it before the tap count became a template
// argument and the channels a compacted list: the 32.32 walk with a 64-bit division for the slew, the coefficients
// interpolated into an array, one dot product per written channel summed with horizontalSum. All steps are
// multiples of 2⁻³² (their 32.32 form is exact). Returns the whole frames advanced; `pos` keeps the fraction.
int referenceSinc(const dsp::AsrcTable& t, const float* const* in, float* const* out, int channels, int n,
                  std::uint64_t& pos, std::uint64_t& step, std::uint64_t s1)
{
    using base::simd::F32x4;
    const int taps = t.taps(), centre = t.history(), phaseBits = t.phaseBits();
    const auto s0 = static_cast<std::int64_t>(step);
    const std::int64_t delta = (static_cast<std::int64_t>(s1) - s0) / n;
    std::int64_t s = s0;
    alignas(16) float h[dsp::Asrc::kMaxTaps];
    for (int i = 0; i < n; ++i)
    {
        const auto k = static_cast<std::ptrdiff_t>(pos >> 32);
        const auto frac = static_cast<std::uint32_t>(pos);
        const auto p = static_cast<int>(frac >> (32 - phaseBits));
        const F32x4 a = F32x4::splat(static_cast<float>(frac << phaseBits) * (1.0f / 4294967296.0f));
        const float* h0 = t.phase(p);
        for (int j = 0; j < taps; j += 4)
        {
            const F32x4 c0 = F32x4::load(h0 + j);
            (c0 + a * (F32x4::load(h0 + taps + j) - c0)).store(h + j);
        }
        for (int c = 0; c < channels; ++c)
        {
            if (out[c] == nullptr)
                continue;
            const float* x = in[c] + k - centre;
            F32x4 acc = F32x4::zero();
            for (int j = 0; j < taps; j += 4)
                acc = acc + F32x4::load(h + j) * F32x4::load(x + j);
            out[c][i] = horizontalSum(acc);
        }
        s += delta;
        pos += i + 1 < n ? static_cast<std::uint64_t>(s) : s1;
    }
    step = s1;
    const auto whole = static_cast<int>(pos >> 32);
    pos &= 0xffffffffu;
    return whole;
}
} // namespace

TEST_CASE("asrc: the windowed-sinc path equals the one-frame-at-a-time loop bit for bit", "[dsp][asrc]")
{
    // With flush-to-zero set, as on every thread that runs DSP (ARMv7 NEON always flushes; its VFP only then).
    const base::os::ScopedDenormalsOff ftz;
    std::mt19937 rng(17);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    std::vector<float> in[5];
    for (auto& v : in)
    {
        v.resize(1 << 15);
        for (std::size_t i = 0; i < v.size(); ++i)
            v[i] = i % 97 == 0 ? std::ldexp(u(rng), -130) : u(rng); // some denormal input frames
    }
    // Small slews (the drift loop), steps far from 1 (the master converter), and jumps across a call: a step change
    // of more than 0.5 needs the 64-bit division (perFrame), in both directions.
    const double steps[] = {1.0, 1.0003, 0.9998, 1.0884, 0.9187, 0.5, 2.0, 1.25, 0.7, 1.0, 3.9, 0.26, 1.0};
    const int lengths[] = {1, 2, 3, 7, 16, 37, 64, 128, 256};
    // Also sweep the DDJ feedback range, starting just before the phase wraps.
    const bool ddj = GENERATE(false, true);
    const std::uint64_t start = ddj ? 0xffffffffu : (1u << 30);
    int bad = 0, frames = 0, adv = 0;
    for (const auto q : {dsp::AsrcQuality::Standard, dsp::AsrcQuality::High})
        for (const int channels : {1, 2, 4, 5})
            for (const bool skipOne : {false, true})
            {
                dsp::AsrcTable t;
                t.build(q);
                dsp::Asrc a;
                a.prepare(t, 1.0);
                a.reset(1.0, static_cast<double>(start) * 0x1p-32);
                std::uint64_t pos = start, step = std::uint64_t {1} << 32;
                std::size_t base = 64;
                std::vector<float> got[5], want[5];
                for (int c = 0; c < 5; ++c)
                {
                    got[c].assign(256, 1.0f);
                    want[c].assign(256, 1.0f);
                }
                for (int call = 0; call < 60; ++call)
                {
                    const int n = ddj ? 80 + call % 17 : lengths[static_cast<std::size_t>(call) % std::size(lengths)];
                    const double target = steps[static_cast<std::size_t>(call) % std::size(steps)];
                    const auto s1 = static_cast<std::uint64_t>(std::llround(target * 4294967296.0)) + (rng() % 9) - 4;
                    const double stepEnd = static_cast<double>(s1) * (1.0 / 4294967296.0);
                    const float* ip[5];
                    float* gp[5];
                    float* wp[5];
                    for (int c = 0; c < channels; ++c)
                    {
                        ip[c] = in[c].data() + base;
                        const bool skip = skipOne && c == channels / 2;
                        gp[c] = skip ? nullptr : got[c].data();
                        wp[c] = skip ? nullptr : want[c].data();
                    }
                    REQUIRE(base + static_cast<std::size_t>(a.framesNeeded(n, stepEnd)) < in[0].size());
                    const int whole = a.process(ip, gp, channels, n, stepEnd);
                    const int ref = referenceSinc(t, ip, wp, channels, n, pos, step, s1);
                    bad += whole != ref;
                    bad += static_cast<std::uint64_t>(a.frac() * 4294967296.0) != pos;
                    for (int c = 0; c < channels; ++c)
                        for (std::size_t i = 0; i < 256; ++i) // past n too: neither may write there
                            bad += std::bit_cast<std::uint32_t>(got[c][i]) != std::bit_cast<std::uint32_t>(want[c][i]);
                    frames += n;
                    adv += whole;
                    base += static_cast<std::size_t>(whole);
                }
            }
    INFO(frames << " frames per channel compared, " << adv << " input frames advanced");
    CHECK(frames > 10000);
    CHECK(bad == 0);
}

TEST_CASE("asrc: framesNeeded and advance agree with process across many slewed calls", "[dsp][asrc]")
{
    dsp::AsrcTable t;
    t.build(GENERATE(dsp::AsrcQuality::Standard, dsp::AsrcQuality::High, dsp::AsrcQuality::LowCpu));
    dsp::Asrc a;
    a.prepare(t, 1.0);
    std::vector<float> in(1 << 16, 0.0f), out(300);
    std::size_t base = 16;
    double step = 1.0;
    for (int i = 0; i < 200; ++i)
    {
        const double next = 1.0 + 0.001 * std::sin(i * 0.1);
        const int n = 37 + i % 200;
        const int adv = a.advance(n, next);
        const float* ip[1] = {in.data() + base};
        float* op[1] = {out.data()};
        REQUIRE(a.process(ip, op, 1, n, next) == adv);
        CHECK(a.step() == Catch::Approx(next).epsilon(1e-9));
        base += static_cast<std::size_t>(adv);
        step = next;
    }
    CHECK(step > 0.0);
}

TEST_CASE("asrc: process is real-time safe (no allocation on a real-time thread)", "[dsp][asrc][rt]")
{
    dsp::AsrcTable t;
    t.build(dsp::AsrcQuality::High);
    dsp::Asrc a;
    a.prepare(t, 1.0);
    std::vector<float> l(4096, 0.1f), r(4096, -0.1f), ol(512), orr(512);
    const float* ip[2] = {l.data() + 32, r.data() + 32};
    float* op[2] = {ol.data(), orr.data()};
    const auto before = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        a.process(ip, op, 2, 512, 1.0002);
        op[1] = nullptr; // a channel that is not routed: skipped
        a.process(ip, op, 2, 256, 0.9998);
    }
    CHECK(base::rt::violationCount() == before);
}

TEST_CASE("asrc: the polyphase paths give the bits of the documented lane order on every channel", "[dsp][asrc]")
{
    // Reference: per output frame, taps h = c0 + a·(c1 − c0) (float), four partial sums from zero, lane l adding
    // tap × input for taps l, l + 4, …, then ((s0 + s1) + (s2 + s3)). Flushed denormals as on every DSP thread (where
    // the ARMv7 build sums the lanes with NEON); unrouted channels and an odd channel count included.
    const base::os::ScopedDenormalsOff ftz;
    for (const auto quality : {dsp::AsrcQuality::Standard, dsp::AsrcQuality::High})
        for (const double cutoff : {0.45, 0.49})
        {
            CAPTURE(static_cast<int>(quality), cutoff);
            dsp::AsrcTable table;
            table.build(quality, cutoff);
            const int taps = table.taps(), centre = table.history(), phaseBits = table.phaseBits();
            constexpr int kChannels = 7, kOut = 300;
            constexpr double kStep = 44100.0 / 48000.0;
            std::vector<std::vector<float>> in(kChannels, std::vector<float>(512));
            std::uint32_t state = 7;
            for (auto& channel : in)
                for (auto& x : channel)
                {
                    state = state * 1664525u + 1013904223u;
                    x = static_cast<float>(static_cast<std::int32_t>(state)) * 0x1p-31f;
                }
            std::vector<std::vector<float>> out(kChannels, std::vector<float>(kOut, -9.0f));
            std::array<const float*, kChannels> ip {};
            std::array<float*, kChannels> op {};
            for (int c = 0; c < kChannels; ++c)
            {
                ip[static_cast<std::size_t>(c)] = in[static_cast<std::size_t>(c)].data() + centre;
                op[static_cast<std::size_t>(c)] = c == 2 || c == 5 ? nullptr : out[static_cast<std::size_t>(c)].data();
            }
            dsp::Asrc asrc;
            asrc.prepare(table, kStep);
            asrc.process(ip.data(), op.data(), kChannels, kOut, kStep);

            const auto step = static_cast<std::uint64_t>(kStep * 4294967296.0 + 0.5);
            std::uint64_t pos = 0;
            int mismatches = 0;
            for (int i = 0; i < kOut; ++i, pos += step)
            {
                const auto k = static_cast<std::ptrdiff_t>(pos >> 32);
                const auto frac = static_cast<std::uint32_t>(pos);
                const int p = static_cast<int>(frac >> (32 - phaseBits));
                const float a = static_cast<float>(static_cast<std::uint32_t>(frac << phaseBits)) * (1.0f / 4294967296.0f);
                const float* h0 = table.phase(p);
                for (int c = 0; c < kChannels; ++c)
                {
                    if (op[static_cast<std::size_t>(c)] == nullptr)
                        continue;
                    const float* x = ip[static_cast<std::size_t>(c)] + k - centre;
                    float lane[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                    for (int j = 0; j < taps; ++j)
                    {
                        const float h = h0[j] + a * (h0[taps + j] - h0[j]);
                        lane[j % 4] = lane[j % 4] + h * x[j];
                    }
                    const float want = (lane[0] + lane[1]) + (lane[2] + lane[3]);
                    const float got = out[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                    mismatches += std::memcmp(&want, &got, sizeof want) != 0 ? 1 : 0;
                }
            }
            CHECK(mismatches == 0);
            for (const int c : {2, 5}) // unrouted: untouched
                CHECK(out[static_cast<std::size_t>(c)][0] == -9.0f);
        }
}

TEST_CASE("asrc: four outputs match two stereo pairs through packet size and rate changes", "[dsp][asrc]")
{
    const base::os::ScopedDenormalsOff ftz;
    // Include the last 0.32 fraction, which rounds up when converted to float.
    const double start = GENERATE(0.0, 0.5 + 0x1p-25, 1.0 - 0x1p-32);
    std::array<std::array<float, 160>, 4> input {};
    std::array<std::array<float, 96>, 4> joined {}, split {};
    const float* src[4];
    float* group[4];
    float* pair[4];
    std::mt19937 rng(1234);
    for (int c = 0; c < 4; ++c)
    {
        for (float& sample : input[c])
            sample = static_cast<float>(static_cast<std::int32_t>(rng())) * 0x1p-31f;
        src[c] = input[c].data() + 32;
        group[c] = joined[c].data();
        pair[c] = split[c].data();
    }
    for (const auto q : {dsp::AsrcQuality::LowCpu, dsp::AsrcQuality::Standard, dsp::AsrcQuality::High})
    {
        dsp::AsrcTable table;
        table.build(q);
        dsp::Asrc all, master, cue;
        for (auto* converter : {&all, &master, &cue})
        {
            converter->prepare(table, 1.0);
            converter->reset(1.0, start);
        }
        for (int i = 0; i < 40; ++i)
        {
            const int n = i % 5 == 4 ? 89 : 88;
            const double ratio = i % 3 == 0 ? 0.999 : 1.0003;
            const int used = all.process(src, group, 4, n, ratio);
            REQUIRE(master.process(src, pair, 2, n, ratio) == used);
            REQUIRE(cue.process(src + 2, pair + 2, 2, n, ratio) == used);
            for (int c = 0; c < 4; ++c)
                CHECK(std::memcmp(group[c], pair[c], static_cast<std::size_t>(n) * sizeof(float)) == 0);
        }
    }
}
