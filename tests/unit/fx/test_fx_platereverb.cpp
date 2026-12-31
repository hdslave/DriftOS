// PLATE REVERB (fx/effects/PlateReverb.*; ported from tristantinus's SP-16 APP, its own code): sample for sample the
// original's plate at 44.1 kHz (ROOM SIZE glide and DECAY ramp included), its lines sized for the rate (the original's
// sizes at 44.1 kHz, the same tail at 48 and 96 kHz), the idle gate (zero in gives exact zeros out: fresh, after
// kClearState and once the tail has died), DECAY and ROOM SIZE, a decorrelated stereo tail, and the knob set.
// process() gives the bits of the original loop (processScalar) at every rate, through knob moves, the ROOM SIZE
// glide, the DECAY ramp, the lines' wrap, clears, sleep and waking.
#include "unit/fx/FxTestUtil.h"

#include "base/os/Fpu.h"
#include "fx/EffectRegistry.h"
#include "fx/Knobs.h"
#include "fx/effects/PlateReverb.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using Catch::Approx;
using fx::PlateReverb;

namespace
{
constexpr int N = base::kBlockFrames;

// PRE DELAY, ROOM SIZE, DECAY, DAMPING, TONE as 0 … 1; prepared, set, then reset (a slot switched in).
PlateReverb make(float pre, float size, float decay, float damping, float tone, double fs = 44100.0)
{
    PlateReverb p;
    p.prepare(fs, N);
    p.setParam(0, pre);
    p.setParam(1, size);
    p.setParam(2, decay);
    p.setParam(3, damping);
    p.setParam(4, tone);
    p.reset();
    return p;
}

void block(PlateReverb& p, std::vector<float>& l, std::vector<float>& r, std::size_t at, double fs = 44100.0)
{
    p.process(l.data() + at, r.data() + at, fxtest::context(fs));
}

// The same deterministic noise as the reference run: an LCG, 24 bits to −1 … 1.
struct Noise
{
    std::uint32_t s = 12345u;
    float next()
    {
        s = s * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<std::int32_t>(s >> 8)) / 8388608.0f - 1.0f;
    }
};

// An impulse (both channels) at sample 0, `seconds` of output.
void impulse(PlateReverb& p, double fs, double seconds, std::vector<float>& l, std::vector<float>& r)
{
    const auto blocks = static_cast<std::size_t>(seconds * fs / N) + 1;
    l.assign(blocks * N, 0.0f);
    r.assign(blocks * N, 0.0f);
    l[0] = r[0] = 0.5f;
    for (std::size_t b = 0; b < blocks; ++b)
        block(p, l, r, b * N, fs);
}

double energy(const std::vector<float>& l, const std::vector<float>& r, std::size_t a, std::size_t b)
{
    double e = 0;
    for (std::size_t i = a; i < b && i < l.size(); ++i)
    {
        const auto x = static_cast<double>(l[i]), y = static_cast<double>(r[i]);
        e += x * x + y * y;
    }
    return e;
}

// Seconds until the tail's energy (in 10 ms windows) has fallen 40 dB below its loudest window.
double fall40(const std::vector<float>& l, const std::vector<float>& r, double fs)
{
    const auto w = static_cast<std::size_t>(0.01 * fs);
    double peak = 0;
    for (std::size_t a = 0; a + w <= l.size(); a += w)
        peak = std::max(peak, energy(l, r, a, a + w));
    std::size_t last = 0;
    for (std::size_t a = 0; a + w <= l.size(); a += w)
        if (energy(l, r, a, a + w) >= peak * 1e-4)
            last = a + w;
    return static_cast<double>(last) / fs;
}
} // namespace

