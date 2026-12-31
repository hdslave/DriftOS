// TAPE ECHO (fx/effects/TapeEcho.*; ported from tristantinus's SP-16 APP): the catalogue's TIME family and the
// engine agree step for step, echoes land at the FREE and SYNC times (and follow the tempo), FEEDBACK sets the repeat
// level, 110 % stays bounded, 2950 ms is reachable at every sample rate, FLUTTER decorrelates L and R, and zero in
// gives exact zeros out (fresh, after kClearState, and once the tape has played out). process() gives the bits of
// the original loop (processScalar) through knob moves, tempo changes, the ring's seam, a cleared tape, sleep and
// waking, and delays too short to take four frames together.
#include "unit/fx/FxTestUtil.h"

#include "base/os/Fpu.h"
#include "fx/Knobs.h"
#include "fx/effects/TapeEcho.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using Catch::Approx;
using fx::TapeEcho;

namespace
{
constexpr int N = base::kBlockFrames;

std::string text(float v, bool sync)
{
    char b[32];
    fx::format(fx::Family::TapeEcho, v, sync, b, sizeof b);
    return b;
}

float freeStep(int i) // FREE TIME step i of 0 … 100 as the catalogue's step fraction
{
    return fx::valueOfStep(i, fx::freeGrid(fx::Family::TapeEcho));
}
float syncStep(int i) // SYNC TIME step i of 0 … 13
{
    return fx::valueOfStep(i, fx::syncGrid(fx::Family::TapeEcho));
}

// TIME (FREE or SYNC step fraction), FEEDBACK, TONE, DRIVE, FLUTTER as 0 … 1.
TapeEcho make(float time, bool sync, float feedback, float tone, float drive, float flutter, double fs = 44100.0)
{
    TapeEcho t;
    t.prepare(fs, N);
    t.setOption(TapeEcho::kOptSync, sync ? 1 : 0);
    t.setParam(0, time);
    t.setParam(1, feedback);
    t.setParam(2, tone);
    t.setParam(3, drive);
    t.setParam(4, flutter);
    t.reset();
    return t;
}

// Runs `in` (mono, both channels) through t; returns L and R.
void run(TapeEcho& t, const std::vector<float>& in, std::vector<float>& l, std::vector<float>& r, double fs = 44100.0,
         double bpm = 120.0)
{
    const auto ctx = fxtest::context(fs, bpm);
    l.assign(in.size(), 0.0f);
    r.assign(in.size(), 0.0f);
    for (std::size_t b = 0; b + N <= in.size(); b += N)
    {
        float bl[N], br[N];
        std::copy(in.begin() + static_cast<long>(b), in.begin() + static_cast<long>(b + N), bl);
        std::copy(bl, bl + N, br);
        t.process(bl, br, ctx);
        std::copy(bl, bl + N, l.begin() + static_cast<long>(b));
        std::copy(br, br + N, r.begin() + static_cast<long>(b));
    }
}

std::vector<float> click(int blocks, float level = 0.5f)
{
    std::vector<float> x(static_cast<std::size_t>(blocks * N), 0.0f);
    x[0] = level;
    return x;
}

// Index of the largest |x| in [a, b).
std::size_t peakAt(const std::vector<float>& x, std::size_t a, std::size_t b)
{
    std::size_t at = a;
    for (std::size_t i = a; i < b && i < x.size(); ++i)
        if (std::fabs(x[i]) > std::fabs(x[at]))
            at = i;
    return at;
}
} // namespace

