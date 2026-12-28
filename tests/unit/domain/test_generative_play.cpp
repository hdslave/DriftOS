// GENERATE as it plays: TO STEPS bakes exactly what the engine sounds (bursts and PARAM steps included), the cell's
// hit on a PARAM step sounds, the CELL rhythms and RANDOM, and the chaos details the first tests left open.
#include "unit/engine/SeqRig.h"

#include "domain/GenerateContext.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "engine/seq/Generative.h"
#include "model/GenerateKit.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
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
        CHECK(pat.cells[0][static_cast<std::size_t>(s)].retrig == 0); // BURST writes an editable count lock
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
    for (int cell = 1; cell < model::kGenCells; ++cell)
    {
        if (cell == model::kGenCellRandom)
            continue;
        const auto& r = *model::genRhythm(cell);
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

TEST_CASE("GENERATE keeps the step's own repeat count ahead of BURST and track defaults", "[domain][generative]")
{
    edit::CommandBus bus;
    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    auto& p = scene.patterns[0];
    if (GENERATE(false, true))
        p.loops.rate[0] = model::TrackRate::ThirtySecond;
    auto& gen = scene.tracks[0].seq.gen;
    gen.enabled = true;
    gen.hits = 1;
    gen.woggle = 0;
    gen.burst = 100;
    auto& c = p.cells[0][0];
    c.trig = GENERATE(model::Trig::Off, model::Trig::Param, model::Trig::Full);
    c.retrig = GENERATE(1, 3);
    p.setLock({0, 0, model::LockSlot::RetriggerSpeed, 0.0});
    const auto spec = engine::seq::specFrom(gen);
    const auto live = heard(p, spec, 1.0);
    CHECK(live.size() == c.retrig);
    domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1});
    CHECK(p.lock(0, 0, model::LockSlot::RetriggerCount) == nullptr);
    CHECK(heard(p, {}, 1.0) == live);
}

TEST_CASE("GENERATE uses step speed, length, offset and locks for the full retrigger train", "[domain][generative]")
{
    using model::LockSlot;
    const int speed = GENERATE(0, 1, 2, 3, 4, 5, 6, 7, 8);
    const bool fast = GENERATE(false, true);
    edit::CommandBus bus;
    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    auto& p = scene.patterns[0];
    p.length = base::kStepsPerPattern;
    if (fast)
    {
        p.loops.rate[0] = model::TrackRate::ThirtySecond;
        p.cells[0][0].trig = model::Trig::Param;
    }
    auto& gen = scene.tracks[0].seq.gen;
    gen.enabled = true;
    gen.length = 0;
    gen.hits = 1;
    gen.burst = 100;
    gen.woggle = 0;
    p.setLock({0, 0, LockSlot::RetriggerCount, 16.0});
    p.setLock({0, 0, LockSlot::RetriggerSpeed, static_cast<double>(speed)});
    p.setLock({0, 0, LockSlot::Offset, 12.0});
    p.setLock({0, 0, LockSlot::Probability, 100.0});
    p.setLock({0, 0, LockSlot::MidiLength, 0.5});
    p.setLock({0, 0, LockSlot::GrainSize, 37.0});
    const auto before = p;
    for (bool write : {false, true})
    {
        CAPTURE(speed, fast, write);
        if (write)
            REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) == 1);
        Rig r;
        engine::seq::PerfStage perf;
        perf.setSequencer(&r.seq);
        r.perf = &perf;
        r.setPattern(0, 0, p);
        r.seq.setGenerative(0, 0, write ? GenSpec{} : engine::seq::specFrom(gen));
        r.seq.setTrackProbability(0, 0, 0);
        r.seq.setTrackOffset(0, 0, -12);
        r.seq.setGateSteps(0, 0, 4);
        r.seq.setEarlyShift(0, -0.5);
        r.seq.setMidiFxOff(0, 0, 1); // bypass SHIFT for this pattern, including the repeats
        perf.setRetrig(0, 0, 3, (speed + 1) % engine::seq::kRetrigSpeeds);
        r.clock.play();
        r.runUntilPpq(4.1);
        const auto ons = r.of(NoteKind::On, 0);
        const auto offs = r.of(NoteKind::Off, 0);
        REQUIRE(ons.size() == 16);
        REQUIRE(offs.size() == ons.size());
        CHECK(r.seq.pendingOffs() == 0);
        constexpr double divisors[] = {8, 6, 4, 3, 2, 1, 16, 12, 1.5};
        const auto frame = [&](std::size_t k)
        { return frameOf(0.0625) + std::llround(static_cast<double>(k) * 5512.5 / divisors[speed]); };
        for (std::size_t k = 0; k < ons.size(); ++k)
        {
            const auto& note = ons[k].e;
            CHECK(ons[k].frame == frame(k));
            CHECK(note.source == (k == 0 ? NoteSource::Sequencer : NoteSource::Retrigger));
            CHECK(note.dry);
            CHECK(note.velocity == 100);
            REQUIRE(note.locks != nullptr);
            float value = 0;
            REQUIRE(note.locks->get(static_cast<int>(LockSlot::GrainSize), value));
            CHECK(value == 37.0f);
            CHECK(note.noteId != engine::notes::kNoNote);
            CHECK(offs[k].e.noteId == note.noteId);
            CHECK(offs[k].e.dry);
            const auto end = frame(k) + 2756; // LENGTH 0.5 at 120 BPM, clamped to the next repeat
            CHECK(offs[k].frame == (k + 1 == ons.size() ? end : std::min(end, frame(k + 1))));
        }
    }
    REQUIRE(bus.undo());
    CHECK(p == before);
}

