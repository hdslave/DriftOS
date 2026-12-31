// AHR amp envelope behaviour (spec 02-features/amp-envelope.md ENV-002…011, tracks.md TRK-010/011): timing, shapes
// against their closed forms, retrigger from silence as on stock, GATE release, velocity, sync, bypass, kill, locks,
// Thru, sample-accurate frames, SoA bank = single envelopes, real-time safety.
#include "AmpEnvHarness.h"

#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"
#include "engine/mod/AmpEnvelopeBank.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <random>

using namespace ampenv_test;
using engine::mod::AmpEnvelope;
using engine::mod::AmpEnvParams;
using engine::mod::AmpEnvStage;
using engine::notes::NoteKind;
using engine::notes::NoteSource;

namespace
{
AmpEnvelope make(const AmpEnvParams& p, double bpm = 120.0)
{
    AmpEnvelope e;
    e.prepare(kRate);
    e.setParams(p, bpm);
    return e;
}

// First frame at which the gain equals `v` (exactly), or -1.
std::int64_t firstAt(const std::vector<float>& g, float v)
{
    const auto it = std::find(g.begin(), g.end(), v);
    return it == g.end() ? -1 : static_cast<std::int64_t>(it - g.begin());
}

double maxStep(const std::vector<float>& g, std::size_t from, std::size_t to)
{
    double m = 0;
    for (std::size_t i = from + 1; i < to && i < g.size(); ++i)
        m = std::max(m, std::fabs(static_cast<double>(g[i]) - static_cast<double>(g[i - 1])));
    return m;
}
} // namespace

TEST_CASE("ampenv: stock-format Attack, Hold and Release round half samples to even", "[ampenv]")
{
    engine::mod::AmpEnvTables tables;
    tables.prepare(kRate);
    auto verify = [&](std::uint8_t index, int frames)
    {
        CHECK(tables.hold(index, false, true) == frames);
        CHECK(tables.release(index, false, true) == frames);
    };
    verify(18, 4961);
    verify(20, 5512); // 5512.5 rounds down to the even integer
    verify(25, 8269);
    verify(45, 27562);
    verify(53, 36382);
    verify(93, 90956);
    verify(119, 275625);
    verify(126, 352800);
    CHECK(tables.attack(20, false, true) == 5512);
    CHECK(tables.attack(60, false, true) == 44100);
    CHECK(tables.attack(105, false, true) == 143325);
    CHECK(tables.attack(119, false, true) == 264600);
    CHECK(tables.hold(128, false, true) == engine::mod::AmpEnvTables::kInfinite);
    CHECK(tables.release(128, false, true) == engine::mod::AmpEnvTables::kInfinite);
    tables.setTempo(60.0);
    CHECK(tables.hold(25, true, true) == framesOf(0.375));
    CHECK(tables.release(25, true, true) == framesOf(0.375));
    CHECK(tables.hold(25, false) == framesOf(0.006129));
    CHECK(tables.release(25, false) == framesOf(0.007028));

    auto params = envParams(0, 25, 45);
    params.stockTiming = true;
    auto env = make(params);
    env.trigger(hit(0), false);
    std::vector<float> gain;
    constexpr std::size_t holdFrames = 8269, releaseFrames = 27562, end = holdFrames + releaseFrames;
    render(env, gain, static_cast<int>(end / kBlock) + 2);
    CHECK(gain[holdFrames - 1] == 1.0f);
    CHECK(gain[holdFrames + releaseFrames / 2 - 1] == 0.5f);
    CHECK(gain[end - 2] == 1.0f / releaseFrames);
    CHECK(gain[end - 1] == 0.0f);
    CHECK(firstAt(gain, 0.0f) == end - 1);
}

TEST_CASE("ampenv: velocity gain follows stock with Drive at zero", "[ampenv]")
{
    for (const auto& [index, measured] : {std::pair{0, 0.0f}, std::pair{1, 0.003165f}, std::pair{8, 0.010163f},
                                         std::pair{14, 0.028163f}, std::pair{19, 0.058161f},
                                         std::pair{50, 0.32849f}, std::pair{100, 0.76456f}, std::pair{127, 1.0f}})
    {
        auto params = envParams(0, 128, 0);
        params.velocitySensitive = false;
        params.velocity = static_cast<std::uint8_t>(index);
        auto env = make(params);
        env.trigger(hit(0), false);
        std::vector<float> g;
        render(env, g, 1);
        CHECK(g.back() == Catch::Approx(measured).margin(0.00035));
    }
}

TEST_CASE("ampenv: the SP16 profile uses the stock cubic curves and timing", "[ampenv][stock-playback]")
{
    const auto params = envParams(20, 128, 20, true, true);
    engine::mod::AmpEnvelopeLanes<1> env;
    env.prepare(kRate);
    env.setParams(0, params, 120.0);
    env.setStockPlayback(true);
    const auto gainAfter = [&](int frames) {
        alignas(16) float gain[kBlock] {};
        for (int at = 0; at < frames; at += kBlock)
            env.renderGain(0, gain);
        return gain[(frames - 1) % kBlock];
    };
    env.trigger(hit(0), true);
    CHECK(gainAfter(2756) == Catch::Approx(0.875f));
    CHECK(gainAfter(4096) == 1.0f);
    env.release(0, 0);
    CHECK(gainAfter(2756) == Catch::Approx(0.125f));
}