TEST_CASE("fx.tapeecho: Family::TapeEcho grids and text; the engine's TIME agrees with the catalogue", "[fx][tapeecho]")
{
    using fx::Family;
    CHECK(fx::freeGrid(Family::TapeEcho) == fx::Grid{0, 101});
    CHECK(fx::syncGrid(Family::TapeEcho) == fx::Grid{0, 14});
    CHECK(text(0.0f, false) == "10 ms");
    CHECK(text(1.0f, false) == "2950 ms");
    const char* names[] = {"1/32", "1/16T", "1/16", "1/8T", "1/16D", "1/8",  "1/4T",
                           "1/8D", "1/4",   "1/2T", "1/4D", "1/2",   "1/2D", "1BAR"};
    for (int i = 0; i < TapeEcho::kDivisions; ++i)
    {
        INFO("sync step " << i);
        CHECK(text(syncStep(i), true) == names[i]);
        CHECK(TapeEcho::divisionOf(syncStep(i)) == i);
        CHECK(TapeEcho::divisionBeats(i) == fx::syncBeats(Family::TapeEcho, i));
    }
    for (int i = 0; i <= 100; ++i)
    {
        INFO("free step " << i);
        CHECK(std::to_string(static_cast<int>(TapeEcho::freeMs(freeStep(i)) + 0.5)) + " ms" ==
              text(freeStep(i), false));
    }
    // The catalogue's default (FREE 381 ms) converts to the original's SYNC default, 1/8D, at 120 BPM.
    const auto* set = fx::effectParams("tapeecho");
    REQUIRE(set != nullptr);
    const float def = fx::defaultFor(*fx::paramByK(*set, 0), fx::kSlotInsert);
    CHECK(TapeEcho::divisionOf(fx::convertSync(def, Family::TapeEcho, true, 120.0)) == 7);
    CHECK(fx::coarseMultiplier(fx::freeGrid(Family::TapeEcho), Family::TapeEcho, def, false, false) == 1);
}

TEST_CASE("fx.tapeecho: the echo lands at the FREE and SYNC times and follows the tempo", "[fx][tapeecho]")
{
    std::vector<float> l, r;
    // FREE step 40: 10·295^0.4 = 97.2 ms; FEEDBACK 0, TONE 100 (12 kHz), DRIVE 0, FLUTTER 0 (no modulation)
    auto t = make(freeStep(40), false, 0.0f, 1.0f, 0.0f, 0.0f);
    CHECK(t.timeMs() == Approx(TapeEcho::freeMs(freeStep(40))).epsilon(1e-4));
    run(t, click(200), l, r);
    const double d = TapeEcho::freeMs(freeStep(40)) * 44.1;
    const auto at = peakAt(l, 1, l.size());
    CHECK(std::fabs(static_cast<double>(at) - d) <= 3.0);
    CHECK(l == r); // no FLUTTER: both heads read the same place
    // SYNC 1/4 at 120 BPM = 500 ms, then 1/4 at 90 BPM = 666.7 ms (the read head glides there)
    auto s = make(syncStep(8), true, 0.0f, 1.0f, 0.0f, 0.0f);
    run(s, click(500), l, r, 44100.0, 120.0);
    CHECK(s.timeMs() == Approx(500.0f).margin(0.05f));
    CHECK(std::fabs(static_cast<double>(peakAt(l, 1, l.size())) - 0.5 * 44100.0) <= 3.0);
    run(s, std::vector<float>(static_cast<std::size_t>(N), 0.0f), l, r, 44100.0, 90.0);
    CHECK(s.timeMs() == Approx(666.67f).margin(0.05f));
}

TEST_CASE("fx.tapeecho: pulling feedback down lets the existing echoes decay, then clears", "[fx][tape-tail]")
{
    const double rate = GENERATE(44100.0, 48000.0);
    auto t = make(freeStep(40), false, 0.9f, 1.0f, 0.0f, 0.0f, rate);
    std::vector<float> l, r;
    const double period = static_cast<double>(t.timeMs()) * rate / 1000.0;
    const int warm = static_cast<int>(2.5 * period / N);
    run(t, click(warm), l, r, rate);
    t.setParam(1, 0);
    run(t, std::vector<float>(static_cast<std::size_t>(12 * period / N) * N), l, r, rate);
    const auto peak = [&](int repeat) {
        const auto at = static_cast<std::size_t>(repeat * period - warm * N);
        return std::abs(l[peakAt(l, at - 64, at + 128)]);
    };
    REQUIRE(peak(3) > 0.001f);
    CHECK(peak(4) > peak(3) * 0.2f);
    CHECK(peak(4) < peak(3));
    CHECK(peak(5) < peak(4));
    CHECK(peak(10) < 1e-6f);
}