TEST_CASE("GENERATE follows the source pattern's loop and count until a switch or STOP", "[domain][generative]")
{
    Rig r;
    engine::seq::PerfStage perf;
    perf.setSequencer(&r.seq);
    r.perf = &perf;
    auto source = pattern(16, 0, {});
    source.loops.start[0] = 4;
    source.loops.length[0] = 8;
    source.loops.rate[0] = model::TrackRate::ThirtySecond;
    source.cells[0][4].trig = model::Trig::Param;
    source.setLock({4, 0, model::LockSlot::RetriggerCount, 3.0});
    source.setLock({4, 0, model::LockSlot::RetriggerSpeed, 0.0});
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.setPattern(0, 1, source);
    r.setPattern(0, 2, pattern(16, 0, {}));
    GenSpec gen;
    gen.enabled = true;
    gen.hits = 1;
    gen.length = 0;
    gen.woggle = 0;
    r.seq.setGenerative(0, 0, gen);
    r.seq.setGateSteps(0, 0, 8.0f);
    r.clock.play();
    r.runUntilPpq(3.9);
    std::array<std::int8_t, base::kTracks> sources;
    sources.fill(-1);
    sources[0] = 1;
    r.seq.setTrackSources(0, 0, sources, 4.0);
    r.runUntilPpq(5.01);
    REQUIRE(r.seq.trackSource(0) == 1);
    const auto hits = r.of(NoteKind::On, 0);
    REQUIRE(hits.size() == 5);
    CHECK(hits[1].frame == frameOf(4.0));
    CHECK(hits[2].frame == frameOf(4.0) + 689);
    CHECK(hits[3].frame == frameOf(4.0) + 1378);
    CHECK(hits[4].frame == frameOf(5.0));
    REQUIRE(perf.retrig.pending(0));
    SECTION("stop cancels repeats and releases the gated note")
    {
        r.clock.stop();
        r.run(64);
        CHECK_FALSE(perf.retrig.pending(0));
        CHECK(r.seq.pendingOffs() == 0);
        CHECK(r.of(NoteKind::On, 0).size() == hits.size());
        CHECK(r.of(NoteKind::Off, 0).size() == hits.size());
    }
    SECTION("a pattern change restores the track grid and its own repeat count")
    {
        r.sw.setUnit(engine::seq::SwitchUnit::Step);
        r.sw.request(0, 2);
        r.runUntilPpq(6.4);
        CHECK(r.timing.pattern == 2);
        const auto after = r.of(NoteKind::On, 0);
        REQUIRE(after.size() == 8);
        CHECK(after.back().frame == frameOf(5.25));
    }
    CHECK(r.seq.trackSource(0) == -1);
}

