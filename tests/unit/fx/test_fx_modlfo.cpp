// RING MOD, TREMOLO and AUTO PAN (fx/effects/RingMod.*, LfoGain.*; ported from tristantinus's SP-16 APP) and
// their RATE law: the catalogue's Family::Tremolo and the engine's mirrored tables agree, the gain laws (tremolo
// depth, equal-power pan), AUTO PAN without NaN at DEPTH 100 for every shape, the ring carrier's pitch, SYNC rates,
// retrigger, and exact zero out for zero in.
#include "unit/fx/FxTestUtil.h"

#include "dsp/kernels/modlfo_kernels.h"
#include "fx/Knobs.h"
#include "fx/effects/LfoGain.h"
#include "fx/effects/RingMod.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace fx;
using Catch::Approx;

namespace
{
constexpr int N = base::kBlockFrames;

std::string text(fx::Family f, float v, bool sync)
{
    char b[32];
    fx::format(f, v, sync, b, sizeof b);
    return b;
}

// Runs `blocks` blocks of constant `level` (both channels); returns L and R interleaved by block.
template <typename E>
void runConst(E& e, int blocks, float level, std::vector<float>& l, std::vector<float>& r, double fs = 44100.0,
              double bpm = 120.0)
{
    const auto ctx = fxtest::context(fs, bpm);
    l.assign(static_cast<std::size_t>(blocks * N), 0.0f);
    r.assign(l.size(), 0.0f);
    for (int b = 0; b < blocks; ++b)
    {
        float bl[N], br[N];
        std::fill(bl, bl + N, level);
        std::fill(br, br + N, level);
        e.process(bl, br, ctx);
        std::copy(bl, bl + N, l.begin() + b * N);
        std::copy(br, br + N, r.begin() + b * N);
    }
}

bool allFinite(const std::vector<float>& v)
{
    return std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x); });
}
} // namespace

TEST_CASE("fx.modlfo: Family::Tremolo — grids, text and SYNC conversion; the engine's tables agree", "[fx][modlfo]")
{
    using fx::Family;
    CHECK(fx::freeGrid(Family::Tremolo) == fx::Grid{0, 101});
    CHECK(fx::syncGrid(Family::Tremolo) == fx::Grid{0, 8});
    CHECK(fx::hasSync(Family::Tremolo));
    CHECK(text(Family::Tremolo, 0.0f, false) == "0.05 Hz");
    CHECK(text(Family::Tremolo, 0.5f, false) == "1.00 Hz");
    CHECK(text(Family::Tremolo, 1.0f, false) == "20.0 Hz");
    CHECK(text(Family::Tremolo, 0.0f, true) == "32/1");
    CHECK(text(Family::Tremolo, 1.0f, true) == "1/4");
    // 1 Hz at 120 BPM is a cycle of 2 beats (index 4), and back to 1 Hz (step 50)
    const float s = fx::convertSync(0.5f, Family::Tremolo, true, 120.0);
    CHECK(fx::stepIndex(s, fx::syncGrid(Family::Tremolo)) == 4);
    CHECK(text(Family::Tremolo, s, true) == "2/1");
    CHECK(fx::convertSync(s, Family::Tremolo, false, 120.0) == 0.5f);
    // every free step: the engine's Hz prints as the catalogue's text; every sync step: the same beats
    const auto free = fx::freeGrid(Family::Tremolo), sync = fx::syncGrid(Family::Tremolo);
    for (int i = free.lo; i < free.hi; ++i)
    {
        const float v = fx::valueOfStep(i, free);
        const double hz = static_cast<double>(dsp::modlfo::freeHz(v));
        char b[32];
        std::snprintf(b, sizeof b, hz < 10.0 ? "%.2f Hz" : "%.1f Hz", hz);
        INFO("step " << i);
        CHECK(text(Family::Tremolo, v, false) == b);
    }
    for (int i = sync.lo; i < sync.hi; ++i)
    {
        const float v = fx::valueOfStep(i, sync);
        INFO("division " << i);
        CHECK(dsp::modlfo::syncHz(v, 120.0f) ==
              Approx(2.0 / static_cast<double>(fx::syncBeats(Family::Tremolo, i))).epsilon(1e-6));
    }
}