TEST_CASE("fx.tapeecho: FEEDBACK sets the repeat level; 110 % with DRIVE stays bounded", "[fx][tapeecho]")
{
    std::vector<float> l, r;
    // FREE 97.2 ms, FEEDBACK 50 (× 1.1 = 0.55), TONE 100, no DRIVE, no FLUTTER, a 20 ms 1 kHz burst at −20 dB. Each
    // pass goes through the loop's 12 kHz low-pass and 100 Hz high-pass once (and takes d + 1 samples: the record head
    // writes after it reads), so the steady middle of each repeat is 0.55·|LP(1 kHz)|·|HP(1 kHz)| of the one before.
    std::vector<float> burst(static_cast<std::size_t>(300 * N), 0.0f);
    for (int i = 0; i < 882; ++i)
        burst[static_cast<std::size_t>(i)] =
            0.1f * static_cast<float>(std::sin(6.283185307179586 * 1000.0 * i / 44100.0));
    auto t = make(freeStep(40), false, 0.5f, 1.0f, 0.0f, 0.0f);
    run(t, burst, l, r);
    const double dd = TapeEcho::freeMs(freeStep(40)) * 44.1;
    auto rms = [&](int n) // RMS of 10 ms from 300 samples into repeat n
    {
        const auto a = static_cast<std::size_t>(n * (dd + 1.0)) + 300;
        double e = 0;
        for (std::size_t i = a; i < a + 441; ++i)
            e += static_cast<double>(l[i]) * static_cast<double>(l[i]);
        return std::sqrt(e / 441.0);
    };
    const double w = 6.283185307179586 * 1000.0 / 44100.0;
    auto onePole = [](double fc) { return (6.2831853 * fc / 44100.0) / (1.0 + 6.2831853 * fc / 44100.0); };
    auto mag = [&](double a, bool highPass)
    {
        const double re = 1.0 - (1.0 - a) * std::cos(w), im = (1.0 - a) * std::sin(w);
        return (highPass ? (1.0 - a) * 2.0 * std::sin(w / 2.0) : a) / std::sqrt(re * re + im * im);
    };
    const double loop = 0.55 * mag(onePole(12000.0), false) * mag(onePole(100.0), true); // 0.538
    CHECK(rms(1) == Approx(0.1 / std::sqrt(2.0) * mag(onePole(12000.0), false)).epsilon(0.005));
    for (int n = 1; n <= 3; ++n)
    {
        INFO("repeat " << n + 1);
        CHECK(rms(n + 1) / rms(n) == Approx(loop).epsilon(0.003));
    }
    std::uint32_t s = 99u;
    // FEEDBACK 110 %, DRIVE 100, noise for 2 s then silence: finite and bounded throughout
    auto hot = make(freeStep(20), false, 1.0f, 1.0f, 1.0f, 1.0f);
    std::vector<float> noise(static_cast<std::size_t>(2000 * N), 0.0f);
    for (int i = 0; i < 1400 * N; ++i)
    {
        s = s * 1664525u + 1013904223u;
        noise[static_cast<std::size_t>(i)] = 0.9f * (static_cast<float>(s >> 8) / 8388608.0f - 1.0f);
    }
    run(hot, noise, l, r);
    float peak = 0.0f;
    for (std::size_t i = 0; i < l.size(); ++i)
    {
        REQUIRE(std::isfinite(l[i]));
        REQUIRE(std::isfinite(r[i]));
        peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
    }
    CHECK(peak < 4.0f); // the saturator holds the tape at ±1/gain·… and the make-up is at most √8
}