TEST_CASE("fx.platereverb: the original's plate sample for sample at 44.1 kHz (glide and ramp included)",
          "[fx][platereverb]")
{
    // The reference values are the original's output for this run (its own code, compiled as published with this
    // project's -ffp-contract=off, MIX 100 so its output is the wet signal): noise for 4096 samples, then silence;
    // ROOM SIZE 50 → 80 at block 100 (a glide), DECAY 70 → 40, DAMPING 30 → 60 and TONE 80 → 50 at block 450. The
    // port matched it bit for bit (44.1 and 48 kHz); the margin allows another compiler's rounding.
    struct Ref
    {
        int at;
        float l, r;
    };
    constexpr Ref kRef[] = {{2047, -0.0439497158f, 0.0311090276f},   {4095, 0.130802155f, -0.0351037011f},
                            {5000, -0.0221631154f, -0.0332291909f},  {6400, 0.113418221f, -0.0192381851f},
                            {6500, -0.20270279f, 0.0417524688f},     {9000, 0.0098019056f, 0.131594673f},
                            {12000, -0.0807539225f, -0.00367238023f}, {20000, -0.00746559398f, -0.0533889718f},
                            {25000, 0.0161858182f, -0.0440243557f},  {28800, -0.0484627075f, 0.0538263507f},
                            {29000, 0.00596206589f, -0.0115340315f}, {33000, -0.0206085946f, -0.0553340092f},
                            {44799, -0.00448706048f, 0.0130581316f}};
    constexpr int kBlocks = 700;
    std::vector<float> l(kBlocks * N, 0.0f), r(kBlocks * N, 0.0f);
    Noise n;
    for (int i = 0; i < 4096; ++i)
    {
        l[static_cast<std::size_t>(i)] = 0.5f * n.next();
        r[static_cast<std::size_t>(i)] = 0.5f * n.next();
    }
    auto p = make(0.25f, 0.5f, 0.7f, 0.3f, 0.8f);
    for (int b = 0; b < kBlocks; ++b)
    {
        if (b == 100)
            p.setParam(1, 0.8f);
        if (b == 450)
        {
            p.setParam(2, 0.4f);
            p.setParam(3, 0.6f);
            p.setParam(4, 0.5f);
        }
        block(p, l, r, static_cast<std::size_t>(b * N));
    }
    for (const auto& x : kRef)
    {
        INFO("sample " << x.at);
        CHECK(l[static_cast<std::size_t>(x.at)] == Approx(x.l).margin(1e-6));
        CHECK(r[static_cast<std::size_t>(x.at)] == Approx(x.r).margin(1e-6));
    }
    float early = 0; // PRE DELAY 25 = 882 samples: nothing (but the denormal guard's residue) before it
    for (int i = 0; i < 564; ++i)
        early = std::max(early, std::fabs(l[static_cast<std::size_t>(i)]));
    CHECK(early < 1e-15f);
    CHECK(energy(l, r, 0, l.size()) == Approx(356.957807).epsilon(1e-6)); // the reference run's total
}

TEST_CASE("fx.platereverb: lines sized for the rate: the original's at 44.1 kHz, the same tail at 48 and 96 kHz",
          "[fx][platereverb]")
{
    // 44.1 kHz: PRE 4096 + four diffusers × 1024 + per branch 2048 + 8192 + 8192 + 8192 (the original's fixed sizes)
    const auto plate = make(0, 0.5f, 0.5f, 0.3f, 0.8f);
    CHECK(plate.storageFloats() == plate.lineFloats() + 12u * 8u);
    CHECK(plate.lineFloats() == 4096u + 4u * 1024u + 2u * (2048u + 3u * 8192u));
    // PRE DELAY 100 is 80 ms at every rate (the original's fixed 4096-sample line held 46 ms at 96 kHz)
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        INFO("fs " << fs);
        CHECK(make(1, 0.5f, 0.5f, 0.3f, 0.8f, fs).preDelaySamples() == static_cast<int>(0.08f * static_cast<float>(fs)));
    }
    // ROOM SIZE 100, DECAY 90: the longest tank (its first line is 8618 samples at 48 kHz, past the original's 8192)
    std::vector<float> l, r;
    double t44 = 0;
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        INFO("fs " << fs);
        auto p = make(0, 1, 0.9f, 0.3f, 0.8f, fs);
        impulse(p, fs, 12.0, l, r);
        const double t = fall40(l, r, fs);
        if (fs == 44100.0)
            t44 = t;
        CHECK(t > 2.0);
        CHECK(t == Approx(t44).epsilon(0.03));
    }
}