TEST_CASE("ampenv.timing: attack 0 / 64 / 127 reach the peak at 0, 132.1 ms and 32 s (± 1 sample)", "[ampenv]")
{
    const float peak = model::ampenv::velocityGain(127);
    for (auto [index, seconds] : {std::pair{0, 0.0}, std::pair{64, 0.1321}, std::pair{127, 32.0}})
    {
        INFO("attack index " << index);
        auto env = make(envParams(index, 128, 0));
        env.trigger(hit(0), false);
        std::vector<float> g;
        render(env, g, static_cast<int>(framesOf(seconds) / kBlock) + 2);
        const auto at = firstAt(g, peak); // frame whose gain is the peak = attack length − 1 (frame 0 = 1st step)
        const auto expected =
            std::max<std::int64_t>(framesOf(model::ampenv::envSecondsExact(
                                       model::ampenv::EnvStage::Attack, static_cast<std::uint8_t>(index), false, 120)) -
                                       1,
                                   0);
        CHECK(std::llabs(at - expected) <= 1);
        CHECK(std::fabs(static_cast<double>(at + 1) / kRate - seconds) <= 0.00006 + 1.0 / kRate);
        if (index > 0)
            CHECK(g[static_cast<std::size_t>(at) - 1] < peak);
    }
}

TEST_CASE("ampenv.infinity: HOLD = INF and RELEASE = INF never finish", "[ampenv]")
{
    auto env = make(envParams(10, 128, 128)); // one shot, hold INF
    env.trigger(hit(0), false);
    std::vector<float> g;
    render(env, g, static_cast<int>(10.0 * kRate / kBlock));
    CHECK_FALSE(env.finished());
    CHECK(env.stage() == AmpEnvStage::Hold);
    CHECK(g.back() == model::ampenv::velocityGain(127));

    auto gate = make(envParams(0, 128, 128));
    gate.trigger(hit(0), true);
    gate.release(5);
    g.clear();
    render(gate, g, static_cast<int>(5.0 * kRate / kBlock));
    CHECK_FALSE(gate.finished());
    CHECK(gate.stage() == AmpEnvStage::Release);
    CHECK(g.back() == model::ampenv::velocityGain(127)); // an infinite release stays at the level reached

    // hold finite, release INF: same, after the hold
    auto r = make(envParams(0, 40, 128));
    r.trigger(hit(0), false);
    g.clear();
    render(r, g, 400);
    CHECK_FALSE(r.finished());
    CHECK(r.stage() == AmpEnvStage::Release);
}

TEST_CASE("ampenv.shape: LINEAR and CURVE match their closed forms within 1e-5", "[ampenv]")
{
    const double P = static_cast<double>(model::ampenv::velocityGain(127));
    const int ai = 80, hi = 110, ri = 70;
    using model::ampenv::EnvStage;
    const auto Na = framesOf(model::ampenv::envSecondsExact(EnvStage::Attack, ai, false, 120));
    const auto Nh = framesOf(model::ampenv::envSecondsExact(EnvStage::Hold, hi, false, 120));
    const auto Nr = framesOf(model::ampenv::envSecondsExact(EnvStage::Release, ri, false, 120));
    REQUIRE(Na < Nh);
    for (int curve = 0; curve < 4; ++curve)
    {
        const bool ca = curve & 1, cr = curve & 2;
        INFO("attack curve " << ca << ", release curve " << cr);
        auto env = make(envParams(ai, hi, ri, ca, cr));
        env.trigger(hit(0), false);
        std::vector<float> g;
        render(env, g, static_cast<int>((Nh + Nr) / kBlock) + 3);
        double worst = 0;
        for (std::int64_t k = 0; k < static_cast<std::int64_t>(g.size()); ++k)
        {
            double ref;
            if (k < Na - 1)
            {
                const double x = static_cast<double>(k + 1) / static_cast<double>(Na);
                ref = ca ? P - P * (1 - x) * (1 - x) * (1 - x) : P * x;
            }
            else if (k < Nh)
                ref = P;
            else if (k < Nh + Nr - 1)
            {
                const double rest = 1.0 - static_cast<double>(k - Nh + 1) / static_cast<double>(Nr);
                ref = cr ? P * rest * rest * rest : P * rest;
            }
            else
                ref = 0.0;
            worst = std::max(worst, std::fabs(static_cast<double>(g[static_cast<std::size_t>(k)]) - ref));
        }
        CHECK(worst <= 1e-5);
        CHECK(env.finished());
        CHECK(g.back() == 0.0f);
    }
}

TEST_CASE("ampenv.shape: a 32 s CURVE attack keeps its closed form (no drift)", "[ampenv]")
{
    const double P = static_cast<double>(model::ampenv::velocityGain(100));
    auto p = envParams(127, 128, 0, true);
    p.velocity = 100;
    auto env = make(p);
    env.trigger(hit(0), false);
    std::vector<float> g;
    render(env, g, static_cast<int>(32.0 * kRate / kBlock) + 2);
    const auto Na = framesOf(32.0);
    double worst = 0;
    bool rises = true;
    for (std::int64_t k = 0; k < Na - 1; ++k)
    {
        const double rest = 1.0 - static_cast<double>(k + 1) / static_cast<double>(Na);
        worst = std::max(worst, std::fabs(static_cast<double>(g[static_cast<std::size_t>(k)]) - P * (1 - rest * rest * rest)));
        rises = rises && g[static_cast<std::size_t>(k)] <= g[static_cast<std::size_t>(k + 1)];
    }
    CHECK(worst <= 1e-5);
    CHECK(rises);
    CHECK(g[static_cast<std::size_t>(Na - 1)] == static_cast<float>(P));
}