TEST_CASE("fx.tapeecho: 2950 ms is reachable at every sample rate, FLUTTER included", "[fx][tapeecho]")
{
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        INFO("fs " << fs);
        auto t = make(1.0f, false, 0.0f, 0.6f, 0.3f, 1.0f, fs);
        CHECK(t.timeMs() == Approx(2950.0f).margin(0.05f));
        CHECK(t.tapeLength() >= static_cast<int>(2.95 * fs) + 512);
        std::vector<float> l, r;
        const int blocks = static_cast<int>(3.2 * fs) / N;
        run(t, click(blocks), l, r, fs);
        const auto at = static_cast<double>(peakAt(l, static_cast<std::size_t>(2.8 * fs), l.size()));
        CHECK(std::fabs(at / fs - 2.95) < 0.02); // wow, flutter and drift move the head by up to ≈ 6 ms
    }
}

TEST_CASE("fx.tapeecho: FLUTTER decorrelates L and R; zero in gives exactly zero out", "[fx][tapeecho]")
{
    std::vector<float> l, r;
    auto t = make(freeStep(50), false, 0.4f, 0.6f, 0.3f, 1.0f);
    run(t, click(150), l, r);
    CHECK(l != r);
    // fresh
    auto fresh = make(freeStep(50), false, 0.4f, 0.6f, 0.3f, 0.3f);
    CHECK(fresh.asleep());
    run(fresh, std::vector<float>(static_cast<std::size_t>(50 * N), 0.0f), l, r);
    CHECK(std::all_of(l.begin(), l.end(), [](float x) { return x == 0.0f; }));
    // after kClearState: no old echo comes back
    run(t, click(10), l, r);
    t.setOption(fx::kClearState, 1);
    run(t, std::vector<float>(static_cast<std::size_t>(100 * N), 0.0f), l, r);
    CHECK(std::all_of(l.begin(), l.end(), [](float x) { return x == 0.0f; }));
    // once the tape has played out (FEEDBACK 40: repeats fall 8 dB each), it sleeps: exact zeros
    auto tail = make(freeStep(50), false, 0.4f, 0.6f, 0.3f, 0.3f);
    run(tail, click(2000), l, r);
    CHECK(tail.asleep());
    CHECK(std::all_of(l.end() - 10 * N, l.end(), [](float x) { return x == 0.0f; }));
}