TEST_CASE("fx.platereverb: zero in gives exact zeros out: fresh, after kClearState, and once the tail has died",
          "[fx][platereverb]")
{
    std::vector<float> l(200 * N, 0.0f), r(200 * N, 0.0f);
    auto p = make(0, 0.5f, 0.5f, 0.3f, 0.8f);
    CHECK(p.asleep());
    for (int b = 0; b < 4; ++b)
        block(p, l, r, static_cast<std::size_t>(b * N));
    for (float v : l)
        CHECK(v == 0.0f);
    CHECK(p.asleep());
    // a click wakes it; kClearState mid-tail: the next silent block is exact zeros
    l.assign(l.size(), 0.0f);
    r.assign(r.size(), 0.0f);
    l[0] = r[0] = 0.5f;
    for (int b = 0; b < 40; ++b)
        block(p, l, r, static_cast<std::size_t>(b * N));
    CHECK_FALSE(p.asleep());
    CHECK(energy(l, r, 20 * N, 40 * N) > 1e-4);
    p.setOption(fx::kClearState, 1);
    block(p, l, r, 40 * N);
    for (int i = 40 * N; i < 41 * N; ++i)
        CHECK(l[static_cast<std::size_t>(i)] == 0.0f);
    CHECK(p.asleep());
    // the tail dies on its own: DECAY 0, a click, then silence: asleep within 0.5 s + the tail, exact zeros after
    auto q = make(0, 0.5f, 0.0f, 0.3f, 0.8f);
    std::vector<float> ql, qr;
    impulse(q, 44100.0, 3.0, ql, qr);
    CHECK(q.asleep());
    const auto tail = static_cast<std::size_t>(2.5 * 44100.0);
    CHECK(energy(ql, qr, tail, ql.size()) == 0.0);
    CHECK(energy(ql, qr, 0, tail) > 1e-4);
}

TEST_CASE("fx.platereverb: DECAY lengthens the tail, ROOM SIZE glides, L and R are decorrelated", "[fx][platereverb]")
{
    std::vector<float> l, r;
    double t[2];
    for (int i = 0; i < 2; ++i)
    {
        auto p = make(0, 0.5f, i == 0 ? 0.3f : 0.8f, 0.3f, 0.8f);
        impulse(p, 44100.0, 8.0, l, r);
        t[i] = fall40(l, r, 44100.0);
    }
    CHECK(t[1] > 2.0 * t[0]);
    CHECK(PlateReverb::feedbackOf(0) == Approx(0.25f));
    CHECK(PlateReverb::feedbackOf(1) == Approx(0.95f));

    // decorrelated: the tail's L / R correlation is small
    double lr = 0, ll = 0, rr = 0;
    for (std::size_t i = 4410; i < 44100; ++i)
    {
        const auto a = static_cast<double>(l[i]), b = static_cast<double>(r[i]);
        lr += a * b;
        ll += a * a;
        rr += b * b;
    }
    CHECK(std::fabs(lr / std::sqrt(ll * rr)) < 0.5);

    // ROOM SIZE 0 → 100 while ringing: the scale moves at most 0.8·k/1.5 per second, reaching 1.2·k in ≈ 1.5 s
    auto p = make(0, 0.0f, 0.8f, 0.3f, 0.8f);
    const float k = 44100.0f / 29761.0f, step = k * 0.8f / 1.5f * N / 44100.0f;
    std::vector<float> bl(N, 0.0f), br(N, 0.0f);
    bl[0] = br[0] = 0.5f;
    p.process(bl.data(), br.data(), fxtest::context());
    CHECK(p.roomScale() == Approx(0.4f * k));
    p.setParam(1, 1.0f);
    float last = p.roomScale(), widest = 0;
    int blocks = 0;
    while (p.roomScale() < 1.2f * k - 1e-5f && blocks < 2000)
    {
        bl.assign(N, 0.0f);
        br.assign(N, 0.0f);
        p.process(bl.data(), br.data(), fxtest::context());
        widest = std::max(widest, p.roomScale() - last);
        last = p.roomScale();
        ++blocks;
    }
    CHECK_FALSE(p.asleep());
    CHECK(widest <= step * 1.0001f);
    CHECK(blocks * N / 44100.0 == Approx(1.5).margin(0.01));
}