TEST_CASE("ampenv.shape: a 20 s CURVE release keeps its closed form and is silent only at its end", "[ampenv]")
{
    const double P = static_cast<double>(model::ampenv::velocityGain(100));
    auto p = envParams(0, 0, 127, false, true);
    p.velocity = 100;
    auto env = make(p);
    env.trigger(hit(0), false);
    std::vector<float> g;
    render(env, g, static_cast<int>(20.0 * kRate / kBlock) + 2);
    const auto Nr = framesOf(20.0);
    double worst = 0;
    bool falls = true;
    for (std::int64_t k = 0; k < Nr - 1; ++k)
    {
        const double rest = 1.0 - static_cast<double>(k + 1) / static_cast<double>(Nr);
        const float gain = g[static_cast<std::size_t>(k)];
        worst = std::max(worst, std::fabs(static_cast<double>(gain) - P * rest * rest * rest));
        falls = falls && gain > 0.0f && gain >= g[static_cast<std::size_t>(k + 1)];
    }
    CHECK(worst <= 1e-5);
    CHECK(falls);
    CHECK(g[static_cast<std::size_t>(Nr - 1)] == 0.0f);
    CHECK(env.finished());
}

TEST_CASE("ampenv.retrigger: every hit fades in from silence, as the first one does (ENV-007, stock)", "[ampenv]")
{
    // Stock 1.60, measured with a steady tone and ATTACK 0.143 at 120 BPM: a FULL step, a pad and a repeat each climb
    // −28.5, −22.7, −18.0, −12.3, −6.7 dB (2, 6, 12, 25, 50 ms), over a held note or a release, with RETRIGGER on or off.
    const bool sp16 = GENERATE(false, true); // Sound Mode SP16
    const int attack = sp16 ? 14 : 50;       // under 100 ms in either timing
    for (const bool curve : {false, true})
        for (const bool retrigger : {false, true})
            for (const bool releasing : {false, true})
                for (const auto source : {NoteSource::Sequencer, NoteSource::Pad, NoteSource::Midi, NoteSource::Repeat,
                                          NoteSource::Retrigger})
                {
                    INFO("SP16 " << sp16 << ", curve " << curve << ", retrigger " << retrigger << ", releasing "
                                 << releasing << ", source " << static_cast<int>(source));
                    auto p = envParams(attack, releasing ? 0 : 128, 100, curve, curve);
                    p.retrigger = retrigger;
                    p.decay = 40; // the note's own decay starts again too
                    p.sustain = 90;
                    auto first = make(p);
                    first.setStockPlayback(sp16);
                    first.trigger(hit(17, 100, NoteKind::On, NoteSource::Sequencer), false);
                    std::vector<float> want;
                    render(first, want, 200);
                    REQUIRE(want[17] > 0.0f);
                    REQUIRE(want[17] < 0.01f);

                    auto env = make(p);
                    env.setStockPlayback(sp16);
                    env.trigger(hit(0), false);
                    std::vector<float> g;
                    render(env, g, 130); // 188 ms, past its attack: held, or in its release
                    REQUIRE(env.stage() == (releasing ? AmpEnvStage::Release : AmpEnvStage::Hold));
                    REQUIRE(env.currentGain() > 0.1f);
                    env.trigger(hit(17, 100, NoteKind::On, source), false);
                    g.clear();
                    render(env, g, 200);
                    CHECK(g[16] > 0.1f); // the old note up to the hit (its tail takes this gain)
                    CHECK(std::equal(g.begin() + 17, g.end(), want.begin() + 17));
                }
    // Without an ATTACK a hit is at its own peak at once, louder or quieter than the note before it.
    auto env = make(envParams(0, 128, 128));
    std::vector<float> g;
    auto p = envParams(0, 128, 128);
    p.velocitySensitive = true;
    env.setParams(p, 120.0);
    for (const int velocity : {64, 127, 32})
    {
        env.trigger(hit(5, velocity), false);
        g.clear();
        render(env, g, 1);
        const float peak = model::ampenv::velocityGain(127) *
                           (static_cast<float>(velocity) * static_cast<float>(velocity) * (1.0f / (127.0f * 127.0f)));
        CHECK(g[5] == Catch::Approx(peak));
        CHECK(g[63] == Catch::Approx(peak));
    }
}