namespace
{
// The same knobs, tempo and signal into two instances, one through process() and one through the reference.
// Returns how many blocks ran awake and asleep. A knob moves every knobEvery blocks and the tape is cleared every
// clearEvery.
struct Parity
{
    int awake = 0, asleep = 0;
    bool same = true;
    int firstDifference = -1;
};
Parity compare(double fs, int blocks, std::uint32_t seed, bool shortDelays, int knobEvery = 37, int clearEvery = 1777)
{
    const base::os::ScopedDenormalsOff ftz; // the audio thread's numerics
    TapeEcho vector, scalar;
    vector.prepare(fs, N);
    scalar.prepare(fs, N);
    std::uint32_t s = seed;
    auto rnd = [&s]()
    {
        s = s * 1664525u + 1013904223u;
        return static_cast<float>(s >> 8) / 16777216.0f;
    };
    Parity out;
    double bpm = 120.0;
    for (int b = 0; b < blocks; ++b)
    {
        // A knob, the SYNC option, a tape clear or the tempo now and then; FEEDBACK up to 110 %.
        if (b % knobEvery == 5)
        {
            const int index = static_cast<int>(rnd() * 5.0f);
            float value = rnd();
            if (shortDelays && index == 0)
                value = 0.0f; // the shortest TIME
            if (shortDelays && index == 4)
                value = 1.0f; // FLUTTER full: the drift takes the read to the tape's newest samples
            vector.setParam(index, value);
            scalar.setParam(index, value);
        }
        if (b % 211 == 100)
        {
            const int sync = rnd() < 0.5f ? 1 : 0;
            vector.setOption(TapeEcho::kOptSync, sync);
            scalar.setOption(TapeEcho::kOptSync, sync);
        }
        if (b % clearEvery == clearEvery * 5 / 6)
        {
            vector.setOption(fx::kClearState, 1);
            scalar.setOption(fx::kClearState, 1);
        }
        if (b % 331 == 7)
            bpm = 40.0 + 400.0 * static_cast<double>(rnd());
        const auto ctx = fxtest::context(fs, bpm);
        // Bursts of noise with gaps; one long silence (the tape plays out and the effect sleeps), then sound again.
        const bool silence = (b >= blocks / 2 && b < blocks / 2 + blocks / 4) || b % 9 >= 6;
        float gl[N], gr[N], wl[N], wr[N];
        for (int i = 0; i < N; ++i)
        {
            gl[i] = wl[i] = silence ? 0.0f : 0.7f * (2.0f * rnd() - 1.0f);
            gr[i] = wr[i] = silence ? 0.0f : 0.7f * (2.0f * rnd() - 1.0f);
        }
        vector.process(gl, gr, ctx);
        scalar.processScalar(wl, wr, ctx);
        bool same = vector.asleep() == scalar.asleep() &&
                    std::bit_cast<std::uint32_t>(vector.delaySamples()) ==
                        std::bit_cast<std::uint32_t>(scalar.delaySamples()) &&
                    std::bit_cast<std::uint32_t>(vector.timeMs()) == std::bit_cast<std::uint32_t>(scalar.timeMs());
        for (int i = 0; i < N && same; ++i)
            same = std::bit_cast<std::uint32_t>(gl[i]) == std::bit_cast<std::uint32_t>(wl[i]) &&
                   std::bit_cast<std::uint32_t>(gr[i]) == std::bit_cast<std::uint32_t>(wr[i]);
        if (! same && out.same)
        {
            out.same = false;
            out.firstDifference = b;
        }
        ++(scalar.asleep() ? out.asleep : out.awake);
    }
    return out;
}
} // namespace

TEST_CASE("fx.tapeecho: process gives the original loop's bits", "[fx][tapeecho][simd]")
{
    // Long enough to pass the ring's seam several times awake (the tape is 2,042 blocks at 44.1 kHz) and to sleep.
    for (const double fs : {44100.0, 48000.0})
    {
        const auto p = compare(fs, 12000, fs == 44100.0 ? 99u : 7u, false);
        INFO("rate " << fs << " first difference at block " << p.firstDifference);
        CHECK(p.same);
        CHECK(p.awake > 5000); // across the seam more than twice
        CHECK(p.asleep > 100); // the idle path too
    }
}

TEST_CASE("fx.tapeecho: a tape still filling, or crossing the ring's end, gives the original loop's bits",
          "[fx][tapeecho][simd]")
{
    // After each clear the heads pass from tape that is not recorded yet to its first samples, at any frame of a group.
    // At the low rates the ring ends every few hundred blocks, at a frame that is not a multiple of four. At 1,024 Hz
    // every eighth time round it ends with a block.
    for (const double fs : {1024.0, 4000.0, 8000.0, 44100.0, 48000.0, 96000.0})
        for (const int clearEvery : {61, 211, 100000})
        {
            const auto p = compare(fs, 5000, static_cast<std::uint32_t>(fs) + 3u, false, 11, clearEvery);
            INFO("rate " << fs << ", a clear every " << clearEvery << " blocks: first difference at block "
                         << p.firstDifference);
            CHECK(p.same);
            CHECK(p.awake > 2000);
        }
}

