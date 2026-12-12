// GENERATE as it plays: TO STEPS bakes exactly what the engine sounds (bursts and PARAM steps included), the cell's
// hit on a PARAM step sounds, the CELL rhythms and RANDOM, and the chaos details the first tests left open.
#include "unit/engine/SeqRig.h"

#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "engine/seq/Generative.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <set>
#include <tuple>
#include <vector>

using namespace seqtest;
using engine::seq::decide;
using engine::seq::GenSpec;

namespace
{
using Note = std::tuple<std::int64_t, int, int>; // frame, velocity, source

// Every On of track 0 (steps and their repeats) over `quarters`, with a PerfStage so bursts and RETRIGGER CNT play.
std::vector<Note> heard(const model::Pattern& p, const GenSpec& g, double quarters)
{
    Rig r;
    engine::seq::PerfStage perf;
    perf.setSequencer(&r.seq);
    r.perf = &perf;
    r.setPattern(0, 0, p);
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    r.runUntilPpq(quarters);
    std::vector<Note> out;
    for (const auto& h : r.hits)
        if (h.e.track == 0 && h.e.kind == NoteKind::On)
            out.emplace_back(h.frame, h.e.velocity, static_cast<int>(h.e.source));
    std::sort(out.begin(), out.end());
    return out;
}

int count(const std::vector<Note>& notes, NoteSource source)
{
    return static_cast<int>(std::count_if(notes.begin(), notes.end(), [&](const Note& n) {
        return std::get<2>(n) == static_cast<int>(source);
    }));
}

} // namespace

TEST_CASE("domain: GENERATE TO STEPS bakes what the engine plays, bursts and PARAM steps included", "[domain][generative]")
{
    for (const int route : {0, 2})
        for (const int cell : {model::kGenCellEuclid, 1, model::kGenCellRandom})
        {
            INFO("route " << route << " cell " << cell);
            edit::CommandBus bus;
            auto& proj = const_cast<model::Project&>(bus.project());
            auto& pat = proj.scenes[0].patterns[0];
            pat.length = 16;
            pat.cells[0][4].trig = model::Trig::Param; // a PARAM step: a lock, no trigger
            pat.setLock({4, 0, model::LockSlot::Volume, 11.0});
            if (route == 2)
            {
                pat.cells[0][3].trig = model::Trig::Full;
                pat.cells[0][3].velocity = 77;
            }
            auto& gs = proj.scenes[0].tracks[0].seq.gen;
            gs.enabled = true;
            gs.hits = 8;
            gs.woggle = 100;
            gs.burst = 100;
            gs.rate = 0;
            gs.route = static_cast<model::GenRoute>(route);
            gs.cell = cell;
            const auto spec = engine::seq::specFrom(gs);
            const auto live = heard(pat, spec, 4.0 - 0.01); // one pass: the rig's run starts at 0 with starts 1
            REQUIRE(count(live, NoteSource::Retrigger) > 0);  // the chaos does burst here

            // The rig's chance seed is 0 and its first start makes starts 1; TO STEPS at clock 0 is that pass.
            domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1});
            GenSpec off = spec;
            off.enabled = false;
            CHECK(heard(pat, off, 4.0 - 0.01) == live);
        }
}

TEST_CASE("domain: GENERATE TO STEPS writes a burst as a RETRIGGER CNT lock, never over one already there",
          "[domain][generative]")
{
    edit::CommandBus bus;
    auto& proj = const_cast<model::Project&>(bus.project());
    auto& pat = proj.scenes[0].patterns[0];
    pat.length = 16;
    pat.setLock({8, 0, model::LockSlot::RetriggerCount, 3.0}); // on an empty step the cell will hit
    auto& gs = proj.scenes[0].tracks[0].seq.gen;
    gs.enabled = true;
    gs.hits = 16; // every step
    gs.woggle = 0;
    gs.burst = 100;
    gs.rate = 0;
    const auto spec = engine::seq::specFrom(gs);
    std::set<int> bursts;
    for (int s = 0; s < 16; ++s)
        if (decide(spec, false, s, 16, s, 0, 1).ratchet >= 2)
            bursts.insert(s);
    REQUIRE(! bursts.empty());
    domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1});
    for (int s = 0; s < 16; ++s)
    {
        INFO("step " << s);
        CHECK(pat.cells[0][static_cast<std::size_t>(s)].retrig == 0); // the cell field no step playback reads
        const auto* lk = pat.lock(s, 0, model::LockSlot::RetriggerCount);
        if (s == 8)
            CHECK((lk != nullptr && lk->value == 3.0));
        else if (bursts.count(s) != 0)
            CHECK((lk != nullptr && lk->value == decide(spec, false, s, 16, s, 0, 1).ratchet));
        else
            CHECK(lk == nullptr);
    }
}