TEST_CASE("GENERATE TO STEPS bakes DRIFT into each step's OFF SET, to the nearest 1/48", "[domain][generative][drift]")
{
    for (const bool own : {false, true})
    {
        CAPTURE(own);
        edit::CommandBus bus;
        auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
        auto& p = scene.patterns[0];
        p.length = 16;
        if (own)
            p.loops.length[0] = 8; // its own grid, at 1/16
        p.cells[0][3].trig = model::Trig::Full; // a programmed step drifts too
        auto& gen = scene.tracks[0].seq.gen;
        gen.enabled = true;
        gen.hits = 5;
        gen.length = 0;
        gen.route = model::GenRoute::Add;
        gen.drift = 100;
        const auto spec = engine::seq::specFrom(gen);
        const double end = (own ? 8 : 16) * 0.25 - 0.26;
        const auto live = heard(p, spec, end);
        REQUIRE(live.size() >= 3);
        REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) > 0);
        const auto baked = heard(p, GenSpec {}, end);
        REQUIRE(baked.size() == live.size());
        // OFF SET holds 1/48 of a step: DRIFT's finer timing rounds to the nearest.
        const auto half48 = frameOf(0.25 / 96.0) + 1;
        for (std::size_t i = 0; i < live.size(); ++i)
        {
            CHECK(std::llabs(std::get<0>(baked[i]) - std::get<0>(live[i])) <= half48);
            CHECK(std::get<1>(baked[i]) == std::get<1>(live[i]));
        }
        CHECK(std::any_of(p.cells[0].begin(), p.cells[0].end(), [](const auto& c) { return c.offset != 0; }));
        // The steps now hold DRIFT, so DRIFT turns off in the same undo step: it never moves them twice.
        const auto driftNow = [&bus] { return bus.project().scenes[0].tracks[0].seq.gen.drift; };
        CHECK(driftNow() == 0);
        REQUIRE(bus.undo());
        CHECK(driftNow() == 100);
        const auto& undone = bus.project().scenes[0].patterns[0].cells[0];
        CHECK(std::all_of(undone.begin(), undone.end(), [](const auto& c) { return c.offset == 0; }));
        REQUIRE(bus.redo());
        CHECK(driftNow() == 0);
        CHECK(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) == 0);
    }
}

TEST_CASE("GROOVE prints one cycle at the live FREE tempo with no second timing shift", "[domain][generative][groove]")
{
    edit::CommandBus bus;
    auto& project = const_cast<model::Project&>(bus.project());
    project.settings.tempo = 85.0;
    auto& scene = project.scenes[0];
    auto& p = scene.patterns[0];
    p.length = 16;
    p.cells[0][3].trig = model::Trig::Full;
    p.cells[0][3].velocity = 61;
    auto& gen = scene.tracks[0].seq.gen;
    gen.enabled = gen.groove = true;
    gen.woggle = 100;
    gen.cell = 1;
    gen.drift = 7;
    gen.clock = model::GenClockMode::Free;
    gen.freeRate = 14;
    gen.seed = 7;
    const auto original = gen;
    const auto spec = engine::seq::specFrom(gen, 120.0);
    const auto live = heard(p, spec, 3.75);
    REQUIRE(live.size() == 5);
    REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}, 16, 120.0) > 0);
    CHECK(gen.woggle == 0);
    CHECK(gen.drift == 0);
    CHECK(gen.groove);
    CHECK(p.cells[0][3].velocity == 61);
    const auto baked = heard(p, engine::seq::specFrom(gen), 3.75);
    REQUIRE(baked.size() == live.size());
    for (std::size_t i = 0; i < live.size(); ++i)
    {
        CHECK(std::abs(std::get<0>(baked[i]) - std::get<0>(live[i])) <= frameOf(0.25 / 96.0) + 1);
        CHECK(std::get<1>(baked[i]) == std::get<1>(live[i]));
    }
    CHECK(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}, 16, 120.0) == 0);
    REQUIRE(bus.undo());
    CHECK(gen == original);
    CHECK(p.cells[0][0].empty());
}