TEST_CASE("ampenv.retrigger: HALF closes the sample and fades in from silence (ENV-007, stock)",
          "[ampenv]")
{
    const int close = engine::mod::AmpEnvTables {}.halfCloseFrames();
    CHECK(close == 44); // 1 ms
    const float peak = model::ampenv::velocityGain(127);
    const bool sp16 = GENERATE(false, true);
    const int attack = sp16 ? 14 : 50; // under 100 ms in either timing
    for (const bool curve : {false, true})
        for (const int hold : {128, 80, 0})
        {
            INFO("SP16 " << sp16 << ", curve " << curve << ", hold " << hold);
            auto p = envParams(attack, hold, 100, curve, curve);
            p.retrigger = true;
            p.decay = 40;
            p.sustain = 90;
            auto first = make(p);
            first.setStockPlayback(sp16);
            first.trigger(hit(0), false);
            std::vector<float> want;
            render(first, want, 400);

            auto env = make(p);
            env.setStockPlayback(sp16);
            env.trigger(hit(0), false);
            std::vector<float> g;
            render(env, g, 80); // 116 ms: past the attack
            env.trigger(hit(0, 127, NoteKind::Half), false);
            render(env, g, 400);
            const std::size_t at = 80 * kBlock;
            const float level = g[at - 1];
            REQUIRE(level > 0.1f);
            CHECK(maxStep(g, at - 1, at + static_cast<std::size_t>(close)) <=
                  static_cast<double>(level) / close + 1e-6); // no step on the way down …
            CHECK(g[at + static_cast<std::size_t>(close) - 1] == 0.0f);
            double differ = 0; // … then the whole envelope of a first hit, its HOLD and DECAY included
            for (std::size_t i = at + static_cast<std::size_t>(close); i < g.size(); ++i)
                differ = std::max(differ, std::fabs(static_cast<double>(g[i]) -
                                                    static_cast<double>(want[i - at - static_cast<std::size_t>(close)])));
            CHECK(differ <= 1e-6); // (other block edges: the last bit of a ramp may differ)
        }

    // A GATE release inside the close lets go from there, and a new hit replaces it.
    auto p = envParams(50, 128, 100);
    p.retrigger = true;
    for (const bool released : {true, false})
    {
        auto env = make(p);
        env.trigger(hit(0), true);
        std::vector<float> g;
        render(env, g, 60);
        env.trigger(hit(0, 127, NoteKind::Half), true);
        if (released)
            env.release(20);
        else
            env.trigger(hit(20), true);
        g.clear();
        render(env, g, 1);
        CHECK(env.stage() == (released ? AmpEnvStage::Release : AmpEnvStage::Attack));
        CHECK(g[19] > 0.4f * peak);
        CHECK(g[20] > (released ? 0.4f * peak : 0.0f));
        CHECK((g[20] < 0.01f * peak) == ! released);
        render(env, g, 60);
        CHECK((env.stage() == AmpEnvStage::Hold) == ! released);
    }

    for (const bool retrigger : {false, true})
    {
        INFO("retrigger " << retrigger);
        // Without an ATTACK a HALF brings a releasing note back to its peak, without a step.
        auto q = envParams(0, 30, 90);
        q.retrigger = retrigger;
        auto env = make(q);
        env.trigger(hit(0), false);
        std::vector<float> g;
        render(env, g, 100); // well into the release
        REQUIRE(env.stage() == AmpEnvStage::Release);
        const auto from = g.size() - 1;
        env.trigger(hit(0, 127, NoteKind::Half), false);
        render(env, g, 1);
        CHECK((env.stage() == AmpEnvStage::Hold) == retrigger);
        CHECK((g.back() == peak) == retrigger);
        CHECK(*std::min_element(g.begin() + static_cast<std::ptrdiff_t>(from), g.end()) >= 0.9f * g[from]);
        CHECK(maxStep(g, from, g.size()) <= static_cast<double>(peak) / 32 + 1e-6);
        // So does each of its repeats, with an ATTACK too: they climb from the level they find.
        q.attack = 50;
        env.setParams(q, 120.0);
        render(env, g, 100);
        REQUIRE(env.stage() == AmpEnvStage::Release);
        const float level = env.currentGain();
        env.trigger(hit(0, 127, NoteKind::Half, NoteSource::Retrigger), false);
        g.clear();
        render(env, g, 20);
        CHECK((env.stage() == AmpEnvStage::Attack) == retrigger);
        CHECK((g.front() > level) == retrigger);
        CHECK((*std::min_element(g.begin(), g.end()) > level) == retrigger);
    }

    // HALF on an idle track starts nothing (SEQ-011, our choice); LockOnly never triggers
    auto idle = make(p);
    idle.trigger(hit(0, 127, NoteKind::Half), false);
    idle.trigger(hit(5, 127, NoteKind::LockOnly), false);
    std::vector<float> g;
    render(idle, g, 1);
    CHECK(idle.finished());
    CHECK(*std::max_element(g.begin(), g.end()) == 0.0f);
}

TEST_CASE("ampenv.retrigger: a live loop's pass goes on from its level; BYPASS stays at full level", "[ampenv]")
{
    auto p = envParams(90, 128, 100);
    auto env = make(p);
    env.trigger(hit(0), false);
    std::vector<float> g;
    while (env.currentGain() < 0.5f)
        render(env, g, 1);
    auto pass = hit(17, 127, NoteKind::On, NoteSource::Sequencer);
    pass.loopRestart = true; // the same take again: no new fade
    env.trigger(pass, false);
    render(env, g, 400);
    CHECK(*std::min_element(g.end() - 400 * kBlock, g.end()) >= 0.499f);
    CHECK(maxStep(g, 0, g.size()) <= 1.0 / 1000);
    env.setStockPlayback(true); // the SP16 profile's passes are hits: each fades in
    env.trigger(pass, false);
    g.clear();
    render(env, g, 1);
    CHECK(g[16] > 0.4f);
    CHECK(g[17] < 0.01f);

    // Stock's BYPASS (measured): the first hit fades in over 2 ms, every later hit, HALF and repeat is at full level.
    p.bypass = p.retrigger = true;
    for (const bool sp16 : {false, true})
    {
        INFO("SP16 " << sp16);
        auto open = make(p);
        open.setStockPlayback(sp16);
        open.trigger(hit(0), false);
        g.clear();
        render(open, g, 4);
        CHECK(g.front() < 0.05f);
        REQUIRE(open.currentGain() == 1.0f);
        g.clear();
        open.trigger(hit(9), false);
        render(open, g, 4);
        open.trigger(hit(9, 127, NoteKind::On, NoteSource::Retrigger), false);
        render(open, g, 4);
        open.trigger(hit(9, 127, NoteKind::Half), false);
        render(open, g, 4);
        CHECK(std::all_of(g.begin(), g.end(), [](float v) { return v == 1.0f; }));
    }
}

