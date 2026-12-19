// GENERATE live: a knob turned while the pattern plays (DRIFT, SMOOTH, WOGGLE with FREE SLIDE) moves notes that a block
// has already seen ahead. Each note still sounds exactly once: none is dropped, none plays twice.
#include "SeqRig.h"
#include "engine/mix/Mixer.h"

#include "engine/seq/Generative.h"
#include "model/Generative.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

using namespace seqtest;
using engine::seq::GenSpec;

namespace
{
struct Count
{
    int missing = 0, doubled = 0, notes = 0;
};

// Runs track 1 to `untilPpq`, calling `turn` before every block, and counts its notes in windows of `every` steps
// centred on each place a hit is due (one note per window when nothing is lost or repeated).
Count play(GenSpec g, int every, double untilPpq, const std::function<void(GenSpec&, int)>& turn,
           model::TrackRate rate = model::TrackRate::Sixteenth)
{
    Rig r;
    auto p = pattern(16, 0, {});
    p.loops.rate[0] = rate;
    r.setPattern(0, 0, p);
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    int block = 0;
    while (r.clock.ppqAt(r.clock.block) < untilPpq)
    {
        turn(g, block++);
        r.seq.setGenerative(0, 0, g);
        r.step();
    }
    const double step = rate == model::TrackRate::Eighth ? 0.5 : 0.25;
    std::map<long long, int> inWindow;
    Count c;
    for (const auto& h : r.of(NoteKind::On, 0))
    {
        if (h.e.source != NoteSource::Sequencer)
            continue;
        const double steps = static_cast<double>(h.frame) * r.clock.ppqPerFrame() / step;
        ++inWindow[static_cast<long long>(std::floor((steps + every / 2.0) / every))];
        ++c.notes;
    }
    const auto last = static_cast<long long>(untilPpq / step / every) - 2;
    for (long long w = 1; w <= last; ++w)
    {
        const int n = inWindow.count(w) != 0 ? inWindow[w] : 0;
        c.missing += n == 0 ? 1 : 0;
        c.doubled += n > 1 ? 1 : 0;
    }
    return c;
}

GenSpec fourOnFloor()
{
    GenSpec g;
    g.enabled = true;
    g.hits = 4;
    g.length = 16;
    g.woggle = 0;
    g.rate = 0;
    g.smooth = 0;
    g.disturb = 0;
    g.seed = 3;
    return g;
}

std::uint8_t triangle(int at, int period)
{
    const int v = at % (2 * period);
    return static_cast<std::uint8_t>(v < period ? v : 2 * period - v);
}
} // namespace

TEST_CASE("GENERATE: turning DRIFT while it plays neither drops nor repeats a note", "[seq][generative][live]")
{
    for (const auto rate : {model::TrackRate::Sixteenth, model::TrackRate::Eighth})
    {
        CAPTURE(static_cast<int>(rate));
        auto g = fourOnFloor();
        const auto none = [](GenSpec&, int) {};
        for (const int drift : {0, 100})
        {
            g.drift = static_cast<std::uint8_t>(drift);
            const auto c = play(g, 4, 64.0, none, rate);
            CHECK(c.missing == 0);
            CHECK(c.doubled == 0);
        }
        g.drift = 100;
        const std::pair<const char*, std::function<void(GenSpec&, int)>> turns[] = {
            {"DRIFT swept one unit a block", [](GenSpec& s, int b) { s.drift = triangle(b, 100); }},
            {"DRIFT swept one unit every 4 blocks", [](GenSpec& s, int b) { s.drift = triangle(b / 4, 100); }},
            {"DRIFT switched 0 / 100", [](GenSpec& s, int b) { s.drift = (b / 7) % 2 != 0 ? 100 : 0; }},
            {"DRIFT switched 0 / 1", [](GenSpec& s, int b) { s.drift = (b / 7) % 2 != 0 ? 1 : 0; }},
            {"SMOOTH swept at DRIFT 100", [](GenSpec& s, int b) {
                 s.smooth = static_cast<std::uint8_t>((b / 3) % 101);
                 s.rate = 2;
             }},
            {"CLOCK switched SYNC / FREE at DRIFT 100", [](GenSpec& s, int b) {
                 s.smooth = 35;
                 s.clock = static_cast<std::uint8_t>((b / 9) % 2);
             }},
            {"FREE RATE swept at DRIFT 100", [](GenSpec& s, int b) {
                 s.smooth = 35;
                 s.clock = static_cast<std::uint8_t>(model::GenClockMode::Free);
                 s.freeRate = triangle(b / 2, 23);
             }},
        };
        for (const auto& [name, turn] : turns)
        {
            CAPTURE(name);
            const auto c = play(g, 4, 64.0, turn, rate);
            CHECK(c.missing == 0);
            CHECK(c.doubled == 0);
        }
    }
}