TEST_CASE("WRITE STEPS prints every GROOVE style and its rolls once in every mode", "[domain][generative][groove]")
{
    struct Case
    {
        bool react;
        int style, roll;
        const char* sample;
        model::kit::Role role;
    };
    std::vector<Case> cases{{false, 1, 0, "Snare 01.wav", model::kit::Snare},
                            {true, 1, 0, "Snare 01.wav", model::kit::Snare}};
    for (int style = 0; style < static_cast<int>(model::kGenStyles.size()); ++style)
    {
        cases.push_back({true, style, 100, "Closed Hat 01.wav", model::kit::Closed});
        cases.push_back({true, style, 100, "Conga 01.wav", model::kit::Perc});
    }
    int rolled = 0;
    for (const auto& [react, style, roll, sample, role] : cases)
    {
        CAPTURE(react, style, sample);
        edit::CommandBus bus;
        auto& project = const_cast<model::Project&>(bus.project());
        auto& scene = project.scenes[0];
        auto& p = scene.patterns[0];
        p.length = 16;
        scene.tracks[0].playback.sample = sample; // no KIT role: the sample's own
        auto& gen = scene.tracks[0].seq.gen;
        gen.enabled = true;
        gen.groove = react;
        gen.hits = 16;
        gen.feel = 100;
        gen.style = style;
        gen.roll = roll;
        const auto original = gen;
        auto spec = engine::seq::specFrom(gen);
        spec.sampleRole = model::kit::detect(project, scene.tracks[0]);
        REQUIRE(spec.sampleRole == role);
        const auto live = heard(p, spec, 3.99);
        REQUIRE(live.size() >= 16);
        rolled += live.size() > 16;
        if (roll == 0)
            CHECK(std::get<1>(live[4]) > std::get<1>(live[5]));
        REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) > 0);
        CHECK(gen.feel == 100); // the written steps keep their time and level
        auto after = engine::seq::specFrom(gen);
        after.sampleRole = role;
        const auto baked = heard(p, after, 3.99);
        REQUIRE(baked.size() == live.size());
        for (std::size_t i = 0; i < live.size(); ++i)
        {
            CHECK(std::abs(std::get<0>(baked[i]) - std::get<0>(live[i])) <= frameOf(0.25 / 96.0) + 1);
            CHECK(std::get<1>(baked[i]) == std::get<1>(live[i]));
        }
        REQUIRE(bus.undo());
        CHECK(gen == original);
        CHECK(p.cells[0][0].empty());
    }
    CHECK(rolled >= 8);
}

TEST_CASE("WRITE STEPS prints the beat that plays between BEAT and MORPH TO, around the player's own steps",
          "[domain][generative][groove][beat][mine]")
{
    int written = 0;
    for (const bool mine : {false, true})
        for (const int morph : {0, 35, 60, 100})
            for (const auto role : {model::kit::Kick, model::kit::Snare, model::kit::Closed, model::kit::Perc})
                for (const int style : {1, 5, 11})
                {
                    CAPTURE(mine, morph, static_cast<int>(role), style);
                    edit::CommandBus bus;
                    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
                    auto& p = scene.patterns[0];
                    p.length = 16;
                    for (const std::size_t s : {0u, 5u, 10u})
                    {
                        p.cells[0][s].trig = model::Trig::Full;
                        p.cells[0][s].velocity = static_cast<std::uint8_t>(71 + s);
                    }
                    p.cells[0][7].trig = model::Trig::Param;
                    auto& gen = scene.tracks[0].seq.gen;
                    gen.enabled = true;
                    gen.kitRole = role;
                    gen.feel = 60;
                    gen.roll = 60;
                    gen.style = style;
                    gen.beat = 2;
                    gen.nextBeat = 4;
                    gen.morph = morph;
                    gen.mine = mine;
                    const auto original = std::make_unique<model::Pattern>(p);
                    const auto live = heard(p, engine::seq::specFrom(gen), 3.99);
                    written += domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) > 0;
                    const auto baked = heard(p, engine::seq::specFrom(gen), 3.99);
                    REQUIRE(baked.size() == live.size());
                    for (std::size_t i = 0; i < live.size(); ++i)
                    {
                        CHECK(std::abs(std::get<0>(baked[i]) - std::get<0>(live[i])) <= frameOf(0.25 / 96.0) + 1);
                        CHECK(std::get<1>(baked[i]) == std::get<1>(live[i]));
                    }
                    if (mine &&
                        morph == 0) // the player's steps are untouched. GROOVE's ghosts were printed between them
                    {
                        for (const std::size_t step : {0u, 5u, 7u, 10u})
                            CHECK(p.cells[0][step] == original->cells[0][step]);
                        CHECK((role != model::kit::Kick || live.size() == 3));
                    }
                }
    CHECK(written >= 70);
}

