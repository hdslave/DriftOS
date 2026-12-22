// GENERATE DRIFT: the woggle times each step that plays, by its own depth, and leaves the pattern as it was.
#include "SeqRig.h"

#include "engine/seq/Generative.h"
#include "model/Generative.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

using namespace seqtest;
using engine::EngineEvent;
using engine::seq::decide;
using engine::seq::GenClock;
using engine::seq::GenSpec;
using engine::seq::kGenDriftUnits;

namespace
{
// A hash of every decision and chaos value over a fixed sweep of settings, seeds and clocks, DRIFT left at 0.
// `patch` also sweeps WOGGLE's patch (destinations, INPUT, SLIDE).
std::uint64_t sweepHash(bool patch)
{
    std::uint64_t h = 1469598103934665603ull, rs = 0x1234567;
    const auto mix = [&h](long long v) {
        h ^= static_cast<std::uint64_t>(v);
        h *= 1099511628211ull;
        h ^= h >> 29;
    };
    const auto rnd = [&rs](unsigned n) {
        rs = rs * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<unsigned>(rs >> 33) % n;
    };
    static constexpr int lens[] = {0, 5, 8, 12, 16, 24, 32};
    static constexpr int wog[] = {0, 0, 10, 25, 50, 75, 100};
    static constexpr int sm[] = {0, 35, 70, 100};
    static constexpr int bu[] = {0, 0, 30, 60, 100};
    for (int i = 0; i < 6000; ++i)
    {
        engine::seq::GenSpec s;
        s.enabled = rnd(8) != 0;
        s.hits = static_cast<std::uint8_t>(rnd(20));
        s.length = static_cast<std::uint8_t>(lens[rnd(7)]);
        s.rotate = static_cast<std::uint8_t>(rnd(32));
        s.part = static_cast<std::uint8_t>(rnd(4));
        s.woggle = static_cast<std::uint8_t>(wog[rnd(7)]);
        s.rate = static_cast<std::uint8_t>(rnd(6));
        s.smooth = static_cast<std::uint8_t>(sm[rnd(4)]);
        s.disturb = static_cast<std::uint8_t>(sm[rnd(4)] * 3 / 4);
        s.burst = static_cast<std::uint8_t>(bu[rnd(5)]);
        s.route = static_cast<std::uint8_t>(rnd(3));
        s.seed = static_cast<std::uint8_t>(rnd(3) == 0 ? rnd(17) : 0);
        s.cell = static_cast<std::uint8_t>(rnd(3) == 0 ? rnd(model::kGenCells) : 0);
        if (patch)
        {
            s.dest = static_cast<std::uint8_t>(rnd(8));
            s.input = static_cast<std::uint8_t>(rnd(2));
            s.slide = static_cast<std::uint8_t>(rnd(2));
        }
        const int span = 1 + static_cast<int>(rnd(32));
        const std::uint64_t seed = rnd(4) * 0x9E3779B97F4A7C15ull, starts = rnd(3);
        const int stride = rnd(4) == 0 ? 12 + static_cast<int>(rnd(40)) : engine::seq::GenClock::kTicks;
        const long long tick = (static_cast<long long>(rnd(4000)) - 400) * engine::seq::GenClock::kTicks;
        engine::seq::RandomHalf half;
        for (int phase = 0; phase < span; ++phase)
        {
            const engine::seq::GenClock clock {tick + static_cast<long long>(phase) * stride, stride};
            const auto d = engine::seq::decide(s, rnd(3) == 0, phase, span, clock, seed, starts, &half);
            for (const int v : {int {d.play}, int {d.bare}, int {d.hit}, d.velocity, d.ratchet, d.burst, d.offset})
                mix(v);
            const auto c = engine::seq::woggleAt(s, s.length == 0 ? 16 : s.length, clock.sixteenth(), seed, starts);
            for (const int v : {c.stepped, c.woggled, c.hitDelta, c.rotDelta, c.slide, c.velocity, c.burstRatchet})
                mix(v);
        }
    }
    return h;
}

GenSpec drifting(int hits, int length, int drift)
{
    GenSpec g;
    g.enabled = true;
    g.hits = static_cast<std::uint8_t>(hits);
    g.length = static_cast<std::uint8_t>(length);
    g.woggle = 0; // DRIFT works without WOGGLE
    g.rate = 0;   // a new value every step
    g.smooth = 0;
    g.disturb = 0;
    g.seed = 3; // a stream of its own: the same chaos in every session
    g.drift = static_cast<std::uint8_t>(drift);
    return g;
}

std::vector<std::int64_t> onsBefore(const Rig& r, double quarters)
{
    std::vector<std::int64_t> out;
    for (const auto& h : r.of(NoteKind::On, 0))
        if (h.frame < frameOf(quarters))
            out.push_back(h.frame);
    std::sort(out.begin(), out.end());
    return out;
}

void sameWithin(std::vector<std::int64_t> played, std::vector<std::int64_t> expected, std::int64_t frames)
{
    std::sort(played.begin(), played.end());
    std::sort(expected.begin(), expected.end());
    REQUIRE(played.size() == expected.size());
    for (std::size_t i = 0; i < played.size(); ++i)
        CHECK(std::llabs(played[i] - expected[i]) <= frames);
}
} // namespace