TEST_CASE("ampenv.gate: a GATE release at frame 20 enters the release at frame 20 (ENV-008)", "[ampenv]")
{
    auto env = make(envParams(0, 128, 60));
    env.trigger(hit(0), true);
    std::vector<float> g;
    render(env, g, 3);
    env.release(20);
    render(env, g, 1);
    const float peak = model::ampenv::velocityGain(127);
    const std::size_t base = 3 * kBlock;
    CHECK(g[base + 19] == peak);
    CHECK(g[base + 20] < peak);
    CHECK(g[base + 20] > peak * 0.99f);
    CHECK(env.stage() == AmpEnvStage::Release);
    // GATE with finite hold: A → H → R while held (enumerations.md), release then does nothing more
    auto held = make(envParams(0, 20, 10));
    held.trigger(hit(0), true);
    g.clear();
    render(held, g, 200);
    CHECK(held.finished());
    // One Shot ignores the pad release
    auto one = make(envParams(0, 128, 60));
    one.trigger(hit(0), false);
    one.release(10);
    g.clear();
    render(one, g, 4);
    CHECK(one.stage() == AmpEnvStage::Hold);
    // RELEASE 0 still fades over 32 frames (no click, our choice)
    auto zero = make(envParams(0, 128, 0));
    zero.trigger(hit(0), true);
    zero.release(0);
    g.clear();
    render(zero, g, 2);
    CHECK(g[30] > 0.0f);
    CHECK(g[31] == 0.0f);
    CHECK(maxStep(g, 0, 64) <= static_cast<double>(model::ampenv::velocityGain(127)) / 32 + 1e-6);
    CHECK(zero.finished());
}

TEST_CASE("ampenv.hold: HOLD shorter than ATTACK lets the attack reach the peak, then releases (ENV-002, stock)",
          "[ampenv]")
{
    using model::ampenv::EnvStage;
    const float peak = model::ampenv::velocityGain(127);
    for (const int hold : {30, 0})
    {
        INFO("hold " << hold);
        auto env = make(envParams(60, hold, 50)); // attack 93 ms, hold 8.8 ms / 0, release 49 ms
        env.trigger(hit(0), false);
        std::vector<float> g;
        render(env, g, 300);
        const auto Na = framesOf(model::ampenv::envSecondsExact(EnvStage::Attack, 60, false, 120));
        const auto Nh = framesOf(model::ampenv::envSecondsExact(EnvStage::Hold, static_cast<std::uint8_t>(hold), false,
                                                                120));
        REQUIRE(Nh < Na);
        REQUIRE(static_cast<std::size_t>(Na) + 1 < g.size());
        CHECK(firstAt(g, peak) == Na - 1); // the attack runs its full length …
        CHECK(g[static_cast<std::size_t>(Nh)] < peak);
        CHECK(g[static_cast<std::size_t>(Na)] < peak); // … and the release follows at once, from the peak
        CHECK(g[static_cast<std::size_t>(Na)] > peak * 0.99f);
        CHECK(env.finished());
    }
    // Stock-format timing: ATTACK 30 (250 ms) with HOLD 20 (125 ms) releases at 250 ms, as stock 1.60 plays it.
    auto p = envParams(30, 20, 0);
    p.stockTiming = true;
    auto stock = make(p);
    stock.trigger(hit(0), false);
    std::vector<float> g;
    render(stock, g, 200);
    const auto Na = framesOf(0.250);
    CHECK(firstAt(g, peak) == Na - 1);
    CHECK(g[static_cast<std::size_t>(Na)] > 0.0f);
    CHECK(firstAt(g, 0.0f) == Na + engine::mod::AmpEnvTables::kDeclickFrames - 1);
}

TEST_CASE("ampenv.hold: HOLD 0 notes in a row each return to the peak, then release (stock)", "[ampenv]")
{
    const float peak = model::ampenv::velocityGain(127);
    for (const bool stock : {false, true})
        for (const int attack : {0, 10})
        {
            INFO("stock timing " << stock << ", attack " << attack);
            auto p = envParams(attack, 0, stock ? 60 : 80); // RELEASE 1 s stock, 0.5 s ours
            p.stockTiming = stock;
            auto env = make(p);
            std::vector<float> g;
            std::vector<float> alone;
            constexpr int kStepBlocks = 86; // about 125 ms: a 16th at 120 BPM, inside the release's tail
            for (int note = 0; note < 4; ++note)
            {
                env.trigger(hit(0, 127, NoteKind::On, NoteSource::Sequencer, 0, nullptr, note + 1), false);
                const auto from = g.size();
                render(env, g, kStepBlocks);
                INFO("note " << note + 1);
                // (ATTACK 0 from silence lands on the peak between frames: the first frame is the release's first step)
                CHECK(*std::max_element(g.begin() + static_cast<std::ptrdiff_t>(from), g.end()) ==
                      Catch::Approx(peak).epsilon(1e-4));
                CHECK(env.stage() == AmpEnvStage::Release);
                CHECK(env.currentGain() > 0.0f); // still sounding when the next one comes
                if (note == 0)
                    alone = g;
                CHECK(std::equal(alone.begin(), alone.end(), g.begin() + static_cast<std::ptrdiff_t>(from)));
            }
        }
}

TEST_CASE("ampenv.velocity: VELOCITY is the ceiling, scaled by (vel/127)² when sensitive (ENV-005, PLY-041)",
          "[ampenv]")
{
    auto p = envParams(0, 128, 0);
    p.velocitySensitive = true;
    auto env = make(p);
    env.trigger(hit(0, 64), false);
    std::vector<float> g;
    render(env, g, 1);
    CHECK(g[10] ==
          Catch::Approx(static_cast<double>(model::ampenv::velocityGain(127)) * (64.0 / 127) * (64.0 / 127)).epsilon(1e-6));
    p.velocitySensitive = false;
    p.velocity = 90;
    auto fixed = make(p);
    fixed.trigger(hit(0, 64), false);
    g.clear();
    render(fixed, g, 1);
    CHECK(g[10] == model::ampenv::velocityGain(90));
}