TEST_CASE("fx.modlfo: the LFO wave stays within ±1 (the sine polynomial overshoots at its peak)", "[fx][modlfo]")
{
    CHECK(dsp::modlfo::sinCycle(0.25f) > 1.0f); // why wave() clamps: 1 − DEPTH·w would dip below 0
    CHECK(dsp::modlfo::wave(0.25f, 0.0f) == 1.0f);
    CHECK(dsp::modlfo::wave(0.75f, 0.0f) == -1.0f);
    for (int i = 0; i <= 4096; ++i)
    {
        const float p = static_cast<float>(i) / 4096.0f;
        CHECK(std::fabs(dsp::modlfo::sinCycle(p) -
                        static_cast<float>(std::sin(6.283185307179586 * static_cast<double>(p)))) < 2e-4f);
    }
}

TEST_CASE("fx.modlfo: TREMOLO — DEPTH 0 is unity, DEPTH 100 square gates to silence, PHASE 100 in opposition",
          "[fx][modlfo]")
{
    Tremolo t;
    t.prepare(44100.0, N);
    std::vector<float> l, r;
    t.setParam(1, 0.0f); // DEPTH 0
    t.reset();
    runConst(t, 200, 0.5f, l, r);
    CHECK(std::all_of(l.begin(), l.end(), [](float x) { return x == 0.5f; }));

    t.setParam(0, 0.5f); // 1 Hz
    t.setParam(1, 1.0f); // DEPTH 100
    t.setParam(2, 1.0f); // square
    t.setParam(3, 1.0f); // PHASE 100: R half a cycle behind
    t.reset();
    runConst(t, 1400, 1.0f, l, r);                        // ~2 s
    CHECK(*std::min_element(l.begin(), l.end()) < 1e-6f); // gated off (the square's float rounding aside)
    CHECK(*std::max_element(l.begin(), l.end()) == Approx(1.0f));
    for (std::size_t i = dsp::modlfo::kCtl; i < l.size(); ++i) // after the first glide from the unity it starts at
        CHECK(l[i] + r[i] == Approx(1.0f).margin(1e-5));       // complementary gates (ramps included)
    CHECK(t.lfoHz() == Approx(1.0f).epsilon(1e-5));
}

TEST_CASE("fx.modlfo: AUTO PAN — equal power, no NaN at DEPTH 100 for any shape and rate", "[fx][modlfo]")
{
    for (float shape : {0.0f, 0.37f, 1.0f})
        for (float rate : {0.0f, 0.5f, 0.8967f, 1.0f})
        {
            INFO("shape " << shape << " rate " << rate);
            AutoPan p;
            p.prepare(44100.0, N);
            p.setParam(0, rate);
            p.setParam(1, 1.0f);
            p.setParam(2, shape);
            p.reset();
            std::vector<float> l, r;
            runConst(p, 2000, 1.0f, l, r);
            REQUIRE(allFinite(l));
            REQUIRE(allFinite(r));
            // at each sub-block end the gains sit on their targets: (√2·gL)² + (√2·gR)² = 2
            for (std::size_t i = dsp::modlfo::kCtl - 1; i < l.size(); i += dsp::modlfo::kCtl)
                CHECK(l[i] * l[i] + r[i] * r[i] == Approx(2.0f).margin(2e-3));
        }
    // at the centre (DEPTH 0) both sides are unity
    AutoPan c;
    c.prepare(48000.0, N);
    c.setParam(1, 0.0f);
    c.reset();
    std::vector<float> l, r;
    runConst(c, 50, 0.25f, l, r, 48000.0);
    CHECK(l.back() == Approx(0.25f).epsilon(1e-6));
    CHECK(r.back() == Approx(0.25f).epsilon(1e-6));
}

