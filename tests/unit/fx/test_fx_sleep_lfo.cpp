// FX sleep and LFOs (fx/FxProcessor.*, EffectBase::advance): a sleeping slot skips its effect, so a free-running LFO
// would stop where it was. On waking, the effect moves its LFO on by the frames it slept, so it comes back in step
// with a slot that never slept. A retrigger (PLAY with the LFO restart on) no longer wakes a sleeping slot: the effect
// restarts its LFO and moves it on from there. ModOscillator::advance jumps the phase and runs the last frames for the
// smoother.
#include "fx/EffectRegistry.h"
#include "fx/FxProcessor.h"
#include "fx/effects/Oscillator.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

namespace
{
constexpr int N = base::kBlockFrames;
constexpr double kFs = 44100.0;

fx::ProcessContext context()
{
    fx::ProcessContext c{kFs, 120.0, false, 0u, {}, 0};
    c.triggerOffset.fill(-1);
    return c;
}

int blocksOf(double ms)
{
    return static_cast<int>(ms * kFs / 1000.0 / N);
}

float maxDiff(const std::vector<float>& a, const std::vector<float>& b)
{
    float d = 0.0f;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i)
        d = std::max(d, std::fabs(a[i] - b[i]));
    return d;
}
} // namespace

TEST_CASE("fx sleep: ModOscillator::advance lands where process() would have", "[fx][sleep][osc]")
{
    struct Case
    {
        int wave;
        float hz;
        bool smooth;
    };
    const Case cases[] = {
        {fx::ModOscillator::kSine, 0.1f, true},  {fx::ModOscillator::kSine, 3.7f, true},
        {fx::ModOscillator::kSine, 9.9f, false}, {fx::ModOscillator::kTriangle, 0.25f, false},
        {fx::ModOscillator::kTriangle, 6.1f, false}, {fx::ModOscillator::kSaw, 1.3f, false},
        {fx::ModOscillator::kPulse50, 2.2f, false},
    };
    for (const auto& c : cases)
        for (const std::int64_t frames : {std::int64_t{N}, std::int64_t{200}, std::int64_t{64} * 345,
                                          std::int64_t{64} * 41343})
        {
            INFO("wave " << c.wave << " " << c.hz << " Hz, " << frames << " frames");
            fx::ModOscillator ran, jumped;
            for (auto* o : {&ran, &jumped})
            {
                REQUIRE(o->init(c.wave, c.hz, kFs));
                o->setPhaseOffset(0.3f);
                o->setSmoothingOff(! c.smooth);
                o->resetPhase(0.1f);
                std::vector<float> l(4133), r(4133); // the smoother settled, somewhere inside a cycle
                o->process(l.data(), r.data(), 4133);
                if (frames == N)
                    o->resetPhase(0.0f); // PLAY one block before the next note
            }
            std::vector<float> scratch(static_cast<std::size_t>(frames));
            std::vector<float> scratchR(static_cast<std::size_t>(frames));
            ran.process(scratch.data(), scratchR.data(), static_cast<int>(frames));
            jumped.advance(frames);
            std::vector<float> a(N * 4), ar(N * 4), b(N * 4), br(N * 4);
            ran.process(a.data(), ar.data(), N * 4);
            jumped.process(b.data(), br.data(), N * 4);
            // Pulses jump between ±1, so a sample of rounding difference at an edge shows as a large error; count
            // how many samples differ instead.
            if (c.wave >= fx::ModOscillator::kPulse50)
            {
                int differ = 0;
                for (std::size_t i = 0; i < a.size(); ++i)
                    differ += (a[i] != b[i]) + (ar[i] != br[i]);
                CHECK(differ <= 4);
            }
            else
            {
                // A long run of process() rounds its float counter as it goes; the jump does not (about 1e-4 at worst
                // over 60 s here).
                CHECK(maxDiff(a, b) < 5.0e-4f);
                CHECK(maxDiff(ar, br) < 5.0e-4f);
            }
        }
}