TEST_CASE("fx.tapeecho: a TIME jump onto blank tape keeps the feedback history", "[fx][tapeecho][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    const auto ctx = fxtest::context(44100.0);
    auto vector = make(0.0f, false, 0.85f, 0.1f, 0.65f, 0.6f);
    auto scalar = make(0.0f, false, 0.85f, 0.1f, 0.65f, 0.6f);
    // Move beyond the recording after the first repeats, then back into
    // audio written while the heads were still over unrecorded tape.
    float before = 0.0f, after = 0.0f;
    for (int b = 0; b < 400; ++b)
    {
        if (b == 16 || b == 48)
            for (auto* tape : {&vector, &scalar})
                tape->setParam(0, b == 16 ? 1.0f : 0.0f);
        float l[N]{}, r[N]{}, sl[N]{}, sr[N]{};
        if (b < 48)
            l[7] = r[7] = sl[7] = sr[7] = 0.35f;
        vector.process(l, r, ctx);
        scalar.processScalar(sl, sr, ctx);
        INFO("block " << b);
        REQUIRE(std::memcmp(l, sl, sizeof l) == 0);
        REQUIRE(std::memcmp(r, sr, sizeof r) == 0);
        for (float sample : l)
        {
            if (b < 16)
                before = std::max(before, std::fabs(sample));
            if (b >= 48)
                after = std::max(after, std::fabs(sample));
        }
    }
    CHECK(before > 0.01f);
    CHECK(after > 0.01f);
}

TEST_CASE("fx.tapeecho: the first repeat starts on the original loop's frame", "[fx][tapeecho][simd]")
{
    // One click on a cleared tape, with the heads standing still: each TIME puts the edge of the recording at another
    // place in its group of four, and the interpolation reaches one frame before it.
    const base::os::ScopedDenormalsOff ftz; // the audio thread's numerics
    const auto ctx = fxtest::context(44100.0, 120.0);
    for (int step = 0; step <= 40; ++step)
    {
        INFO("TIME step " << step);
        auto vector = make(freeStep(step), false, 0.3f, 1.0f, 0.2f, 0.0f);
        auto scalar = make(freeStep(step), false, 0.3f, 1.0f, 0.2f, 0.0f);
        float heard = 0.0f;
        bool same = true;
        for (int b = 0; b < 160; ++b)
        {
            float l[N] {}, r[N] {}, sl[N] {}, sr[N] {};
            if (b == 0)
                l[step % N] = r[step % N] = sl[step % N] = sr[step % N] = 0.5f;
            vector.process(l, r, ctx);
            scalar.processScalar(sl, sr, ctx);
            for (int i = 0; i < N; ++i)
            {
                same = same && std::bit_cast<std::uint32_t>(l[i]) == std::bit_cast<std::uint32_t>(sl[i]) &&
                       std::bit_cast<std::uint32_t>(r[i]) == std::bit_cast<std::uint32_t>(sr[i]);
                heard = std::max(heard, std::fabs(l[i]));
            }
        }
        CHECK(same);
        CHECK(heard > 0.05f);
    }
}