TEST_CASE("ampenv.sync: SYNC lengths follow the tempo given to setParams (ENV-003)", "[ampenv]")
{
    auto p = envParams(72, 128, 0); // 1/4
    p.sync = true;
    for (double bpm : {120.0, 90.0})
    {
        INFO("bpm " << bpm);
        auto env = make(p, bpm);
        env.trigger(hit(0), false);
        std::vector<float> g;
        render(env, g, static_cast<int>(kRate / kBlock) + 2);
        CHECK(std::llabs(firstAt(g, 1.0f) + 1 - framesOf(60.0 / bpm)) <= 1);
    }
}

TEST_CASE("ampenv.bypass: gain 1 while the voice plays, 2 ms ramps at start and stop (ENV-009)", "[ampenv]")
{
    auto p = envParams(127, 128, 127);
    p.bypass = true;
    auto env = make(p);
    env.trigger(hit(0), true);
    std::vector<float> g;
    render(env, g, 3);
    const auto ramp = framesOf(0.002);
    CHECK(firstAt(g, 1.0f) == ramp - 1);
    CHECK(env.stage() == AmpEnvStage::Bypass);
    // unity is bit-transparent
    alignas(16) float l[kBlock], r[kBlock];
    for (int i = 0; i < kBlock; ++i)
        l[i] = r[i] = 0.1f * static_cast<float>(i) - 3.0f;
    env.process(l, r);
    for (int i = 0; i < kBlock; ++i)
        CHECK(l[i] == 0.1f * static_cast<float>(i) - 3.0f);
    env.release(0);
    g.clear();
    render(env, g, 3);
    CHECK(firstAt(g, 0.0f) == ramp - 1);
    CHECK(env.finished());
}

TEST_CASE("ampenv.bypass: a BYPASS flip applies to the sounding note with the 2 ms ramp (ENV-009, our choice)",
          "[ampenv]")
{
    using model::ampenv::EnvStage;
    const auto ramp = framesOf(0.002);
    auto p = envParams(0, 128, 0); // one shot, HOLD INF
    p.velocity = 80;
    const float peak = model::ampenv::velocityGain(80);
    REQUIRE(peak < 0.9f);
    auto env = make(p);
    env.trigger(hit(0), false);
    std::vector<float> g;
    render(env, g, 2);
    CHECK(g.back() == peak);
    p.bypass = true; // on: ramp to unity now, not at the next note
    env.setParams(p, 120.0);
    g.clear();
    render(env, g, 3);
    CHECK(g[0] > peak);
    CHECK(g[0] < 1.0f);
    CHECK(firstAt(g, 1.0f) == ramp - 1);
    CHECK(maxStep(g, 0, g.size()) <= (1.0 - static_cast<double>(peak)) / static_cast<double>(ramp) + 1e-6);
    CHECK(env.stage() == AmpEnvStage::Bypass);
    p.bypass = false; // off: back to the note's level (HOLD INF: the peak, held)
    env.setParams(p, 120.0);
    g.clear();
    render(env, g, 3);
    CHECK(firstAt(g, peak) == ramp - 1);
    CHECK(maxStep(g, 0, g.size()) <= (1.0 - static_cast<double>(peak)) / static_cast<double>(ramp) + 1e-6);
    CHECK(env.stage() == AmpEnvStage::Hold);
    CHECK(g.back() == peak);

    // A note started bypassed, BYPASS off within its HOLD: the peak for the rest of the hold, then the release
    auto q = envParams(0, 60, 40);
    q.velocity = 80;
    q.bypass = true;
    auto held = make(q);
    held.trigger(hit(0), false);
    g.clear();
    render(held, g, 4);
    CHECK(held.stage() == AmpEnvStage::Bypass);
    q.bypass = false;
    held.setParams(q, 120.0);
    const auto Nh = framesOf(model::ampenv::envSecondsExact(EnvStage::Hold, 60, false, 120));
    REQUIRE(Nh > 4 * kBlock + ramp);
    g.clear();
    render(held, g, static_cast<int>(Nh / kBlock) + 2);
    CHECK(firstAt(g, peak) == ramp - 1);
    CHECK(g[static_cast<std::size_t>(Nh - 4 * kBlock - 2)] == peak); // held until the note's own HOLD end …
    CHECK(g.back() < peak);                                          // … then released
    CHECK(held.stage() == AmpEnvStage::Release);

    // … and past its HOLD: the release at once, from the current level (no step)
    q.bypass = true;
    held.setParams(q, 120.0); // the releasing one shot is still playing: bypass ramps it up again
    g.clear();
    render(held, g, 2);
    CHECK(held.stage() == AmpEnvStage::Bypass);
    q.bypass = false;
    held.setParams(q, 120.0);
    g.clear();
    render(held, g, 1);
    CHECK(held.stage() == AmpEnvStage::Release);
    CHECK(g[0] < 1.0f);
    CHECK(g[0] > 0.99f);

    // A released GATE note keeps fading out
    auto gate = make(envParams(0, 128, 64));
    gate.trigger(hit(0), true);
    gate.release(0);
    g.clear();
    render(gate, g, 1);
    REQUIRE(gate.stage() == AmpEnvStage::Release);
    auto r = envParams(0, 128, 64);
    r.bypass = true;
    gate.setParams(r, 120.0);
    render(gate, g, 1);
    CHECK(gate.stage() == AmpEnvStage::Release);
    CHECK(g[kBlock] < g[kBlock - 1]);
}