TEST_CASE("fx.modlfo: RING MOD — the carrier's pitch, the first sample heard, zero in gives zero out", "[fx][modlfo]")
{
    RingMod m;
    m.prepare(44100.0, N);
    m.setParam(0, 0.5f); // 20·250^0.5 = 316.2 Hz
    m.setParam(1, 0.0f); // no wobble
    m.reset();
    std::vector<float> l, r;
    runConst(m, 689, 1.0f, l, r); // 1 s: the wet output is the carrier itself
    CHECK(l[0] > 0.999f);         // cosine start: a hit on the first sample is heard
    int crossings = 0;
    for (std::size_t i = 1; i < l.size(); ++i)
        crossings += (l[i - 1] < 0.0f) != (l[i] < 0.0f) ? 1 : 0;
    CHECK(crossings / 2.0 == Approx(316.2).margin(2.0));
    CHECK(m.carrierHz() == Approx(316.23f).epsilon(1e-3));
    runConst(m, 20, 0.0f, l, r);
    CHECK(std::all_of(l.begin(), l.end(), [](float x) { return x == 0.0f; }));
    // DEPTH 100 wobbles the carrier ±2 octaves and stays finite at the extremes
    m.setParam(0, 1.0f);
    m.setParam(1, 1.0f);
    m.setParam(2, 1.0f);
    runConst(m, 400, 1.0f, l, r, 44100.0);
    CHECK(allFinite(l));

    // DEPTH 0 fast path keeps advancing LFO phase so raising DEPTH later starts at the same LFO position.
    RingMod a, b;
    a.prepare(44100.0, N);
    b.prepare(44100.0, N);
    for (auto* p : {&a, &b})
    {
        p->setParam(0, 0.5f);
        p->setParam(2, 0.7f);
        p->reset();
    }
    a.setParam(1, 0.0f);
    b.setParam(1, 1e-7f); // tiny non-zero wobble so b runs the exp2 branch
    std::vector<float> al, ar, bl, br;
    runConst(a, 50, 1.0f, al, ar);
    runConst(b, 50, 1.0f, bl, br);
    a.setParam(1, 0.8f);
    b.setParam(1, 0.8f);
    runConst(a, 50, 1.0f, al, ar);
    runConst(b, 50, 1.0f, bl, br);
    CHECK(al.back() == Approx(bl.back()).margin(1e-3f));
}

TEST_CASE("fx.modlfo: SYNC follows the tempo; retrigger restarts the LFO; zero in gives zero out", "[fx][modlfo]")
{
    Tremolo t;
    t.prepare(44100.0, N);
    t.setOption(LfoGain::kOptSync, 1);
    t.setParam(0, fx::valueOfStep(5, {0, 8})); // a cycle of 1 beat
    t.reset();
    std::vector<float> l, r;
    runConst(t, 2, 1.0f, l, r, 44100.0, 120.0);
    CHECK(t.lfoHz() == Approx(2.0f));
    runConst(t, 2, 1.0f, l, r, 44100.0, 90.0);
    CHECK(t.lfoHz() == Approx(1.5f));
    runConst(t, 7, 1.0f, l, r, 44100.0, 90.0);
    CHECK(t.phase() > 0.0f);
    t.retrigger();
    runConst(t, 1, 1.0f, l, r, 44100.0, 90.0); // restarted at 0, then one block (two sub-blocks) on
    CHECK(t.phase() == Approx(1.5 * 64.0 / 44100.0).epsilon(1e-4));
    runConst(t, 10, 0.0f, l, r);
    CHECK(std::all_of(l.begin(), l.end(), [](float x) { return x == 0.0f; }));
    CHECK(std::all_of(r.begin(), r.end(), [](float x) { return x == 0.0f; }));
}

TEST_CASE("fx.modlfo: RING MOD interpolates through both carrier peaks independently", "[fx][modlfo]")
{
    // At 5 kHz and 40 kHz each step spans one eighth of a cycle. A second
    // instance running in between calls must have no effect on the phase.
    constexpr double rate = 40000.0;
    RingMod fast, slow;
    for (auto* m : {&fast, &slow})
        m->prepare(rate, N);
    fast.setParam(0, 1.0f);
    slow.setParam(0, 0.0f);
    std::vector<float> l, r;
    runConst(slow, 1, 0.4f, l, r, rate);
    runConst(fast, 2, 1.0f, l, r, rate);
    for (std::size_t i = 0; i < l.size(); ++i)
    {
        CHECK(l[i] == Approx(std::cos(0.7853981633974483 * static_cast<double>(i))).margin(1e-6));
        CHECK(r[i] == l[i]);
    }
}