// The constants are what the same sweep gives at 7fe8d98, before the woggle glide of PR 32 (which gives
// 0xe41f231053402589 and 0x73775f0b798fd808): with DRIFT at 0, GENERATE makes the patterns it made then. After VEL
// became a patch destination (velocity scales with WOGGLE and needs VEL patched), the same sweep gives the values below.
TEST_CASE("GENERATE at DRIFT 0 decides every step as it did before the woggle glide", "[seq][generative][drift]")
{
    CHECK(sweepHash(false) == 0x70dd72d4c6131e82ull);
    CHECK(sweepHash(true) == 0x7db88301706c4f66ull);
}

TEST_CASE("GENERATE DRIFT moves only the timing, by its woggle voltage, up to half a step", "[seq][generative][drift]")
{
    int moved = 0, full = 0;
    for (const int input : {0, 1})
        for (const int woggle : {0, 60})
            for (long long clock = 0; clock < 400; ++clock)
            {
                auto g = drifting(5, 16, 0);
                g.woggle = static_cast<std::uint8_t>(woggle);
                g.burst = 50;
                g.smooth = 60;
                g.rate = 2;
                g.input = static_cast<std::uint8_t>(input);
                const auto still = decide(g, clock % 3 == 0, static_cast<int>(clock % 16), 16, clock, 11, 2);
                CHECK(still.drift == 0);
                for (const int drift : {1, 50, 100})
                {
                    g.drift = static_cast<std::uint8_t>(drift);
                    const auto d = decide(g, clock % 3 == 0, static_cast<int>(clock % 16), 16, clock, 11, 2);
                    CHECK(d.play == still.play);
                    CHECK(d.bare == still.bare);
                    CHECK(d.hit == still.hit);
                    CHECK(d.velocity == still.velocity);
                    CHECK(d.burst == still.burst);
                    CHECK(d.ratchet == still.ratchet);
                    CHECK(std::abs(d.drift) <= kGenDriftUnits / 2);
                    // DRIFT's own voltage at the step's time, whatever WOGGLE and INPUT are
                    const int wave = engine::seq::driftWave(g, static_cast<double>(clock), 11, 2);
                    const int at = engine::seq::driftAt(g, GenClock {clock * GenClock::kTicks}, 11, 2);
                    CHECK(std::abs(at - wave * drift * (kGenDriftUnits / 2) / 100000) <= 1);
                    if (d.play)
                        CHECK(d.drift == at);
                    else
                        CHECK(d.drift == 0);
                    moved += d.play && d.drift != 0 ? 1 : 0;
                    full += drift == 100 && std::abs(at) > kGenDriftUnits / 4 ? 1 : 0;
                }
            }
    CHECK(moved > 0);
    CHECK(full > 0);
}