namespace
{
// A burst of signal through one slot, silence long enough to sleep, optionally PLAY (retrigger) part way into the
// silence, then signal again. Returns the output of the second burst; `asleepAtPlay` / `wokeEarly` report on the
// sleep.
struct Result
{
    std::vector<float> l, r;
    bool asleepBeforePlay = false, asleepAfterPlay = false, wokeEarly = false;
};

Result scene(const char* id, bool sleep, bool play, int silentBlocks, int blocksAfterPlay = 0)
{
    const auto* d = fx::EffectRegistry::builtin().find(id);
    REQUIRE(d);
    fx::FxProcessor slot;
    slot.build(fx::SlotKind::Insert, {&d, 1});
    REQUIRE(slot.prepare(kFs, N));
    slot.setSleepWhenSilent(sleep);
    // RATE (free), DEPTH / WIDTH full, PHASE / SHAPE, DELAY or FREQUENCY, no feedback, half wet. RING MOD keeps its
    // wobble at 0 so its carrier runs at one frequency.
    const float knobs[6] = {0.5f, std::string_view(id) == "ringmod" ? 0.0f : 1.0f, 0.3f, 0.5f, 0.0f, 0.5f};
    for (int k = 0; k < 6; ++k)
        slot.setParam(0, k, knobs[k]);
    slot.requestType(0);
    const auto ctx = context();
    auto block = [&](bool loud, Result* out) {
        float l[N]{}, r[N]{};
        if (loud)
            for (int i = 0; i < N; ++i)
            {
                l[i] = 0.5f * std::sin(0.05f * static_cast<float>(i));
                r[i] = 0.5f;
            }
        slot.process(l, r, ctx);
        if (out)
        {
            out->l.insert(out->l.end(), l, l + N);
            out->r.insert(out->r.end(), r, r + N);
        }
    };
    Result res;
    for (int b = 0; b < blocksOf(500.0); ++b)
        block(true, nullptr);
    const int playAt = blocksAfterPlay > 0 ? silentBlocks - blocksAfterPlay : silentBlocks / 2;
    bool wasAsleep = false;
    for (int b = 0; b < silentBlocks; ++b)
    {
        if (play && b == playAt)
        {
            res.asleepBeforePlay = slot.asleep();
            slot.retrigger();
            res.asleepAfterPlay = slot.asleep();
        }
        block(false, nullptr);
        if (wasAsleep && ! slot.asleep())
            res.wokeEarly = true;
        wasAsleep = slot.asleep();
    }
    for (int b = 0; b < blocksOf(300.0); ++b)
        block(true, &res);
    return res;
}
} // namespace

TEST_CASE("fx sleep: a phaser wakes one block after PLAY with the restarted coefficients", "[fx][sleep][lfo]")
{
    const auto ran = scene("phaser", false, true, 1000, 1);
    const auto slept = scene("phaser", true, true, 1000, 1);
    REQUIRE(slept.asleepAfterPlay);
    CHECK(maxDiff(ran.l, slept.l) < 2.0e-4f);
    CHECK(maxDiff(ran.r, slept.r) < 2.0e-4f);
}

TEST_CASE("fx sleep: an LFO effect wakes in step with one that never slept", "[fx][sleep][lfo]")
{
    const int silent = blocksOf(7300.0); // asleep for most of it, PLAY at 3.65 s
    for (const char* id : {"chorus", "flanger", "phaser", "tremolo", "autopan", "ringmod"})
        for (const bool play : {false, true})
        {
            INFO(id << (play ? " with PLAY while asleep" : " without PLAY"));
            const auto ran = scene(id, false, play, silent);
            const auto slept = scene(id, true, play, silent);
            if (play)
            {
                CHECK(slept.asleepBeforePlay);
                CHECK(slept.asleepAfterPlay); // PLAY no longer wakes it
            }
            CHECK_FALSE(slept.wokeEarly);
            REQUIRE(ran.l.size() == slept.l.size());
            // The same sound, to within the advance's rounding (under 1e-4 here; about −80 dB of the signal). RING MOD's
            // 316 Hz carrier is a float sum per sample in the slot that ran; over 7 s it drifts by about 0.002 cycle
            // from the exact phase the advance computes.
            const float tol = std::string_view(id) == "ringmod" ? 5.0e-3f : 2.0e-4f;
            CHECK(maxDiff(ran.l, slept.l) < tol);
            CHECK(maxDiff(ran.r, slept.r) < tol);
        }
}