TEST_CASE("engine: GENERATE's hit on a PARAM step sounds under PLAY and ADD, and only opens it under GATE",
          "[engine][generative]")
{
    for (const int route : {0, 1, 2})
    {
        INFO("route " << route);
        Rig r;
        auto p = pattern(16, 0, {});
        p.cells[0][4].trig = model::Trig::Param; // E(4,16) hits 0, 4, 8, 12
        p.setLock({4, 0, model::LockSlot::Volume, 11.0});
        r.setPattern(0, 0, p);
        GenSpec g;
        g.enabled = true;
        g.hits = 4;
        g.woggle = 0;
        g.route = static_cast<std::uint8_t>(route);
        r.seq.setGenerative(0, 0, g);
        r.clock.play();
        r.runUntilPpq(3.9);
        const auto on = r.of(NoteKind::On, 0);
        CHECK(on.size() == (route == 1 ? 0u : 4u));
        CHECK(r.of(NoteKind::LockOnly, 0).size() == (route == 1 ? 1u : 0u));
        // The voiced PARAM step carries its locks.
        if (route != 1)
            CHECK(std::any_of(on.begin(), on.end(), [](const Hit& h) { return h.e.locks != nullptr; }));
    }
}

TEST_CASE("engine: GENERATE BURST spans 2 to 8 repeats", "[engine][generative]")
{
    GenSpec g;
    g.enabled = true;
    g.woggle = 100;
    g.rate = 0;
    int lo = 99, hi = 0;
    for (const int burst : {1, 50, 100})
        for (long long clock = 0; clock < 4000; ++clock)
        {
            g.burst = static_cast<std::uint8_t>(burst);
            const int b = engine::seq::woggleAt(g, 16, clock, 777, 1).burstRatchet;
            if (b == 0)
                continue;
            lo = std::min(lo, b);
            hi = std::max(hi, b);
        }
    CHECK(lo == 2);
    CHECK(hi == 8);
}

TEST_CASE("engine: GENERATE ROTATE turns later, ADD keeps a stored hit as it is, WOGGLE moves velocity and hits",
          "[engine][generative]")
{
    GenSpec g;
    g.enabled = true;
    g.hits = 1;
    g.woggle = 0;
    g.rotate = 3;
    for (int s = 0; s < 16; ++s)
        CHECK(decide(g, false, s, 16, s, 0, 1).play == (s == 3)); // the downbeat moves 3 steps later

    GenSpec add = g;
    add.rotate = 0;
    add.route = 2;
    const auto d = decide(add, true, 0, 16, 0, 0, 1); // a stored step the cell also hits
    CHECK(d.play);
    CHECK(d.hit);
    CHECK_FALSE(d.bare);

    GenSpec w;
    w.enabled = true;
    w.hits = 6;
    w.woggle = 100;
    w.rate = 0;
    std::set<int> velocities, counts;
    for (std::uint64_t starts = 1; starts <= 40; ++starts)
    {
        int n = 0;
        for (int s = 0; s < 16; ++s)
        {
            const auto e = decide(w, false, s, 16, s, 5, starts);
            n += e.play ? 1 : 0;
            velocities.insert(e.velocity);
        }
        counts.insert(n);
    }
    CHECK(velocities.size() > 4);
    CHECK(counts.size() > 2);
}

TEST_CASE("engine: GENERATE CELL rhythms play as written, turn with ROTATE and ignore HITS and LENGTH",
          "[engine][generative]")
{
    const auto hitsOf = [](const GenSpec& g, int span) {
        std::vector<int> out;
        for (int s = 0; s < span; ++s)
            if (decide(g, false, s, span, s, 0, 1).play)
                out.push_back(s);
        return out;
    };
    for (int cell = 1; cell <= static_cast<int>(model::kGenRhythms.size()); ++cell)
    {
        const auto& r = model::kGenRhythms[static_cast<std::size_t>(cell - 1)];
        INFO(r.name);
        GenSpec g;
        g.enabled = true;
        g.woggle = 0;
        g.cell = static_cast<std::uint8_t>(cell);
        g.hits = 3;    // ignored
        g.length = 7;  // ignored
        std::vector<int> want;
        for (int s = 0; s < r.steps; ++s)
            if ((r.hits >> s & 1u) != 0)
                want.push_back(s);
        CHECK(hitsOf(g, r.steps) == want);
        CHECK(engine::seq::cellSteps(g, 64) == r.steps);
        g.rotate = 2;
        std::vector<int> turned;
        for (const int s : want)
            turned.push_back((s + 2) % r.steps);
        std::sort(turned.begin(), turned.end());
        CHECK(hitsOf(g, r.steps) == turned);
        g.rotate = 0;
        g.part = 2; // GHOST: the rests
        CHECK(static_cast<int>(hitsOf(g, r.steps).size()) == r.steps - static_cast<int>(want.size()));
        g.part = 3; // HALF: every other hit of BODY
        const auto half = hitsOf(g, r.steps);
        CHECK(static_cast<int>(half.size()) == (static_cast<int>(want.size()) + 1) / 2);
        for (const int s : half)
            CHECK(std::find(want.begin(), want.end(), s) != want.end());
    }
    // The son clave, as written: x..x..x...x.x...
    GenSpec son;
    son.enabled = true;
    son.woggle = 0;
    son.cell = 1;
    CHECK(hitsOf(son, 16) == std::vector<int> {0, 3, 6, 10, 12});
    // A 12-step bell tiles a 16-step loop and starts again with the loop.
    GenSpec bembe = son;
    bembe.cell = 7;
    CHECK(hitsOf(bembe, 16) == std::vector<int> {0, 2, 4, 5, 7, 9, 11, 12, 14});
}