TEST_CASE("GENERATE: turning WOGGLE with FREE SLIDE neither drops nor repeats a hit", "[seq][generative][live]")
{
    GenSpec g;
    g.enabled = true;
    g.hits = 1;
    g.length = 16;
    g.rate = 0;
    g.smooth = 0;
    g.disturb = 0;
    g.seed = 3;
    g.dest = engine::seq::kGenToSlide;
    g.slide = 1;
    g.woggle = 50;
    for (const int every : {1, 8})
    {
        CAPTURE(every);
        const auto c = play(g, 16, 128.0, [every](GenSpec& s, int b) { s.woggle = triangle(b / every, 100); });
        CHECK(c.missing == 0);
        CHECK(c.doubled == 0);
    }
    g.slide = 0; // GRID: whole steps
    const auto c = play(g, 16, 128.0, [](GenSpec& s, int b) { s.woggle = triangle(b, 100); });
    CHECK(c.missing == 0);
    CHECK(c.doubled == 0);
}

TEST_CASE("GENERATE: a new PLAY hears every step again", "[seq][generative][live]")
{
    auto g = fourOnFloor();
    g.drift = 100;
    g.smooth = 35;
    g.rate = 2;
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    r.runUntilPpq(8.0);
    const auto first = r.of(NoteKind::On, 0).size();
    r.clock.stop();
    r.run(4);
    r.clock.play();
    r.runUntilPpq(8.0);
    const auto both = r.of(NoteKind::On, 0).size();
    CHECK(first >= 7);
    CHECK(both == 2 * first); // SEED 3 repeats from every PLAY
}

TEST_CASE("GENERATE: a tempo change under CLOCK FREE neither drops nor repeats a note", "[seq][generative][live]")
{
    auto g = fourOnFloor();
    g.drift = 100;
    g.smooth = 35;
    g.clock = static_cast<std::uint8_t>(model::GenClockMode::Free);
    g.freeRate = 13; // 2 Hz
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    // 4 bars at each tempo, every one re-timing FREE RATE's period: a hit every quarter, 16 a tempo. Each note is
    // placed by the quarter of the block it sounded in.
    std::vector<double> quarters;
    double until = 0.0;
    for (const double bpm : {120.0, 97.0, 141.0, 120.0})
    {
        r.clock.setTempo(bpm);
        until += 16.0;
        while (r.clock.ppqAt(r.clock.block) < until)
        {
            const double at = r.clock.ppqAt(r.clock.block);
            const auto before = r.of(NoteKind::On, 0).size();
            r.step();
            for (auto n = r.of(NoteKind::On, 0).size(); n > before; --n)
                quarters.push_back(std::round(at));
        }
    }
    // Each quarter's hit plays once, half a step either side of it at most
    std::sort(quarters.begin(), quarters.end());
    CHECK(quarters.size() >= 63);
    CHECK(quarters.size() <= 65);
    CHECK(std::adjacent_find(quarters.begin(), quarters.end()) == quarters.end());
}