TEST_CASE("fx.tapeecho: a block whose newest read is the ring's first frame gives the original loop's bits",
          "[fx][tapeecho][simd]")
{
    // The heads stand still, half a frame past 12,000 frames. The first time round the ring, block 2,409 starts 64
    // frames short of that: all its taps lie at the ring's end but the last frame's newest, which is the ring's first.
    const base::os::ScopedDenormalsOff ftz; // the audio thread's numerics
    constexpr double fs = 48000.0, delay = 12000.5;
    constexpr int kAt = 2409;
    const auto ctx = fxtest::context(fs, 0.5 * 60.0 * fs / delay); // SYNC 1/8
    auto vector = make(syncStep(5), true, 0.3f, 1.0f, 0.2f, 0.0f, fs), scalar = make(syncStep(5), true, 0.3f, 1.0f, 0.2f, 0.0f, fs);
    REQUIRE(kAt * N - vector.tapeLength() + N == 12000);
    std::uint32_t s = 11u;
    int firstDifference = -1;
    for (int b = 0; b <= kAt + 4; ++b)
    {
        float l[N], r[N], sl[N], sr[N];
        for (int i = 0; i < N; ++i)
        {
            s = s * 1664525u + 1013904223u;
            l[i] = r[i] = sl[i] = sr[i] = static_cast<float>(s >> 8) / 16777216.0f - 0.5f;
        }
        vector.process(l, r, ctx);
        scalar.processScalar(sl, sr, ctx);
        for (int i = 0; i < N; ++i)
            if (firstDifference < 0 && (std::bit_cast<std::uint32_t>(l[i]) != std::bit_cast<std::uint32_t>(sl[i]) ||
                                        std::bit_cast<std::uint32_t>(r[i]) != std::bit_cast<std::uint32_t>(sr[i])))
                firstDifference = b;
    }
    CHECK(vector.delaySamples() == Approx(delay).margin(0.01));
    CHECK(firstDifference == -1);
}

TEST_CASE("fx.tapeecho: it falls asleep in the original loop's block, whichever frame the sound ended on",
          "[fx][tapeecho][simd]")
{
    // The sleep counts from the last sound on the tape. Over a block's 64 last frames, one frame too many or too few
    // moves the block it falls asleep in.
    const base::os::ScopedDenormalsOff ftz; // the audio thread's numerics
    const auto ctx = fxtest::context(44100.0, 120.0);
    constexpr int kSound = 60; // blocks: the tape is recorded further back than the shortest TIME reads
    for (int last = 0; last < N; ++last)
    {
        INFO("the sound's last frame " << last);
        auto vector = make(0.0f, false, 0.0f, 0.6f, 0.0f, 0.0f), scalar = make(0.0f, false, 0.0f, 0.6f, 0.0f, 0.0f);
        int slept = -1, reference = -1;
        for (int b = 0; b < 1000 && (slept < 0 || reference < 0); ++b)
        {
            float l[N] {}, r[N] {}, sl[N] {}, sr[N] {};
            const int sounding = b < kSound ? N : b == kSound ? last + 1 : 0;
            std::fill_n(l, sounding, 0.25f);
            std::fill_n(r, sounding, 0.25f);
            std::fill_n(sl, sounding, 0.25f);
            std::fill_n(sr, sounding, 0.25f);
            vector.process(l, r, ctx);
            scalar.processScalar(sl, sr, ctx);
            if (b > kSound && slept < 0 && vector.asleep())
                slept = b;
            if (b > kSound && reference < 0 && scalar.asleep())
                reference = b;
        }
        CHECK(reference > kSound);
        CHECK(slept == reference);
    }
}

TEST_CASE("fx.tapeecho: a NaN from the effect before it is gone in the original loop's block", "[fx][tapeecho][simd]")
{
    // The filters and the tape hold a NaN until the tape is cleared, which the measured level must not put off.
    const base::os::ScopedDenormalsOff ftz; // the audio thread's numerics
    const auto ctx = fxtest::context(44100.0, 120.0);
    constexpr int kBad = 60, kBlocks = 1000;
    for (const bool sounding : {false, true}) // what follows the NaN: silence, or more sound
        for (const int frame : {0, 13, N - 1})
        {
            INFO("sounding " << sounding << ", the NaN's frame " << frame);
            auto vector = make(0.0f, false, 0.5f, 0.6f, 0.0f, 0.0f), scalar = make(0.0f, false, 0.5f, 0.6f, 0.0f, 0.0f);
            int healed = -1, reference = -1, different = 0;
            for (int b = 0; b < kBlocks; ++b)
            {
                float l[N], r[N], sl[N], sr[N];
                std::fill_n(l, N, b <= kBad || sounding ? 0.25f : 0.0f);
                if (b == kBad)
                    l[frame] = std::numeric_limits<float>::quiet_NaN();
                std::copy_n(l, N, r);
                std::copy_n(l, N, sl);
                std::copy_n(l, N, sr);
                vector.process(l, r, ctx);
                scalar.processScalar(sl, sr, ctx);
                const auto finite = [](const float* x)
                { return std::all_of(x, x + N, [](float v) { return std::isfinite(v); }); };
                const bool good = finite(l) && finite(r), goodReference = finite(sl) && finite(sr);
                if (! good)
                    healed = -1;
                else if (b > kBad && healed < 0)
                    healed = b;
                if (! goodReference)
                    reference = -1;
                else if (b > kBad && reference < 0)
                    reference = b;
                different +=
                    good != goodReference || (good && (! std::equal(l, l + N, sl) || ! std::equal(r, r + N, sr)));
            }
            CHECK(reference > kBad + 1); // the NaN did stay for a while
            CHECK(healed == reference);
            CHECK(different == 0);
        }
}