TEST_CASE("fx.platereverb: the knob set, the descriptor and every FX slot", "[fx][platereverb]")
{
    const auto* d = fx::EffectRegistry::builtin().find("platereverb");
    REQUIRE(d != nullptr);
    CHECK(d->name == "PLATE REVERB");
    CHECK(d->visual == "decayCurve");
    CHECK(d->slots == fx::kAllSlotKinds);
    for (const std::uint8_t slot : {fx::kSlotInsert, fx::kSlotSend, fx::kSlotMaster})
    {
        const auto* set = fx::effectParams("platereverb", slot);
        REQUIRE(set != nullptr);
        REQUIRE(set->params.size() == 6);
        CHECK(set->options.empty());
    }
    const auto& set = *fx::effectParams("platereverb", fx::kSlotInsert);
    const char* labels[] = {"PRE DELAY", "ROOM SIZE", "DECAY", "DAMPING", "TONE", "MIX RATIO"};
    const float defaults[] = {0.0f, 0.5f, 0.5f, 0.3f, 0.8f, 0.3f};
    for (int k = 0; k < 6; ++k)
    {
        const auto* p = fx::paramByK(set, k);
        REQUIRE(p != nullptr);
        CHECK(p->label == labels[k]);
        CHECK(fx::defaultFor(*p, fx::kSlotInsert) == Approx(defaults[k]));
    }
    CHECK(fx::defaultFor(*fx::paramByK(set, 5), fx::kSlotSend) == Approx(1.0f));
    CHECK(fx::defaultFor(*fx::paramByK(set, 5), fx::kSlotMaster) == Approx(0.5f));
    char b[32];
    fx::paramByK(set, 0)->format(1.0f, b, sizeof b);
    CHECK(std::string(b) == "80.0 ms");
    fx::paramByK(set, 0)->format(0.25f, b, sizeof b);
    CHECK(std::string(b) == "20.0 ms");
    CHECK(PlateReverb::preDelayMs(0.25f) == Approx(20.0f));
    fx::paramByK(set, 1)->format(0.5f, b, sizeof b);
    CHECK(std::string(b) == "50");
    fx::paramByK(set, 5)->format(0.3f, b, sizeof b);
    CHECK(std::string(b) == "30 %");
}