TEST_CASE("GROOVE plays all tracks once per grid point at maximum swing", "[seq][generative][groove]")
{
    Rig r;
    auto p = pattern(16, 0, {});
    auto g = fourOnFloor();
    g.groove = true;
    g.hits = 16;
    g.woggle = 100;
    g.dest |= engine::seq::kGenToSlide;
    g.slide = 1;
    for (int t = 0; t < base::kTracks; ++t)
    {
        p.loops.rate[static_cast<std::size_t>(t)] = model::trackloop::rateOf(t % model::trackloop::kRates);
        g.seed = static_cast<std::uint8_t>(t + 1);
        r.seq.setGenerative(0, t, g);
    }
    r.setPattern(0, 0, p);
    r.seq.setSwing(model::musictime::kMaxSwing);
    r.clock.setTempo(300);
    r.clock.play();
    r.runUntilPpq(16.1);
    for (int t = 0; t < base::kTracks; ++t)
    {
        CAPTURE(t);
        const auto rate = p.loops.rate[static_cast<std::size_t>(t)];
        const double step = model::trackloop::quartersPerStep(rate);
        const auto notes = r.of(NoteKind::On, t);
        const auto count = static_cast<std::size_t>(std::lround(16 / step));
        REQUIRE(notes.size() == count + 1);
        g.seed = static_cast<std::uint8_t>(t + 1);
        for (std::size_t k = 0; k <= count; ++k)
        {
            const double grid = static_cast<double>(k) * step;
            const auto d = engine::seq::decide(g, false, static_cast<int>(k % 16), 16,
                                                engine::seq::GenClock::at(grid, step), 0, 0);
            const double swing = k % 2 != 0 && ! model::trackloop::triplet(rate) ? 0.75 : 0.0;
            const double q = grid + (swing + static_cast<double>(d.drift) / engine::seq::kGenDriftUnits) * step;
            CHECK(std::abs(notes[k].frame - frameOf(q, 300)) <= 1);
            CHECK(notes[k].e.velocity == d.velocity);
        }
    }
    CHECK(r.seq.routerDropped() == 0);
    CHECK(r.router.dropped() == 0);
}

TEST_CASE("GROOVE keeps every hit during live depth sweeps", "[seq][generative][groove]")
{
    auto g = fourOnFloor();
    g.groove = true;
    g.hits = 16;
    for (auto rate : {model::TrackRate::Sixteenth, model::TrackRate::Eighth})
    {
        const auto c = play(g, 1, 16.0, [](GenSpec& s, int b) {
            s.woggle = b % 7 == 0 ? 0 : triangle(b, 100);
        }, rate);
        CHECK(c.missing == 0);
        CHECK(c.doubled == 0);
    }
}

TEST_CASE("Changing GROOVE during a slide keeps each source hit exactly once", "[generative][live]")
{
    auto g = fourOnFloor();
    g.hits = 1;
    g.woggle = 75;
    g.dest = engine::seq::kGenToSlide;
    for (const auto rate : {model::TrackRate::Sixteenth, model::TrackRate::Eighth})
        for (const int slide : {0, 1})
            for (const int every : {1, 100, 317})
            {
                CAPTURE(static_cast<int>(rate), slide, every);
                g.slide = static_cast<std::uint8_t>(slide);
                const auto c = play(g, 16, 128.0, [every](GenSpec& s, int b) { s.groove = (b / every) % 2 != 0; }, rate);
                CHECK(c.missing == 0);
                CHECK(c.doubled == 0);
            }
}