TEST_CASE("GENERATE DRIFT plays each note off its step, programmed steps too, on the pattern's grid and a track's own",
          "[seq][generative][drift]")
{
    for (const bool own : {false, true})
        for (const int route : {0, 1, 2})
        {
            CAPTURE(own, route);
            Rig r;
            const std::vector<int> steps {1, 6, 11, 14};
            auto p = pattern(16, 0, {1, 6, 11, 14});
            if (own)
            {
                p.loops.length[0] = 8;
                p.loops.rate[0] = model::TrackRate::Eighth; // DRIFT counts the track's own step
            }
            r.setPattern(0, 0, p);
            auto g = drifting(4, 8, 100);
            g.route = static_cast<std::uint8_t>(route);
            r.seq.setGenerative(0, 0, g);
            r.clock.play();
            r.runUntilPpq(7.5);

            const double step = own ? 0.5 : 0.25;
            const int span = own ? 8 : 16;
            std::vector<std::int64_t> expected;
            int offGrid = 0;
            for (int k = 0; k < 48; ++k)
            {
                const int s = k % span;
                const bool stored = std::find(steps.begin(), steps.end(), s) != steps.end();
                const auto d = decide(g, stored, s, span, GenClock::at(k * step, step), 0, 0);
                const double q = (k + static_cast<double>(d.drift) / kGenDriftUnits) * step;
                if (d.play && q >= 0.0 && q < 7.0)
                {
                    expected.push_back(frameOf(q));
                    offGrid += d.drift != 0 ? 1 : 0;
                }
            }
            CHECK(offGrid > 0);
            sameWithin(onsBefore(r, 7.0), expected, 1);
        }
}

TEST_CASE("GENERATE DRIFT adds to OFF SET and FREE SLIDE within OFF SET's range", "[seq][generative][drift]")
{
    for (const int trackOffset : {0, 40, -40})
    {
        CAPTURE(trackOffset);
        Rig r;
        r.setPattern(0, 0, pattern(16, 0, {}));
        auto g = drifting(16, 16, 100); // every step a hit
        g.woggle = 100;
        g.dest = engine::seq::kGenToSlide;
        g.slide = 1; // FREE
        r.seq.setGenerative(0, 0, g);
        r.seq.setTrackOffset(0, 0, trackOffset);
        r.clock.play();
        r.runUntilPpq(3.5);
        std::vector<std::int64_t> expected;
        for (int k = 0; k < 16; ++k)
        {
            const auto d = decide(g, false, k, 16, GenClock::at(k * 0.25), 0, 0);
            const double off = std::clamp(trackOffset + d.offset + static_cast<double>(d.drift) * 48 / kGenDriftUnits,
                                          -47.0, 47.0);
            if (const double q = (k + off / 48.0) * 0.25; d.play && q >= 0.0 && q < 3.0)
                expected.push_back(frameOf(q));
        }
        sameWithin(onsBefore(r, 3.0), expected, 1);
    }
}