TEST_CASE("fx.tapeecho: a read next to the record head still gives the original loop's bits", "[fx][tapeecho][simd]")
{
    // At a very low rate the shortest TIME is the 4-frame floor and full FLUTTER moves the read onto the samples
    // the last frames recorded: no four frames can be read together, and the ring (1,406 frames) wraps every 22
    // blocks.
    const auto p = compare(300.0, 6000, 5u, true);
    INFO("first difference at block " << p.firstDifference);
    CHECK(p.same);
    CHECK(p.awake > 2000);
    TapeEcho t;
    t.prepare(300.0, N);
    t.setOption(TapeEcho::kOptSync, 0);
    t.setParam(0, 0.0f);
    CHECK(t.timeMs() * 300.0f / 1000.0f == Approx(4.0f)); // the floor is what this case runs on
}

TEST_CASE("fx.tapeecho: live DRIVE and FLUTTER edits continue from the playing echo", "[fx][tapeecho][automation]")
{
    for (const double fs : {44100.0, 48000.0, 96000.0})
        for (const int knob : {3, 4})
        {
            CAPTURE(fs, knob);
            auto edited = make(0.0f, false, 0.25f, 0.6f, 0.0f, 0.0f, fs);
            auto parked = make(0.0f, false, 0.25f, 0.6f, 0.0f, 0.0f, fs);
            const auto ctx = fxtest::context(fs);
            float difference = 0.0f;
            for (int b = 0; b < 300; ++b)
            {
                float l[N], r[N], refL[N], refR[N];
                for (int i = 0; i < N; ++i)
                    l[i] = r[i] = refL[i] = refR[i] = 0.24f * std::sin(0.072f * static_cast<float>(b * N + i));
                if (b == 256)
                    edited.setParam(knob, 1.0f);
                edited.process(l, r, ctx);
                parked.process(refL, refR, ctx);
                if (b == 256)
                {
                    CHECK(l[0] == refL[0]);
                    CHECK(r[0] == refR[0]);
                }
                if (b >= 256)
                    for (int i = 0; i < N; ++i)
                        difference = std::max(difference, std::fabs(l[i] - refL[i]));
            }
            CHECK(difference > 0.01f);
        }
}

TEST_CASE("fx.tapeecho: a quiet tape wakes at the stereo threshold on the last frame", "[fx][tapeecho]")
{
    auto tape = make(0.0f, false, 0.0f, 0.6f, 0.0f, 0.0f);
    const auto ctx = fxtest::context(44100.0);
    float l[N]{}, r[N]{};
    l[N - 1] = 0.5e-6f;
    tape.process(l, r, ctx);
    REQUIRE(tape.asleep());
    l[N - 1] = 0.5e-6f;
    r[N - 1] = -0.5e-6f;
    tape.process(l, r, ctx);
    CHECK_FALSE(tape.asleep());
}