TEST_CASE("ampenv.kill: 64-frame de-click to 0, then finished", "[ampenv]")
{
    auto env = make(envParams(0, 128, 128));
    env.trigger(hit(0), false);
    std::vector<float> g;
    render(env, g, 1);
    env.kill(8);
    render(env, g, 2);
    CHECK(g[64 + 7] == model::ampenv::velocityGain(127));
    CHECK(g[64 + 8 + 62] > 0.0f);
    CHECK(g[64 + 8 + 63] == 0.0f);
    CHECK(env.finished());
    // Stop events kill as well
    env.trigger(hit(0), false);
    env.trigger(hit(40, 0, NoteKind::Choke), false);
    g.clear();
    render(env, g, 3);
    CHECK(env.finished());
}

TEST_CASE("ampenv.locks: velocity/attack/hold/release locks apply at the trigger and revert at the next (ENV-010)",
          "[ampenv]")
{
    float values[35] = {};
    values[11] = 100; // use a different peak gain from the base (127)
    values[12] = 64;  // attack 132 ms
    values[13] = 128; // hold INF
    values[14] = 30;
    engine::notes::LockSet locks;
    locks.mask = (1ull << 11) | (1ull << 12) | (1ull << 13) | (1ull << 14);
    locks.values = values;
    auto env = make(envParams(0, 10, 0)); // base: instant attack, short hold
    env.trigger(hit(0, 127, NoteKind::On, NoteSource::Sequencer, 0, &locks), false);
    std::vector<float> g;
    render(env, g, 400);
    CHECK(std::llabs(firstAt(g, model::ampenv::velocityGain(100)) + 1 - framesOf(0.1321)) <= 2);
    CHECK(env.stage() == AmpEnvStage::Hold);
    env.trigger(hit(0), false); // no locks: back to the base values
    g.clear();
    render(env, g, 1);
    CHECK(g[0] == model::ampenv::velocityGain(127));
    CHECK(env.stage() == AmpEnvStage::Hold);
    render(env, g, 3);
    CHECK(env.finished()); // base hold 10 and release 0 are back as well
}

TEST_CASE("ampenv.frames: events are sample-accurate inside the block", "[ampenv]")
{
    auto env = make(envParams(0, 128, 0));
    env.trigger(hit(37), false);
    std::vector<float> g;
    render(env, g, 1);
    for (int i = 0; i < 37; ++i)
        CHECK(g[static_cast<std::size_t>(i)] == 0.0f);
    CHECK(g[37] == model::ampenv::velocityGain(127));
    CHECK_FALSE(env.finished());
    // a trigger is pending until its block is processed: not finished
    auto fresh = make(envParams(0, 0, 0));
    fresh.trigger(hit(63), false);
    CHECK_FALSE(fresh.finished());
}

TEST_CASE("ampenv.thru: a Thru track has no envelope", "[ampenv]")
{
    auto env = make(envParams(127, 128, 0));
    env.setThru(true);
    env.trigger(hit(0), false);
    alignas(16) float l[kBlock], r[kBlock];
    std::fill(l, l + kBlock, 0.25f);
    std::fill(r, r + kBlock, -0.5f);
    env.process(l, r);
    CHECK(l[63] == 0.25f);
    CHECK(r[0] == -0.5f);
    CHECK_FALSE(env.finished());
    env.setThru(false);
    CHECK(env.finished());
}

TEST_CASE("ampenv.bank: the 16-lane SoA bank equals 16 single envelopes; vector = scalar bit for bit", "[ampenv]")
{
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> idx(0, 128), frame(0, 63), vel(1, 127), coin(0, 1), what(0, 9);
    auto bank = std::make_unique<engine::mod::AmpEnvelopeBank>();
    auto ref = std::make_unique<engine::mod::AmpEnvelopeBank>();
    bank->prepare(kRate);
    ref->prepare(kRate);
    ref->useScalarKernels(true);
    std::vector<AmpEnvelope> single(16);
    for (auto& s : single)
    {
        s.prepare(kRate);
        s.useScalarKernels(true);
    }
    for (int t = 0; t < 16; ++t)
    {
        AmpEnvParams p;
        p.attack = static_cast<std::uint8_t>(std::min(idx(rng), 100));
        p.hold = static_cast<std::uint8_t>(idx(rng));
        p.release = static_cast<std::uint8_t>(std::min(idx(rng), 110));
        p.attackCurve = coin(rng) ? engine::mod::EnvCurve::Curve : engine::mod::EnvCurve::Linear;
        p.releaseCurve = coin(rng) ? engine::mod::EnvCurve::Curve : engine::mod::EnvCurve::Linear;
        p.retrigger = coin(rng);
        p.sync = t == 5;
        p.bypass = t == 9;
        bank->setParams(t, p, 133.0);
        ref->setParams(t, p, 133.0);
        single[static_cast<std::size_t>(t)].setParams(p, 133.0);
    }
    const base::os::ScopedDenormalsOff ftz; // the engine's FPU mode (ARMv7 NEON flushes denormals)
    int mismatches = 0;
    alignas(16) float a[kBlock], b[kBlock], c[kBlock];
    for (int block = 0; block < 3000; ++block)
        for (int t = 0; t < 16; ++t)
        {
            const int w = what(rng);
            if (w < 2 || (w == 2 && block % 7 == 0))
            {
                const auto kind = w == 1 ? NoteKind::Half : NoteKind::On;
                const auto e = hit(frame(rng), vel(rng), kind, NoteSource::Pad, t);
                const bool gate = coin(rng);
                bank->trigger(e, gate);
                ref->trigger(e, gate);
                single[static_cast<std::size_t>(t)].trigger(e, gate);
            }
            else if (w == 3)
            {
                const int f = frame(rng);
                bank->release(t, f);
                ref->release(t, f);
                single[static_cast<std::size_t>(t)].release(f);
            }
            else if (w == 4 && block % 11 == 0)
            {
                bank->kill(t, 30);
                ref->kill(t, 30);
                single[static_cast<std::size_t>(t)].kill(30);
            }
            bank->renderGain(t, a);
            ref->renderGain(t, b);
            single[static_cast<std::size_t>(t)].renderGain(c);
            for (int i = 0; i < kBlock; ++i)
            {
                mismatches += std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]);
                REQUIRE(b[i] == c[i]); // same code, same kernels: identical
            }
        }
    CHECK(mismatches == 0);
}