TEST_CASE("A kit that starts to groove takes the player's steps, and gives them back untouched",
          "[domain][generative][mine]")
{
    using Id = params::ParamId;
    edit::CommandBus bus;
    auto& tracks = const_cast<model::Project&>(bus.project()).scenes[0].tracks;
    const auto track = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
    const auto value = [](const std::vector<domain::GenerateEdit>& edits, int lane, Id id)
    {
        int found = -1;
        for (const auto& e : edits)
            if (e.track.track.value() == lane && e.id == id)
                found = e.value;
        return found;
    };
    auto& gen = tracks[0].seq.gen;
    gen.enabled = tracks[1].seq.gen.enabled = true;
    auto edits = domain::kitStyleEdits(bus.project(), track, 11);
    for (const int lane : {0, 1})
    {
        CHECK(value(edits, lane, Id::SeqGenMine) == 1);
        CHECK(value(edits, lane, Id::SeqGenFeel) == model::kGenFeelStart);
        CHECK(value(edits, lane, Id::SeqGenStyle) == 11);
    }
    CHECK(value(edits, 2, Id::SeqGenMine) == -1); // it does not generate

    // An older kit that grooves already keeps MY PARTS as it was: OFF.
    for (const std::size_t lane : {0u, 1u})
    {
        tracks[lane].seq.gen.feel = 40;
        tracks[lane].seq.gen.style = 3;
    }
    edits = domain::kitStyleEdits(bus.project(), track, 11);
    CHECK(value(edits, 0, Id::SeqGenMine) == -1);
    CHECK(value(edits, 0, Id::SeqGenStyle) == 11);

    // Back to ORIGINAL takes it off with the GROOVE it came with.
    gen.feel = model::kGenFeelStart;
    gen.roll = model::kGenRollStart;
    gen.mine = true;
    edits = domain::kitStyleEdits(bus.project(), track, 0);
    CHECK(value(edits, 0, Id::SeqGenMine) == 0);
    CHECK(value(edits, 0, Id::SeqGenFeel) == 0);
    CHECK(value(edits, 0, Id::SeqGenRoll) == 0);

    // A knob somebody has turned since stays, whatever the other one does.
    gen.feel = 80;
    edits = domain::kitStyleEdits(bus.project(), track, 0);
    CHECK(value(edits, 0, Id::SeqGenFeel) == -1);
    CHECK(value(edits, 0, Id::SeqGenMine) == -1);
    CHECK(value(edits, 0, Id::SeqGenRoll) == 0);
    gen.feel = model::kGenFeelStart;
    gen.roll = 70;
    edits = domain::kitStyleEdits(bus.project(), track, 0);
    CHECK(value(edits, 0, Id::SeqGenFeel) == 0);
    CHECK(value(edits, 0, Id::SeqGenRoll) == -1);

    // ORIGINAL on a track that never had a generator takes nothing over from the kit beside it.
    const auto used = gen;
    gen = {};
    REQUIRE_FALSE(domain::firstGenerateEdits(bus.project(), track).empty());
    edits = domain::kitStyleEdits(bus.project(), track, 0);
    for (const auto id : {Id::SeqGenFeel, Id::SeqGenRoll, Id::SeqGenBeat, Id::SeqGenMorph, Id::SeqGenMine})
        CHECK(value(edits, 0, id) == -1);
    CHECK(value(edits, 1, Id::SeqGenStyle) == 0); // the kit goes back to it
    gen = used;

    // A new track joins the kit's beats, wherever MORPH stands.
    auto& kit = tracks[1].seq.gen;
    kit.beat = 2;
    kit.nextBeat = 5;
    kit.morph = 40;
    kit.travel = 3;
    kit.mine = true;
    gen = {};
    edits = domain::firstGenerateEdits(bus.project(), track);
    CHECK(value(edits, 0, Id::SeqGenBeat) == 2);
    CHECK(value(edits, 0, Id::SeqGenNextBeat) == 5);
    CHECK(value(edits, 0, Id::SeqGenMorph) == 40);
    CHECK(value(edits, 0, Id::SeqGenTravel) == 3);
    CHECK(value(edits, 0, Id::SeqGenMine) == 1);

    // BEAT on a kit whose GROOVE is off brings it up, for all or for one part.
    gen.enabled = true;
    gen.style = 11;
    gen.kitRole = model::kit::Kick;
    kit = gen;
    kit.kitRole = model::kit::Snare;
    tracks[2].seq.gen = kit;
    tracks[2].seq.gen.kitRole = model::kit::Clap;
    auto beat = domain::kitBeatEdits(bus.project(), track, Id::SeqGenBeat, 3, false);
    CHECK(beat.kit.size() == 3);
    CHECK(beat.first.size() == 3);
    CHECK(value(beat.first, 2, Id::SeqGenFeel) == model::kGenFeelStart);
    beat = domain::kitBeatEdits(bus.project(), track, Id::SeqGenBeat, 3, true);
    REQUIRE(beat.kit.size() == 1);
    CHECK(value(beat.kit, 0, Id::SeqGenBeat) == 3);
    const auto snare = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{1});
    beat = domain::kitBeatEdits(bus.project(), snare, Id::SeqGenBeat, 3, true); // snare and clap are one part
    CHECK(value(beat.kit, 0, Id::SeqGenBeat) == -1);
    CHECK(value(beat.kit, 1, Id::SeqGenBeat) == 3);
    CHECK(value(beat.kit, 2, Id::SeqGenBeat) == 3);
    CHECK(domain::kitSectionName(bus.project(), tracks[2]) == "SNARE + CLAP");
}