TEST_CASE("FUNKY ROLL listens to the live mixer at the hit, after the swing lookahead", "[generative][live][roll]")
{
    namespace rt = base::retrig;
    Rig r;
    auto mixer = std::make_unique<engine::mix::Mixer>();
    mixer->prepare(44100, engine::kBlockFrames);
    r.router.attach(nullptr, mixer.get());
    auto p = pattern(16, 1, {3, 4});
    GenSpec g;
    g.enabled = g.groove = true;
    g.hits = 16;
    g.seed = 1;
    g.woggle = 1;
    g.roll = 100;
    r.seq.setGenerative(0, 0, g);
    r.seq.setSwing(150);
    int expected = rt::Pickup;
    SECTION("track mute after the point was seen")
    {
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(0.80);
        auto strip = mixer->strip(0, 1);
        strip.mute = true;
        mixer->setStrip(0, 1, strip, 0);
    }
    SECTION("STOP STEPS")
    {
        r.setPattern(0, 0, p);
        r.clock.play();
        auto strip = mixer->strip(0, 1);
        strip.stopSteps = strip.mute = true;
        mixer->setStrip(0, 1, strip, 0);
    }
    SECTION("pattern mute") { r.setPattern(0, 0, p); r.clock.play(); mixer->setPatternMuteSolo(2, 0); }
    SECTION("solo") { r.setPattern(0, 0, p); r.clock.play(); mixer->setPatternMuteSolo(0, 1); }
    SECTION("unmute before it sounds")
    {
        r.setPattern(0, 0, p);
        r.clock.play();
        mixer->setPatternMuteSolo(2, 0);
        r.runUntilPpq(0.80);
        mixer->setPatternMuteSolo(0, 0);
        expected = rt::Ghost;
    }
    SECTION("a silent step does not claim an accent")
    {
        p.setLock({3, 1, model::LockSlot::Mute, 1.0});
        r.setPattern(0, 0, p);
        r.clock.play();
    }
    // Stop before the block containing the next beat's downbeat.
    r.runUntilPpq(0.99);
    const auto notes = r.of(NoteKind::On, 0);
    REQUIRE(notes.size() == 4);
    CHECK(notes.back().e.rollShape == expected);
}

TEST_CASE("FUNKY ROLL shares the exact probability draw and condition of a competing generator",
          "[generative][live][roll]")
{
    for (const auto rate : {model::TrackRate::Sixteenth, model::TrackRate::ThirtySecond})
    {
        Rig r;
        auto p = pattern(16, 0, {});
        p.loops.rate[0] = p.loops.rate[1] = rate;
        const auto pickup = static_cast<std::uint8_t>(rate == model::TrackRate::Sixteenth ? 3 : 7);
        p.setLock({pickup, 0, model::LockSlot::Probability, 50});
        p.setLock({pickup, 0, model::LockSlot::Condition, 3});
        GenSpec g;
        g.enabled = g.groove = true;
        g.hits = 16;
        g.roll = 100;
        g.seed = 1;
        r.seq.setGenerative(0, 0, g);
        r.seq.setGenerative(0, 1, g);
        r.seq.setTrackProbability(0, 0, 0);
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(64);
        const auto a = r.of(NoteKind::On, 0);
        const auto b = r.of(NoteKind::On, 1);
        int wins = 0, losses = 0;
        for (std::size_t k = pickup; k < b.size(); k += 16)
        {
            const bool plays = std::any_of(a.begin(), a.end(), [&](const Hit& h) { return h.frame == b[k].frame; });
            if (plays)
                ++wins;
            else
                ++losses;
            CHECK((b[k].e.ratchet >= 2) == ! plays);
        }
        CHECK(wins > 0);
        CHECK(losses > 0);
        CHECK(r.seq.chanceSkipped() > 0);
    }
}