TEST_CASE("ampenv.rt: processing allocates nothing on the audio thread", "[ampenv]")
{
    auto bank = std::make_unique<engine::mod::AmpEnvelopeBank>();
    bank->prepare(kRate);
    alignas(16) float l[kBlock], r[kBlock];
    const auto before = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        for (int block = 0; block < 200; ++block)
            for (int t = 0; t < 16; ++t)
            {
                AmpEnvParams p;
                p.attack = static_cast<std::uint8_t>(block % 100);
                p.sync = t & 1;
                bank->setParams(t, p, 100.0 + block % 3);
                if (block % 10 == t % 10)
                    bank->trigger(hit(t * 3, 100, NoteKind::On, NoteSource::Pad, t), true);
                if (block % 10 == 5)
                    bank->release(t, 9);
                std::fill(l, l + kBlock, 0.5f);
                std::fill(r, r + kBlock, 0.5f);
                bank->process(t, l, r);
            }
    }
    CHECK(base::rt::violationCount() == before);
}

TEST_CASE("ampenv.notes: an Off releases only the note it names; AllOff releases any; expression is ignored",
          "[ampenv][notes]")
{
    // A GATE note 1, retriggered as note 2 in the same block: the late Off of note 1 must not cut note 2.
    auto env = make(envParams(0, 128, 0));
    env.trigger(hit(0, 127, NoteKind::On, NoteSource::Pad, 0, nullptr, 1), true);
    env.trigger(hit(10, 127, NoteKind::On, NoteSource::Pad, 0, nullptr, 2), true);
    env.trigger(hit(20, 0, NoteKind::Off, NoteSource::Pad, 0, nullptr, 1), true);
    env.trigger(hit(30, 0, NoteKind::Bend, NoteSource::Midi, 0, nullptr, 2), true);
    std::vector<float> g;
    render(env, g, 4);
    CHECK(env.stage() == AmpEnvStage::Hold);
    // The Off of note 2 releases it.
    env.trigger(hit(0, 0, NoteKind::Off, NoteSource::Pad, 0, nullptr, 2), true);
    render(env, g, 4);
    CHECK(env.finished());

    // AllOff (transport stop, MIDI all-notes-off) names no note and releases whatever plays.
    auto all = make(envParams(0, 128, 0));
    all.trigger(hit(0, 127, NoteKind::On, NoteSource::Midi, 0, nullptr, 7), true);
    render(all, g, 1);
    all.trigger(hit(3, 0, NoteKind::AllOff, NoteSource::Midi, 0, nullptr, engine::notes::kNoNote), true);
    render(all, g, 4);
    CHECK(all.finished());

    // A ONE SHOT note (gate false) ignores every Off.
    auto shot = make(envParams(0, 128, 0));
    shot.trigger(hit(0, 127, NoteKind::On, NoteSource::Sequencer, 0, nullptr, 3), false);
    shot.trigger(hit(9, 0, NoteKind::Off, NoteSource::Sequencer, 0, nullptr, 3), false);
    render(shot, g, 4);
    CHECK(shot.stage() == AmpEnvStage::Hold);
}

TEST_CASE("ampenv: optional decay runs through hold and release and resets on a new trigger", "[ampenv]")
{
    auto params = envParams(0, 128, 128);
    params.decay = 1; // 10 ms to −60 dB around the sustain gain
    params.sustain = 64;
    auto env = make(params);
    env.trigger(hit(0), true);
    env.release(kBlock / 2);
    std::vector<float> g;
    render(env, g, 8);
    const double sustain = std::pow(64.0 / 127.0, 2.0);
    const double peak = static_cast<double>(model::ampenv::velocityGain(127));
    CHECK(env.stage() == AmpEnvStage::Release);
    CHECK(g[440] == Catch::Approx(peak * (sustain + (1.0 - sustain) * 0.001)).margin(1e-5));
    const float before = g.back();
    const float start = g.front();
    env.trigger(hit(0), true);
    g.clear();
    render(env, g, 1);
    CHECK(g.front() > before);
    CHECK(g.front() == start); // the decay starts again from the top
}

TEST_CASE("ampenv: decay and sustain edits affect a held note without retriggering", "[ampenv]")
{
    auto p = envParams(0, 128, 128);
    AmpEnvelope env = make(p);
    env.trigger(hit(0), false);
    std::vector<float> gain;
    render(env, gain, 1);
    const float peak = gain.back();

    p.decay = 1;
    env.setParams(p, 120.0);
    render(env, gain, 3);
    const float beforeOff = gain.back();
    CHECK(beforeOff < peak * 0.1f);

    p.decay = 0;
    env.setParams(p, 120.0);
    render(env, gain, 2);
    CHECK(gain.back() == beforeOff);

    p.decay = 1;
    p.sustain = 127;
    env.setParams(p, 120.0);
    render(env, gain, 8);
    CHECK(gain.back() > peak * 0.999f);
    CHECK(env.stage() == AmpEnvStage::Hold);
}