TEST_CASE("WRITE STEPS keeps a linked snare's soft answers and backbeat", "[domain][generative][groove]")
{
    edit::CommandBus bus;
    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    auto& pat = scene.patterns[0];
    pat.length = 16;
    auto& g = scene.tracks[0].seq.gen;
    g.enabled = g.groove = true;
    g.kitRole = model::kit::Snare;
    g.seed = 3;
    g.activity = 75;
    g.woggle = 74;
    const auto notes = heard(pat, engine::seq::specFrom(g), 3.99);
    REQUIRE(notes.size() == 4);
    REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) == 4);
    const auto printed = heard(pat, {}, 3.99);
    REQUIRE(printed.size() == notes.size());
    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        const auto velocity = std::get<1>(notes[i]);
        CHECK((i == 0 || i == 3 ? velocity > 100 : velocity < 55));
        CHECK(std::get<1>(printed[i]) == velocity);
        // Live timing rounds to the nearest 1/48 sixteenth when printed.
        CHECK(std::abs(std::get<0>(printed[i]) - std::get<0>(notes[i])) <= frameOf(0.25 / 96) + 1);
    }
}

TEST_CASE("FUNKY ROLL prints the sounding counts and rates and respects manual overrides", "[domain][generative]")
{
    using model::LockSlot;
    for (const auto rate : {model::TrackRate::Sixteenth, model::TrackRate::ThirtySecond})
    {
        edit::CommandBus bus;
        auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
        auto& p = scene.patterns[0];
        p.length = 16;
        p.loops.rate[0] = rate;
        auto& gen = scene.tracks[0].seq.gen;
        gen.enabled = gen.groove = true;
        gen.hits = 16;
        gen.seed = 3;
        gen.roll = 100;
        p.cells[0][3].trig = model::Trig::Param;
        p.cells[0][7].retrig = 1;
        p.setLock({11, 0, LockSlot::RetriggerCount, 2.0});
        p.setLock({15, 0, LockSlot::RetriggerSpeed, 6.0});
        const auto spec = engine::seq::specFrom(gen);
        const double end = 16 * model::trackloop::quartersPerStep(rate) - 0.01;
        const auto live = heard(p, spec, end);
        REQUIRE(count(live, NoteSource::Retrigger) > 1);
        REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) == 16);
        CHECK(heard(p, {}, end) == live);
        CHECK(p.lock(7, 0, LockSlot::RetriggerCount) == nullptr);
        CHECK(p.lock(7, 0, LockSlot::RetriggerSpeed) == nullptr);
        CHECK(p.lock(11, 0, LockSlot::RetriggerSpeed) == nullptr);
        CHECK(p.lock(11, 0, LockSlot::RetriggerCount)->value == 2.0);
        CHECK(p.lock(15, 0, LockSlot::RetriggerSpeed)->value == 6.0);
        REQUIRE(bus.undo());
        CHECK(heard(p, engine::seq::specFrom(gen), end) == live);
    }
}

TEST_CASE("direction: a roll preview follows the matching peer on its return", "[domain][polymeter][roll]")
{
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    auto& p = scene.patterns[0];
    p.length = 16;
    auto& gen = scene.tracks[0].seq.gen;
    gen.enabled = gen.groove = true;
    gen.hits = 16;
    gen.roll = 100;
    p.cells[1][3].trig = model::Trig::Full;
    const auto at = [&](int k) {
        const domain::GenerateContext kit(*project, {0, 0, 0}, 120);
        return kit.rolls({.starts = 1}, {k * 24}, 16, k % 16).here;
    };
    p.loops.direction[1] = model::TrackDirection::PingPong;
    CHECK(at(3) == 1);
    CHECK(at(19) == 0);
    CHECK(at(28) == 1);
    p.loops.length[1] = 8;
    CHECK(at(3) == 0);
}