TEST_CASE("A muted lead gives the other generator the roll and a mid-roll mute stops the tail",
          "[generative][live][roll]")
{
    Rig r;
    engine::seq::PerfStage perf;
    r.perf = &perf;
    perf.setSequencer(&r.seq);
    auto mixer = std::make_unique<engine::mix::Mixer>();
    mixer->prepare(44100, engine::kBlockFrames);
    r.router.attach(nullptr, mixer.get());
    r.setPattern(0, 0, pattern(16, 0, {}));
    GenSpec g;
    g.enabled = g.groove = true;
    g.hits = 16;
    g.seed = 1;
    g.roll = 100;
    for (int t : {0, 1})
        r.seq.setGenerative(0, t, g);
    mixer->setPatternMuteSolo(1, 0);
    r.clock.play();
    r.runUntilPpq(0.765);
    REQUIRE(r.of(NoteKind::On, 1).back().e.ratchet == 3);
    REQUIRE(r.of(NoteKind::On, 0).back().e.ratchet == 0);
    auto strip = mixer->strip(0, 1);
    strip.stopSteps = strip.mute = true;
    mixer->setStrip(0, 1, strip, 0);
    r.runUntilPpq(0.99);
    CHECK(r.of(NoteKind::On, 1).size() == 4);
}

TEST_CASE("A linked part makes room for handwritten hits, including mutes after lookahead", "[generative][kit][live]")
{
    Rig r;
    auto mixer = std::make_unique<engine::mix::Mixer>();
    mixer->prepare(44100, engine::kBlockFrames);
    r.router.attach(nullptr, mixer.get());
    auto p = pattern(16, 1, {3, 6, 11, 13}, 113);
    GenSpec g;
    g.enabled = g.groove = true;
    g.role = model::kit::Perc;
    g.woggle = 1;
    r.seq.setSwing(150);
    bool space = false, mute = false;
    SECTION("handwritten hits have priority") {}
    SECTION("muting the peer frees up the conga") { space = mute = true; }
    SECTION("the peer lost its probability draw") { r.seq.setTrackProbability(0, 1, 0); space = true; }
    SECTION("silent notes leave space")
    {
        p.setLock({3, 1, model::LockSlot::Velocity, 0});
        space = true;
    }
    SECTION("PARAM is silent") { p.cells[1][3].trig = model::Trig::Param; space = true; }
    SECTION("a muted step is silent") { p.setLock({3, 1, model::LockSlot::Mute, 1}); space = true; }
    SECTION("a locked count is intentional") { p.setLock({3, 0, model::LockSlot::RetriggerCount, 1}); space = true; }
    r.seq.setGenerative(0, 0, g);
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(0.80);
    if (mute)
        mixer->setPatternMuteSolo(2, 0);
    r.runUntilPpq(0.99);
    const auto notes = r.of(NoteKind::On, 0);
    REQUIRE_FALSE(notes.empty());
    CHECK((notes.back().frame >= frameOf(0.80)) == space);
    if (! space)
    {
        REQUIRE(notes.size() == 1);
        CHECK(notes.front().e.velocity < 90); // quiet pickup on the preceding offbeat
    }
}

TEST_CASE("Live hats cover only the open hits that actually miss, even with rolls off", "[generative][kit][live]")
{
    for (bool reverse : {false, true})
    {
        Rig r;
        const int open = reverse ? 1 : 0;
        const int closed = 1 - open;
        auto p = pattern(16, 0, {});
        GenSpec g;
        g.enabled = true;
        g.role = model::kit::Closed;
        r.seq.setGenerative(0, closed, g);
        g.role = model::kit::Open;
        r.seq.setGenerative(0, open, g);
        r.seq.setTrackProbability(0, open, 50);
        p.setLock({14, static_cast<std::uint8_t>(open), model::LockSlot::Probability, 100});
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(63.99);
        const auto a = r.of(NoteKind::On, open), b = r.of(NoteKind::On, closed);
        REQUIRE(a.size() > 16);
        REQUIRE(a.size() < 32);
        CHECK(a.size() + b.size() == 128);
        for (const auto& h : a)
            CHECK(std::none_of(b.begin(), b.end(), [&](const Hit& c) { return c.frame == h.frame; }));
        CHECK(r.seq.chanceSkipped() == 32 - a.size());
    }
}