TEST_CASE("GENERATE DRIFT carries a burst with the note it moves", "[seq][generative][drift]")
{
    auto g = drifting(1, 16, 100);
    g.rotate = 4; // one hit a pass (step 4), its burst inside the pass
    g.burst = 100;
    const auto run = [](const GenSpec& spec) {
        Rig r;
        engine::seq::PerfStage perf;
        perf.setSequencer(&r.seq);
        r.perf = &perf;
        r.setPattern(0, 0, pattern(16, 0, {}));
        r.seq.setGenerative(0, 0, spec);
        r.clock.play();
        r.runUntilPpq(16.0);
        std::vector<Hit> ons;
        for (const auto& h : r.hits)
            if (h.e.track == 0 && h.e.kind == NoteKind::On)
                ons.push_back(h);
        std::sort(ons.begin(), ons.end(), [](const Hit& a, const Hit& b) { return a.frame < b.frame; });
        return ons;
    };
    auto still = g;
    still.drift = 0;
    const auto moved = run(g), plain = run(still);
    REQUIRE(moved.size() == plain.size());
    int repeats = 0, shifted = 0;
    for (std::size_t i = 0; i < moved.size(); ++i)
    {
        // Each pass's hit, and every repeat of its burst, moves by that hit's DRIFT.
        const auto pass = plain[i].frame / frameOf(4.0);
        int drift = 0;
        for (int s = 0; s < 16; ++s)
            if (const auto d = decide(g, false, s, 16, GenClock::at((pass * 16 + s) * 0.25), 0, 0); d.play)
            {
                REQUIRE(s >= 2);
                REQUIRE(s <= 9);
                drift = d.drift;
            }
        CHECK(moved[i].e.source == plain[i].e.source);
        CHECK(std::llabs(moved[i].frame - (plain[i].frame + std::llround(drift * 0.25 / kGenDriftUnits * frameOf(1.0)))) <= 1);
        repeats += plain[i].e.source == NoteSource::Retrigger ? 1 : 0;
        shifted += drift != 0 ? 1 : 0;
    }
    CHECK(repeats > 0);
    CHECK(shifted > 0);
}

TEST_CASE("GENERATE DRIFT: a hit recorded before its drifted step plays sounds once in that pass",
          "[seq][generative][drift][record]")
{
    for (const bool own : {false, true})
    {
        CAPTURE(own);
        const int span = own ? 8 : 16;
        const double step = own ? 0.5 : 0.25; // a track's own grid at 1/8: DRIFT counts its step
        auto g = drifting(0, span, 100);
        g.route = static_cast<std::uint8_t>(model::GenRoute::Add); // the programmed steps play, drifted
        // A step that DRIFT plays well after its grid time in the first pass (on the first SEED that has one).
        int k = -1;
        for (int seed = 1; seed <= 16 && k < 0; ++seed)
        {
            g.seed = static_cast<std::uint8_t>(seed);
            for (int s = 2; s < span - 2 && k < 0; ++s)
                if (decide(g, true, s, span, GenClock::at(s * step, step), 0, 0).drift > kGenDriftUnits / 8)
                    k = s;
        }
        REQUIRE(k >= 0);
        CAPTURE(k);
        Rig r;
        auto p = pattern(16, 0, {});
        if (own)
        {
            p.loops.length[0] = 8;
            p.loops.rate[0] = model::TrackRate::Eighth;
        }
        r.setPattern(0, 0, p);
        r.seq.setGenerative(0, 0, g);
        r.seq.setRecordArmed(true);
        r.seq.setRecordQuantize(model::QuantizeUnit::Step);
        r.clock.play();
        r.runUntilPpq(k * step + 0.01); // just after the grid point, before DRIFT plays it
        r.step({{.pad = 0, .track = 0, .velocity = 90}});
        r.step({{.pad = 0, .track = 0, .velocity = 0}});
        const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
        REQUIRE(rec.size() == 1);
        REQUIRE(rec[0].step == k);
        p.cells[0][static_cast<std::size_t>(k)].trig = model::Trig::Full; // the message thread writes it straight away
        r.setPattern(0, 0, p);
        r.runUntilPpq(span * step * 2 - 0.1);
        std::vector<std::int64_t> seqOns;
        for (const auto& h : r.of(NoteKind::On, 0))
            if (h.e.source == NoteSource::Sequencer)
                seqOns.push_back(h.frame);
        const auto d = decide(g, true, k, span, GenClock::at((k + span) * step, step), 0, 0);
        // Not again in the pass it was played live in; from the next pass on, at its drifted time.
        REQUIRE(seqOns.size() == 1);
        CHECK(std::llabs(seqOns[0] - frameOf((k + span + static_cast<double>(d.drift) / kGenDriftUnits) * step)) <= 1);
    }
}