TEST_CASE("FUNKY ROLL phrases around other parts and keeps its articulation when printed", "[domain][generative][roll]")
{
    namespace rt = base::retrig;
    using model::LockSlot;
    edit::CommandBus bus;
    auto& project = const_cast<model::Project&>(bus.project());
    auto& scene = project.scenes[0];
    auto& pat = scene.patterns[0];
    pat.length = 16;
    auto& gen = scene.tracks[0].seq.gen;
    gen.enabled = gen.groove = true;
    gen.hits = 16;
    gen.seed = 1;
    gen.roll = 100;
    const auto at = [&](int phase) {
        const domain::GenerateContext kit(project, {0, 0, 0}, 120);
        const auto parts = kit.rolls({.starts = 1}, {phase * 24}, 16, phase);
        return decide(engine::seq::specFrom(gen), false, phase, 16, engine::seq::GenClock{phase * 24}, 0, 1, nullptr, parts);
    };
    // A busy sixteenth rhythm gets one reply in each beat. Leave room for the backbeat.
    CHECK(at(0).ratchet == 0);
    CHECK(at(2).ratchet == 0);
    CHECK(at(3).rollShape == rt::Pickup);
    CHECK(at(6).ratchet >= 2);
    CHECK(at(7).ratchet == 0);
    pat.cells[1][3].trig = model::Trig::Full;
    pat.cells[1][4].trig = model::Trig::Full;
    CHECK(at(3).rollShape == rt::Ghost);
    CHECK(at(3).rollSpeed == 3);
    pat.loops.rate[1] = model::TrackRate::Eighth;
    CHECK(at(3).rollShape == rt::Pickup);
    pat.loops.rate[1] = model::TrackRate::Sixteenth;
    project.settings.swing = model::musictime::kMaxSwing;
    CHECK(at(3).rollSpeed != 3);
    project.settings.swing = 0;
    const auto live = heard(pat, engine::seq::specFrom(gen), 3.99);
    REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.starts = 1}) == 16);
    const auto* speed = pat.lock(3, 0, LockSlot::RetriggerSpeed);
    REQUIRE(speed != nullptr);
    CHECK(speed->rollShape == rt::Ghost);
    CHECK(heard(pat, {}, 3.99) == live);
    REQUIRE(bus.undo());
    CHECK(heard(pat, engine::seq::specFrom(gen), 3.99) == live);
}

TEST_CASE("Linked SON and GHOST share the counts as FUNKY ROLL rises", "[domain][generative][roll]")
{
    edit::CommandBus bus;
    auto& project = const_cast<model::Project&>(bus.project());
    auto& scene = project.scenes[0];
    scene.patterns[0].length = 16;
    for (int i = 0; i < 4; ++i)
    {
        auto& gen = scene.tracks[static_cast<std::size_t>(i)].seq.gen;
        gen.enabled = gen.groove = true;
        gen.seed = 1;
        gen.cell = i == 0 ? 11 : i == 1 ? 12 : 1;
        gen.part = i == 3 ? model::GenPart::Ghost : model::GenPart::Body;
        gen.woggle = i < 2 ? 0 : 45;
        gen.rate = 2;
    }
    int previous = 0;
    for (const int amount : {25, 45, 65, 85, 100})
    {
        scene.tracks[2].seq.gen.roll = scene.tracks[3].seq.gen.roll = amount;
        int repeats = 0;
        for (int beat = 0; beat < 16; ++beat)
        {
            int rolled = 0;
            for (int i = 0; i < 4; ++i)
                for (const int t : {2, 3})
                {
                    const int k = beat * 4 + i;
                    const domain::GenerateContext kit(project, {0, 0, t}, 120);
                    const auto parts = kit.rolls({.starts = 1}, {k * 24}, 16, k % 16);
                    const auto spec = engine::seq::specFrom(scene.tracks[static_cast<std::size_t>(t)].seq.gen);
                    const auto d = decide(spec, false, k % 16, 16, engine::seq::GenClock{k * 24}, 0, 1, nullptr, parts);
                    if (d.ratchet < 2)
                        continue;
                    CHECK(i > 0);
                    if (d.ratchet == 4)
                        CHECK(k % 32 == 31);
                    ++rolled;
                    repeats += d.ratchet - 1;
                }
            CHECK(rolled <= 1);
        }
        CHECK(repeats > previous);
        previous = repeats;
    }
}