TEST_CASE("engine: GENERATE CELL RANDOM hits at HITS / LENGTH, GHOST takes the rest, ROTATE delays the draw",
          "[engine][generative]")
{
    GenSpec g;
    g.enabled = true;
    g.woggle = 0;
    g.cell = static_cast<std::uint8_t>(model::kGenCellRandom);
    g.hits = 4;
    g.length = 16;
    GenSpec ghost = g;
    ghost.part = 2;
    GenSpec half = g;
    half.part = 3;
    GenSpec turned = g;
    turned.rotate = 5;
    int n = 0;
    constexpr int kClocks = 16000;
    for (int c = 0; c < kClocks; ++c)
    {
        const bool hit = decide(g, false, c % 16, 16, c, 9, 2).play;
        n += hit ? 1 : 0;
        CHECK(decide(ghost, false, c % 16, 16, c, 9, 2).play == ! hit);
        if (decide(half, false, c % 16, 16, c, 9, 2).play)
            CHECK(hit);
        CHECK(decide(turned, false, (c + 5) % 16, 16, c + 5, 9, 2).play == hit);
    }
    CHECK(n > kClocks / 4 - kClocks / 40);
    CHECK(n < kClocks / 4 + kClocks / 40);
    // A new pass draws again: the first and second bars differ.
    std::vector<int> a, b;
    for (int s = 0; s < 16; ++s)
    {
        a.push_back(decide(g, false, s, 16, s, 9, 2).play ? 1 : 0);
        b.push_back(decide(g, false, s, 16, s + 16, 9, 2).play ? 1 : 0);
    }
    CHECK(a != b);
}

TEST_CASE("GENERATE uses the new hit's own locks on the main and track grids", "[domain][generative]")
{
    for (const auto rate : {model::TrackRate::Sixteenth, model::TrackRate::ThirtySecond})
    {
        edit::CommandBus bus;
        auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
        auto& p = scene.patterns[0];
        p.length = 16;
        p.loops.rate[0] = rate;
        p.setLock({0, 0, model::LockSlot::RetriggerCount, 1.0});
        p.setLock({0, 0, model::LockSlot::Offset, 12.0});
        p.setLock({8, 0, model::LockSlot::Probability, 0.0});
        auto& gen = scene.tracks[0].seq.gen;
        gen.enabled = true;
        gen.hits = 2;
        gen.woggle = 0;
        gen.burst = 100;
        gen.rate = 0;
        const auto spec = engine::seq::specFrom(gen);
        const double end = 16 * model::trackloop::quartersPerStep(rate) - 0.01;
        const auto live = heard(p, spec, end);
        REQUIRE(live.size() == 1);
        CHECK(std::get<0>(live.front()) > 0);
        REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) == 2);
        CHECK(heard(p, GenSpec {}, end) == live);
    }
}

TEST_CASE("GENERATE captures CONTINUE and a fast loop between master ticks", "[domain][generative]")
{
    edit::CommandBus bus;
    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    auto& p = scene.patterns[0];
    p.length = 16;
    auto& gen = scene.tracks[0].seq.gen;
    gen.enabled = true;
    gen.hits = 8;
    gen.woggle = 100;
    gen.rate = 0;
    engine::seq::GenPosition pos {.heard = 1.1, .runStart = 1.0, .starts = 1};
    SECTION("beat switch four steps into the pass")
    {
        domain::writeGenerative(bus, {0, 0, 0}, pos);
        const auto spec = engine::seq::specFrom(gen);
        for (int i = 4; i < 16; ++i)
            CHECK(! p.cells[0][static_cast<std::size_t>(i)].empty() == decide(spec, false, i, 16, i - 4, 0, 1).play);
    }
    SECTION("second three-step cycle starts at 0.375 quarters")
    {
        p.loops.length[0] = 3;
        p.loops.rate[0] = model::TrackRate::ThirtySecond;
        p.loops.reset = model::PhaseReset::Free;
        pos = {.heard = 0.40, .starts = 1};
        domain::writeGenerative(bus, {0, 0, 0}, pos);
        const auto spec = engine::seq::specFrom(gen);
        for (int i = 0; i < 3; ++i)
            CHECK(! p.cells[0][static_cast<std::size_t>(i)].empty() == decide(spec, false, i, 3, (4 + i) / 2, 0, 1).play);
    }
}