namespace
{
struct PlateParity
{
    bool same = true;
    int firstDifference = -1, awake = 0, asleep = 0, gliding = 0;
};
// The same knobs and signal into two instances, one through process() and one through the reference. ROOM SIZE moves
// every sizeEvery blocks and the plate is cleared every clearEvery.
PlateParity comparePlates(double fs, int blocks, std::uint32_t seed, int sizeEvery = 1500, int clearEvery = 2203)
{
    const base::os::ScopedDenormalsOff ftz; // the audio thread's numerics
    PlateReverb vector, scalar;
    vector.prepare(fs, N);
    scalar.prepare(fs, N);
    const auto ctx = fxtest::context(fs);
    std::uint32_t s = seed;
    auto rnd = [&s]()
    {
        s = s * 1664525u + 1013904223u;
        return static_cast<float>(s >> 8) / 16777216.0f;
    };
    PlateParity out;
    for (int b = 0; b < blocks; ++b)
    {
        // A knob now and then: PRE DELAY (0 and its ends included), DECAY (a ramp across the next block), DAMPING,
        // TONE; ROOM SIZE more rarely (a glide of up to 1.5 s follows each move); a clear once in a while.
        if (b % 53 == 9)
        {
            constexpr int kKnob[] = {0, 2, 3, 4};
            const int index = kKnob[static_cast<int>(rnd() * 4.0f) & 3];
            float value = rnd();
            if (index == 0 && b % 3 == 0)
                value = b % 2 == 0 ? 0.0f : 1.0f;
            vector.setParam(index, value);
            scalar.setParam(index, value);
        }
        if (b % sizeEvery == sizeEvery * 4 / 15)
        {
            const float size = rnd();
            vector.setParam(1, size);
            scalar.setParam(1, size);
        }
        if (b % clearEvery == clearEvery * 19 / 22)
        {
            vector.setOption(fx::kClearState, 1);
            scalar.setOption(fx::kClearState, 1);
        }
        // Bursts with gaps; one long silence (the tail dies and the plate sleeps), then sound again: first on the
        // right channel alone (the idle gate must hear it), later left and right in antiphase for a long stretch
        // (their sum is exactly zero, so only the cross-feed's denormal guard moves in the tank).
        const int wake = blocks / 2 + blocks / 3;
        const bool silence = (b >= blocks / 2 && b < wake) || b % 7 >= 5;
        const bool rightOnly = b >= wake && b < wake + 40;
        const bool antiphase = b >= blocks / 8 && b < blocks / 8 + blocks / 6;
        float gl[N], gr[N], wl[N], wr[N];
        for (int i = 0; i < N; ++i)
        {
            const float x = 0.7f * (2.0f * rnd() - 1.0f), y = 0.7f * (2.0f * rnd() - 1.0f);
            gl[i] = wl[i] = silence || rightOnly ? 0.0f : x;
            gr[i] = wr[i] = silence ? 0.0f : (antiphase ? -x : y);
        }
        const float before = scalar.roomScale();
        vector.process(gl, gr, ctx);
        scalar.processScalar(wl, wr);
        bool same = vector.asleep() == scalar.asleep() &&
                    std::bit_cast<std::uint32_t>(vector.roomScale()) == std::bit_cast<std::uint32_t>(scalar.roomScale());
        for (int i = 0; i < N && same; ++i)
            same = std::bit_cast<std::uint32_t>(gl[i]) == std::bit_cast<std::uint32_t>(wl[i]) &&
                   std::bit_cast<std::uint32_t>(gr[i]) == std::bit_cast<std::uint32_t>(wr[i]);
        if (! same && out.same)
        {
            out.same = false;
            out.firstDifference = b;
        }
        ++(scalar.asleep() ? out.asleep : out.awake);
        out.gliding += scalar.roomScale() != before ? 1 : 0;
    }
    return out;
}
} // namespace

TEST_CASE("fx.platereverb: process gives the original loop's bits at every rate", "[fx][platereverb][simd]")
{
    // The longest line wraps every 128 blocks at 44.1 kHz; 9,000 blocks pass every line's end many times, awake.
    for (const double fs : {44100.0, 48000.0, 96000.0, 8000.0})
    {
        const auto p = comparePlates(fs, 9000, static_cast<std::uint32_t>(fs));
        INFO("rate " << fs << " first difference at block " << p.firstDifference);
        CHECK(p.same);
        CHECK(p.awake > 3000);   // mostly four frames at a time
        CHECK(p.asleep > 100);   // the idle path, and the guarded blocks after each waking
        CHECK(p.gliding > 100);  // ROOM SIZE gliding: fractional ages, four frames at a time too
        CHECK(p.gliding < p.awake / 2);
        INFO("awake " << p.awake << " asleep " << p.asleep << " gliding " << p.gliding);
        CHECK(p.awake + p.asleep == 9000);
    }
}