TEST_CASE("FUNKY ROLL follows swing across odd track loops in playback and WRITE STEPS", "[domain][generative][roll]")
{
    edit::CommandBus bus;
    auto& project = const_cast<model::Project&>(bus.project());
    project.settings.swing = model::musictime::kMaxSwing;
    auto& scene = project.scenes[0];
    auto& pat = scene.patterns[0];
    pat.length = 16;
    pat.loops.length[0] = 9;
    pat.loops.reset = model::PhaseReset::Free;
    auto& gen = scene.tracks[0].seq.gen;
    gen.enabled = gen.groove = true;
    gen.hits = 16;
    gen.seed = 4;
    gen.roll = 100;

    // On pass two, loop step 6 lands on grid point 15. Only a quarter step remains before point 16.
    Rig rig;
    engine::seq::PerfStage perf;
    perf.setSequencer(&rig.seq);
    rig.perf = &perf;
    rig.setPattern(0, 0, pat);
    rig.seq.setGenerative(0, 0, engine::seq::specFrom(gen));
    rig.seq.setSwing(project.settings.swing);
    rig.clock.play();
    rig.runUntilPpq(4.1);
    const auto before = frameOf(15.75 * 0.25);
    const auto end = frameOf(4.0);
    std::vector<std::int64_t> repeats;
    for (const auto& h : rig.of(NoteKind::On, 0))
        if (h.frame > before && h.frame < end)
            repeats.push_back(h.frame);
    REQUIRE(repeats.size() == 2);
    REQUIRE(domain::writeGenerative(bus, {0, 0, 0}, {.heard = 3.95, .starts = 1}) == 9);
    const auto* speed = pat.lock(6, 0, model::LockSlot::RetriggerSpeed);
    REQUIRE(speed != nullptr);
    REQUIRE(speed->rollShape == base::retrig::Answer);
    const double divisor = base::retrig::divisor(static_cast<int>(speed->value));
    for (int k = 1; k <= 2; ++k)
    {
        const auto stroke = base::retrig::stroke(speed->rollShape, k);
        const auto offset = std::llround(0.25 * 22050.0 * stroke.time / (100 * divisor));
        CHECK(repeats[static_cast<std::size_t>(k - 1)] == before + offset);
    }
}

TEST_CASE("The preview and WRITE STEPS know a groove's other voices by their samples", "[domain][generative][groove]")
{
    using namespace model::kit;
    auto project = model::newProject();
    project->samples.push_back({"h1", "$Lib/CH_01.wav", "CH_01", {}});
    project->samples.push_back({"h2", "$Lib/Perc_02.wav", "Perc_02", {}});
    auto& scene = project->scenes[0];
    auto& pat = scene.patterns[0];
    for (std::size_t i = 0; i < 2; ++i)
    {
        scene.tracks[i].playback.sample = i ? "h2" : "h1";
        auto& g = scene.tracks[i].seq.gen;
        // FIXED: neither answers the other, but GROOVE still shares out the rolls.
        g.enabled = g.fixed = g.groove = true;
        g.style = 1;
        g.feel = 60;
        g.roll = 50;
    }
    REQUIRE(detect(*project, scene.tracks[1]) == Perc);
    const domain::GenerateContext context(*project, {0, 0, 0}, 120.0, base::kStepsPerPattern);
    CHECK(context.tracks[0].sampleRole == Closed);
    CHECK(context.tracks[1].sampleRole == Perc);
    // At GROOVE 0 it asks nobody, as before.
    scene.tracks[0].seq.gen.feel = scene.tracks[1].seq.gen.feel = 0;
    const domain::GenerateContext plain(*project, {0, 0, 0}, 120.0, base::kStepsPerPattern);
    CHECK(plain.tracks[1].sampleRole == Off);

    // A frozen generator plays its take: the kit does not take it for a part somebody wrote.
    scene.tracks[0].seq.gen.feel = 60;
    scene.tracks[0].seq.gen.mine = true;
    pat.cells[0][0].trig = model::Trig::Full;
    CHECK(domain::GenerateContext(*project, {0, 0, 0}, 120.0, base::kStepsPerPattern).steps.any[0] != 0);
    pat.midiFxOff[0] = pat.printedGenerator[0] = true;
    CHECK(domain::GenerateContext(*project, {0, 0, 1}, 120.0, base::kStepsPerPattern).steps.any[0] == 0);
}