TEST_CASE("A programmed snare gets a quiet clap reply instead of doubling", "[generative][kit][live]")
{
    Rig r;
    GenSpec g;
    g.enabled = true;
    g.role = model::kit::Clap;
    r.seq.setGenerative(0, 0, g);
    GenSpec hand;
    hand.sampleRole = model::kit::Snare;
    r.seq.setGenerative(0, 1, hand);
    auto p = pattern(16, 1, {4, 12}, 121);
    bool printed = false;
    SECTION("fresh reply") {}
    SECTION("written reply supplies its own velocity")
    {
        p.cells[0][5].trig = model::Trig::Full;
        p.cells[0][5].velocity = 67;
        printed = true;
    }
    p.setLock({12, 1, model::LockSlot::Probability, 0});
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(3.99);
    const auto clap = r.of(NoteKind::On, 0);
    REQUIRE(clap.size() == 2);
    CHECK(std::abs(clap.front().frame - frameOf(1.25)) <= 1);
    CHECK(clap.front().e.velocity == (printed ? 67 : 74));
    CHECK(clap.front().e.velocity < clap.back().e.velocity);
    CHECK(std::abs(clap.back().frame - frameOf(3.0)) <= 1);
    REQUIRE(r.of(NoteKind::On, 1).size() == 1);
    CHECK(r.of(NoteKind::On, 1).front().e.velocity == 121);
}

TEST_CASE("A steady handwritten hat carries quiet percussion without losing its own hits", "[generative][kit][live]")
{
    Rig r;
    GenSpec g;
    g.enabled = true;
    g.role = model::kit::Perc;
    r.seq.setGenerative(0, 0, g);
    GenSpec hat;
    hat.sampleRole = model::kit::Closed;
    r.seq.setGenerative(0, 1, hat);
    r.setPattern(0, 0, pattern(16, 1, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, 108));
    r.clock.play();
    r.runUntilPpq(3.99);
    const auto part = r.of(NoteKind::On, 0);
    REQUIRE(part.size() == 4);
    for (const auto& h : part)
        CHECK(h.e.velocity == 80);
    const auto hats = r.of(NoteKind::On, 1);
    REQUIRE(hats.size() == 16);
    for (const auto& h : hats)
        CHECK(h.e.velocity == 108);
}

TEST_CASE("A doubled kit shares the offbeats without silencing its percussion", "[generative][kit][live]")
{
    using namespace model::kit;
    Rig r;
    constexpr std::array roles{Kick, Snare, Clap, Closed, Open, Shaker, Perc, Tom};
    for (int i = 0; i < 16; ++i)
    {
        GenSpec g;
        g.enabled = true;
        g.role = roles[static_cast<std::size_t>(i) % roles.size()];
        r.seq.setGenerative(0, i, g);
    }
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.clock.play();
    r.runUntilPpq(3.99);
    for (int i = 0; i < 16; ++i)
        CHECK_FALSE(r.of(NoteKind::On, i).empty());
    CHECK(r.router.dropped() == 0);
}

TEST_CASE("A programmed peer on an independent loop only displaces coincident hits", "[generative][kit][live]")
{
    Rig r;
    auto p = pattern(16, 1, {2, 3}, 97);
    p.loops.rate[1] = model::TrackRate::ThirtySecond;
    p.loops.start[1] = 2;
    p.loops.length[1] = 6;
    GenSpec g;
    g.enabled = true;
    g.role = model::kit::Perc;
    r.seq.setGenerative(0, 0, g);
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(3.99);
    const auto hits = r.of(NoteKind::On, 0);
    REQUIRE(hits.size() == 4);
    CHECK(std::abs(hits[0].frame - frameOf(0.5)) <= 1); // 3 blocked, 2 anticipates
    CHECK(std::abs(hits[1].frame - frameOf(1.75)) <= 1); // 6 blocked, 7 answers
    CHECK(std::abs(hits[2].frame - frameOf(2.75)) <= 1);
    CHECK(std::abs(hits[3].frame - frameOf(3.25)) <= 1);
}