TEST_CASE("fx.platereverb: a room that keeps moving gives the original loop's bits", "[fx][platereverb][simd]")
{
    // A new ROOM SIZE before the last glide ends, in both directions, through every line's end and many turns of the
    // LFO; and clears, after which the next glide reads lines that are only partly written.
    for (const double fs : {8000.0, 44100.0, 48000.0, 96000.0, 192000.0})
    {
        const auto p = comparePlates(fs, 6000, static_cast<std::uint32_t>(fs) + 1u, 31, 173);
        INFO("rate " << fs << " first difference at block " << p.firstDifference << ", gliding " << p.gliding);
        CHECK(p.same);
        CHECK(p.gliding > 2000);
    }
}

TEST_CASE("fx.platereverb: expanding a freshly cleared tank never exposes old history", "[fx][platereverb]")
{
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        INFO("rate " << fs);
        auto a = make(1, 1, 0.9f, 0.3f, 0.8f, fs);
        auto b = make(1, 1, 0.9f, 0.3f, 0.8f, fs);
        Noise noise;
        float al[N], ar[N], bl[N], br[N];
        const auto ctx = fxtest::context(fs);
        // Cover the entire 32768-sample ring even at 96 kHz.
        for (int j = 0; j < 520; ++j)
        {
            for (int i = 0; i < N; ++i)
            {
                al[i] = ar[i] = noise.next();
                bl[i] = br[i] = -al[i];
            }
            a.process(al, ar, ctx);
            b.process(bl, br, ctx);
        }
        for (auto* plate : {&a, &b})
        {
            plate->setParam(0, 0);
            plate->setParam(1, 0);
            plate->setOption(fx::kClearState, 1);
        }
        for (int j = 0; j < 360; ++j)
        {
            // Immediately after covering the pre-delay ring, ask for the longest taps.
            if (j == (fs <= 48000.0 ? 4096 : 8192) / N)
                for (auto* plate : {&a, &b})
                {
                    plate->setParam(0, 1);
                    plate->setParam(1, 1);
                }
            for (int i = 0; i < N; ++i)
                al[i] = ar[i] = bl[i] = br[i] = noise.next() * 0.1f;
            a.process(al, ar, ctx);
            b.process(bl, br, ctx);
            REQUIRE(std::equal(al, al + N, bl));
            REQUIRE(std::equal(ar, ar + N, br));
        }
    }
}

TEST_CASE("fx.platereverb: a stationary plate follows each modulation step through phase wraps",
          "[fx][platereverb][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    for (double rate : {8000., 44100., 96000.})
    {
        PlateReverb plate, reference;
        const auto ctx = fxtest::context(rate);
        for (auto* p : {&plate, &reference})
        {
            p->prepare(rate, N);
            p->setParam(1, 0.0f);
            p->setParam(2, 0.85f);
            p->reset();
        }
        // Stay on the fixed-room path for more than two full LFO periods.
        for (int b = 0; b < static_cast<int>(rate * 2.1 / N); ++b)
        {
            std::array<float, N> l{}, r{};
            l[b % N] = 0.25f;
            r[(b * 3) % N] = -0.125f;
            auto refL = l, refR = r;
            plate.process(l.data(), r.data(), ctx);
            reference.processScalar(refL.data(), refR.data());
            REQUIRE(l == refL);
            REQUIRE(r == refR);
        }
    }
}

TEST_CASE("fx.platereverb: a moving room sleeps on the exact quiet block", "[fx][platereverb]")
{
    // Anti-phase wakes the input gate but cancels at the mono tank input.
    // A second hit on the first eligible block must restart the count.
    for (int fs : {44100, 48000, 96000})
    {
        PlateReverb p;
        p.prepare(fs, N);
        auto ctx = fxtest::context(fs);
        const int quiet = (fs / 2 + N - 1) / N;
        const int last = quiet + quiet + 7;
        for (int block = 0; block <= last; ++block)
        {
            ctx.blockIndex = block;
            p.setParam(1, (block / 16) % 2 ? 1.0f : 0.0f);
            float l[N]{}, r[N]{};
            if (block == 0 || block == quiet)
            {
                l[N - 1] = 0.25f;
                r[N - 1] = -0.25f;
            }
            p.process(l, r, ctx);
            CAPTURE(fs, block);
            REQUIRE(p.asleep() == (block == last));
        }
    }
}

TEST_CASE("fx.platereverb: scalar blocks at line wraps preserve the next vector taps",
          "[fx][platereverb][simd][automation]")
{
    const base::os::ScopedDenormalsOff ftz;
    for (double rate : {8000., 44100., 96000.})
    {
        PlateReverb plate, reference;
        const auto ctx = fxtest::context(rate);
        for (auto* p : {&plate, &reference})
        {
            p->prepare(rate, N);
            p->setParam(1, 0.25f);
            p->reset();
        }
        for (int b = 0; b < 1024; ++b)
        {
            for (auto* p : {&plate, &reference})
            {
                if (b == 512)
                    p->setOption(fx::kClearState, 1);
                if (b % 128 == 0)
                {
                    p->setParam(0, b % 256 == 0 ? 0.0f : 1.0f);
                    p->setParam(1, b % 256 == 0 ? 0.25f : 1.0f);
                }
            }
            std::array<float, N> l{}, r{};
            for (int i = 0; i < N; ++i)
            {
                l[i] = static_cast<float>((i + b) % 53) * 0.01f;
                r[i] = static_cast<float>((i - b) % 71) * 0.01f;
            }
            auto refL = l, refR = r;
            if (b % 8 == 0)
                plate.processScalar(l.data(), r.data());
            else
                plate.process(l.data(), r.data(), ctx);
            reference.processScalar(refL.data(), refR.data());
            CAPTURE(rate, b);
            REQUIRE(std::memcmp(l.data(), refL.data(), sizeof(float) * N) == 0);
            REQUIRE(std::memcmp(r.data(), refR.data(), sizeof(float) * N) == 0);
        }
    }
}

TEST_CASE("fx.platereverb: a NaN from the effect before it is gone after the original loop's rest", "[fx][platereverb][simd]")
{
    // The tank holds a NaN until it is cleared, which the measured level must not put off.
    constexpr int kBad = 60, kBlocks = 1200;
    for (const int frame : {0, 13, N - 1})
    {
        CAPTURE(frame);
        auto vector = make(0, 0.5f, 0.5f, 0.3f, 0.8f), scalar = make(0, 0.5f, 0.5f, 0.3f, 0.8f);
        const auto ctx = fxtest::context(44100.0);
        int slept = -1, reference = -1;
        for (int b = 0; b < kBlocks; ++b)
        {
            float l[N], r[N], sl[N], sr[N];
            std::fill_n(l, N, b <= kBad ? 0.25f : 0.0f);
            if (b == kBad)
                l[frame] = std::numeric_limits<float>::quiet_NaN();
            for (auto* x : {r, sl, sr})
                std::copy_n(l, N, x);
            vector.process(l, r, ctx);
            scalar.processScalar(sl, sr);
            if (slept < 0 && b > kBad && vector.asleep())
                slept = b;
            if (reference < 0 && b > kBad && scalar.asleep())
                reference = b;
        }
        CHECK(reference > kBad);
        CHECK(slept == reference);
        std::vector<float> l, r; // and it is a reverb again
        impulse(vector, 44100.0, 0.5, l, r);
        CHECK(std::all_of(l.begin(), l.end(), [](float v) { return std::isfinite(v); }));
        CHECK(energy(l, r, 20 * N, l.size()) > 1e-4);
    }
}
