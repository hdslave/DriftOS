// GENERATE live: a knob turned while the pattern plays (DRIFT, SMOOTH, GROOVE's WOGGLE) moves notes that a block has
// already seen ahead. Each note still sounds exactly once: none is dropped, none plays twice.
#include "SeqRig.h"
#include "engine/mix/Mixer.h"
#include "engine/mod/LfoStage.h"

#include "engine/seq/Generative.h"
#include "model/Generative.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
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
        g.woggle = 0;
        const auto feel = play(g, 1, 16.0, [](GenSpec& s, int b) { s.feel = b % 7 == 0 ? 0 : triangle(b, 100); }, rate);
        CHECK(feel.missing == 0);
        CHECK(feel.doubled == 0);
    }
}

TEST_CASE("Changing GROOVE keeps a still cell's hits exactly once", "[generative][live]")
{
    auto g = fourOnFloor();
    g.hits = 1;
    g.woggle = 75;
    g.drift = 100;
    g.dest = engine::seq::kGenToVel; // PATCH leaves the rhythm still, so both modes hit the same steps
    for (const auto rate : {model::TrackRate::Sixteenth, model::TrackRate::Eighth})
        for (const int every : {1, 100, 317})
        {
            CAPTURE(static_cast<int>(rate), every);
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

TEST_CASE("Every Zularic cell keeps its period and four parts inside a linked kit", "[generative][perform]")
{
    using namespace engine::seq;
    std::array<GenSpec, base::kTracks> tracks{};
    auto& g = tracks[0];
    g.enabled = g.kitCell = g.groove = true;
    g.role = model::kit::Perc;
    g.woggle = 80;
    arrangeKit(tracks);
    REQUIRE(g.linked());
    REQUIRE(g.kit.now.hits == 0);
    for (int i = 1; i < model::kGenCellRandom; ++i)
    {
        const auto* rhythm = model::genRhythm(i);
        REQUIRE(rhythm);
        g.cell = static_cast<std::uint8_t>(i);
        const int n = rhythm->steps;
        REQUIRE(cellSteps(g, 16) == n);
        for (int part = 0; part < 4; ++part)
        {
            g.part = static_cast<std::uint8_t>(part);
            for (int rotate = 0; rotate < n; ++rotate)
            {
                g.rotate = static_cast<std::uint8_t>(rotate);
                int rank = 0;
                for (int s = 0; s < n; ++s)
                {
                    const int at = (s + rotate) % n;
                    const bool body = (rhythm->hits & (1u << s)) != 0;
                    const bool echo = (rhythm->hits & (1u << ((s + n / 2) % n))) != 0;
                    const bool expected = part == 0   ? body
                                          : part == 1 ? echo
                                          : part == 2 ? ! body
                                                      : body && rank % 2 == 0;
                    rank += body;
                    CHECK(decide(g, false, at, n, at, 5, 1).play == expected);
                }
            }
        }
    }
}

TEST_CASE("LISTEN reads the same programmed winner, leaves misses alone and never follows itself",
          "[generative][perform]")
{
    // Every gate that can silence a written step: PROBABILITY, CONDITION and an LFO on MUTE.
    struct Gate
    {
        int probability, condition;
        bool lfo;
    };
    constexpr int kSecondOfTwo = 4;
    constexpr std::array<Gate, 5> kGates{
        {{0, 0, false}, {50, 0, false}, {100, 0, false}, {100, kSecondOfTwo, false}, {100, 0, true}}};
    const auto muting = std::make_unique<engine::mod::LfoStage>();
    muting->prepare(44100.0);
    engine::mod::LfoParams wave;
    wave.sync = true;
    wave.speed = model::lfo::syncDivisionKnob(11); // two sixteenths
    wave.shape = engine::mod::LfoShape::Square;
    wave.destination = params::ParamId::TrackMute;
    wave.depth = 63;
    muting->setParams(0, 1, wave);
    for (int mode : {1, 2, 3})
        for (const auto& gate : kGates)
        {
            Rig r;
            r.setPattern(0, 0, pattern(16, 1, {2, 6, 10, 14}));
            r.seq.setTrackProbability(0, 1, gate.probability);
            r.seq.setTrackCondition(0, 1, gate.condition);
            if (gate.lfo)
                r.seq.setStepLfos(muting.get());
            GenSpec g;
            g.enabled = g.groove = true;
            g.listen = 2;
            g.relation = static_cast<std::uint8_t>(mode);
            g.hits = mode == 3 ? 16 : 0;
            r.seq.setGenerative(0, 0, g);
            r.clock.play();
            constexpr int kPasses = 2;
            r.runUntilPpq(kPasses * 4.0 - 0.05);
            const auto leader = r.of(NoteKind::On, 1);
            const auto plays = r.of(NoteKind::On, 0);
            if (mode == 3)
                CHECK(plays.size() + leader.size() == kPasses * 16u); // lint-ok: the steps of the pattern above
            else
                REQUIRE(plays.size() == leader.size());
            for (std::size_t i = 0; i < leader.size(); ++i)
                if (mode != 3)
                    CHECK(std::abs(plays[i].frame - leader[i].frame - (mode == 2 ? frameOf(0.25) : 0)) <= 1);
                else
                    CHECK(std::none_of(plays.begin(), plays.end(),
                                       [&](const Hit& h) { return h.frame == leader[i].frame; }));
        }
}

TEST_CASE("Performance density is monotonic, pins and written counts are protected, and timings track tempo",
          "[generative][perform]")
{
    using namespace engine::seq;
    model::GenerativeSettings settings;
    settings.enabled = settings.groove = true;
    settings.pins = 2;
    settings.rests = 1;
    settings.roll = 100;
    settings.maxCount = 2;
    settings.pocket = 12;
    for (int bpm : {85, 120, 170})
    {
        auto g = specFrom(settings, bpm);
        unsigned before = 0;
        for (int amount = 0; amount <= 100; ++amount)
        {
            g.activity = static_cast<std::uint8_t>(amount);
            unsigned mask = 0;
            for (int step = 0; step < base::kStepsPerBar; ++step)
            {
                const auto d = decide(g, false, step, 16, step, 123, 1);
                if (! d.play)
                    continue;
                mask |= 1u << step;
                CHECK(d.burst <= 2);
                if (step == 1)
                {
                    CHECK(d.drift == 0);
                    CHECK(d.burst == 0);
                }
                else
                    CHECK(std::abs(d.drift * 15000.0 / (bpm * kGenDriftUnits) - 12.0) < 0.13);
            }
            CHECK((mask & 3u) == 2u);
            CHECK((mask & before) == before);
            before = mask;
        }
    }
}

TEST_CASE("CATCH BAR repeats the played notes and rolls without another probability draw and releases on stop",
          "[generative][perform]")
{
    Rig r;
    auto p = pattern(16, 1, {2, 3, 8, 10, 12, 13, 14, 15});
    p.loops.rate[0] = model::TrackRate::Eighth;
    r.setPattern(0, 0, p);
    GenSpec g;
    g.enabled = g.groove = true;
    g.hits = 16;
    g.roll = 100;
    g.woggle = 20;
    g.pocket = 8;
    r.seq.setGenerative(0, 0, g);
    r.seq.setTrackProbability(0, 1, 50);
    r.clock.play();
    r.runUntilPpq(4.05);
    REQUIRE(r.seq.lastGenBar() != nullptr);
    const auto first = r.of(NoteKind::On);
    r.seq.perform(3, 0);
    REQUIRE(r.seq.performanceStatus() == 3);
    r.seq.setTrackProbability(0, 1, 0);
    r.seq.setTrackProbability(0, 0, 0);
    r.runUntilPpq(12.0);
    const auto all = r.of(NoteKind::On);
    std::size_t compared = 0;
    for (const auto& h : first)
    {
        if (h.frame >= frameOf(4))
            continue;
        const auto same = [&](const Hit& a)
        {
            return std::abs(a.frame - h.frame - frameOf(8)) <= 1 && a.e.track == h.e.track &&
                   a.e.velocity == h.e.velocity && a.e.ratchet == h.e.ratchet && a.e.rollShape == h.e.rollShape &&
                   a.e.ratchetSpeed == h.e.ratchetSpeed;
        };
        CHECK(std::count_if(all.begin(), all.end(), same) == 1);
        ++compared;
    }
    CHECK(compared >= 8);
    r.clock.stop();
    r.step();
    CHECK(r.seq.performanceStatus() == 0);
    CHECK_FALSE(r.seq.lastGenBar());
}

TEST_CASE("One shot fills and held gestures never edit the generator", "[generative][perform]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    GenSpec g;
    g.enabled = g.groove = true;
    g.hits = 0;
    r.seq.setGenerative(0, 0, g);
    const auto saved = r.seq.generative(0, 0);
    r.clock.play();
    r.runUntilPpq(0.5);
    r.seq.perform(2, 0);
    REQUIRE(r.seq.performanceStatus() == 1);
    r.runUntilPpq(4.05);
    CHECK(r.seq.performanceStatus() == 2);
    r.runUntilPpq(8.05);
    CHECK(r.seq.performanceStatus() == 0);
    const auto hits = r.of(NoteKind::On, 0).size();
    REQUIRE(hits >= 2);
    r.runUntilPpq(12.0);
    CHECK(r.of(NoteKind::On, 0).size() == hits);
    r.seq.perform(0, 4);
    r.runUntilPpq(16.0);
    CHECK(r.of(NoteKind::On, 0).size() > hits);
    r.seq.perform(0, 0);
    r.step();
    CHECK(r.seq.generative(0, 0) == saved);
}

TEST_CASE("A mid-bar enable waits for a complete bar and GATE can capture a programmed rhythm", "[generative][perform]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 4, 8, 12}));
    r.clock.play();
    r.runUntilPpq(2.0);
    GenSpec g;
    g.enabled = true;
    g.route = static_cast<std::uint8_t>(model::GenRoute::Gate);
    r.seq.setGenerative(0, 0, g);
    r.runUntilPpq(4.1);
    CHECK_FALSE(r.seq.lastGenBar());
    r.seq.perform(3, 0);
    CHECK(r.seq.performanceStatus() == 0);
    r.runUntilPpq(8.1);
    REQUIRE(r.seq.lastGenBar());
    CHECK(r.seq.lastGenBar()->played[0] == 0x1111);
    r.seq.perform(3, 0);
    REQUIRE(r.seq.performanceStatus() == 3);
    r.seq.perform(3, 0);
    CHECK(r.seq.performanceStatus() == 0);
    CHECK_FALSE(r.seq.lastGenBar());
}

TEST_CASE("The stage suppresses new movement while a live bar is held", "[generative][perform]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 1, {0, 4, 8, 12}));
    GenSpec g;
    g.enabled = g.groove = true;
    g.pocket = -22;
    g.hits = 16;
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    r.runUntilPpq(8.1);
    REQUIRE(r.seq.lastGenBar());
    auto count = r.seq.lastGenBar()->used;
    CHECK(count == 20);
    r.seq.perform(3, 0);
    r.seq.perform(0, 1);
    r.seq.perform(1, 100);
    r.seq.perform(2, 0);
    r.runUntilPpq(16.2);
    REQUIRE(r.seq.lastGenBar());
    CHECK(r.seq.lastGenBar()->used == count);
    CHECK(r.seq.performanceStatus() == 3);
    CHECK(r.seq.routerDropped() == 0);
}

TEST_CASE("GENERATE plays every step of a loop that starts again within a step once", "[seq][generative][live]")
{
    // 19 steps are nine and a half of a 1/8 track's: its last step and the first of the next pass overlap.
    constexpr int kSteps = 19;
    for (const auto rate : {model::TrackRate::Eighth, model::TrackRate::EighthTriplet, model::TrackRate::Quarter})
        for (const auto& [pocket, afresh] : {std::pair{-24, false}, {0, false}, {24, false}, {-24, true}, {24, true}})
        {
            CAPTURE(static_cast<int>(rate), pocket, afresh); // afresh: the sequencer looks again in every block
            Rig r;
            auto p = pattern(kSteps, 0, {});
            p.loops.rate[0] = rate;
            p.loops.reset = model::PhaseReset::Pattern;
            r.setPattern(0, 0, p);
            auto g = fourOnFloor();
            g.hits = g.length;
            g.pocket = static_cast<std::int8_t>(pocket);
            r.seq.setGenerative(0, 0, g);
            r.clock.play();
            constexpr int kPasses = 4;
            const double pass = kSteps * 0.25, end = kPasses * pass - 0.07; // clear of any note
            while (r.clock.ppqAt(r.clock.block) < kPasses * pass)
            {
                if (afresh)
                    r.seq.setSwing(0);
                r.step();
            }
            const double step = r.seq.installed(0, 0)->grids[0].step;
            const double late = r.seq.generative(0, 0).pocketUnits * 0.25 / engine::seq::kGenDriftUnits;
            int due = 0, played = 0;
            for (int n = 0; n < kPasses; ++n)
                for (double at = 0.0; at < pass - 1e-9; at += step)
                    due += n * pass + at + late >= 0.0 && n * pass + at + late < end;
            for (const auto& h : r.of(NoteKind::On, 0))
                played += static_cast<double>(h.frame) * r.clock.ppqPerFrame() < end;
            CHECK(played == due);
        }
}

TEST_CASE("GENERATE switched off over a step leaves it silent when it comes back", "[seq][generative][live]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    auto g = fourOnFloor();
    g.pocket = 24; // late: the note is still to come when its step has passed
    const auto turn = [&](bool on, int pocket) {
        g.enabled = on;
        g.pocket = static_cast<std::int8_t>(pocket);
        r.seq.setGenerative(0, 0, g);
    };
    const auto notes = [&] { return r.of(NoteKind::On, 0).size(); };
    turn(true, 24);
    r.clock.play();
    r.runUntilPpq(0.9);
    REQUIRE(notes() == 1);
    turn(false, 24);
    r.runUntilPpq(1.02);
    turn(true, 0);
    r.runUntilPpq(1.9);
    CHECK(notes() == 1);

    // Its step came round while it played: a knob that pulls the note back plays it now, once.
    turn(true, 24);
    r.runUntilPpq(2.02);
    REQUIRE(notes() == 1);
    turn(true, 0);
    r.runUntilPpq(2.9);
    CHECK(notes() == 2);
}

TEST_CASE("A GENERATE step that SWING passed over never comes back later", "[seq][generative][live]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    auto g = fourOnFloor();
    g.rotate = 1; // on steps 2, 6, 10 and 14, which SWING delays
    const auto turn = [&](int swing, int offset, int pocket) {
        r.seq.setSwing(swing);
        r.seq.setTrackOffset(0, 0, offset);
        g.pocket = static_cast<std::int8_t>(pocket);
        r.seq.setGenerative(0, 0, g);
    };
    const auto notes = [&] { return r.of(NoteKind::On, 0).size(); };
    turn(225, 10, 0);
    r.clock.play();
    r.runUntilPpq(1.3); // step 6 has come round, and its note waits until 1.49
    REQUIRE(notes() == 1);
    turn(0, 0, 0);
    r.runUntilPpq(1.5);
    CHECK(notes() == 1);
    turn(100, 0, 1); // the track is watched off its grid again
    r.runUntilPpq(2.2);
    CHECK(notes() == 1);
}

TEST_CASE("A kit left to play sounds the same as one the sequencer checks again in every block",
          "[seq][generative][live]")
{
    // Between notes the step loop rests until the next one is due, and works the coming step out ahead. SWING set
    // again, to what it is, makes it look at every step afresh.
    const auto playKit = [](int style, bool afresh)
    {
        Rig r;
        auto p = pattern(16, 2, {3, 6, 12});
        p.loops.rate[5] = model::TrackRate::SixteenthTriplet;
        p.loops.rate[6] = model::TrackRate::Eighth;
        p.loops.reset = model::PhaseReset::Pattern;
        r.setPattern(0, 0, p);
        constexpr int kSwing = 40;
        r.seq.setSwing(kSwing);
        for (int t = 0; t < engine::kTracks; ++t)
        {
            model::GenerativeSettings s;
            s.enabled = t != 3;
            s.groove = true;
            s.kitRole = t % model::kit::Count;
            s.style = style;
            s.beat = t < 8 ? 20 : 4;
            s.nextBeat = 9;
            s.morph = 50;
            s.feel = t == 9 ? 0 : 60;
            s.roll = 70;
            s.pocket = t == 1 ? -20 : t == 4 ? 15 : 0;
            s.route = t == 2 ? model::GenRoute::Add : model::GenRoute::Play;
            r.seq.setGenerative(0, t, engine::seq::specFrom(s));
        }
        r.clock.play();
        while (r.clock.ppqAt(r.clock.block) < 16.0)
        {
            if (afresh)
                r.seq.setSwing(kSwing);
            r.step();
        }
        std::vector<std::array<std::int64_t, 6>> notes;
        for (const auto& h : r.hits)
            notes.push_back({h.frame, h.e.track, h.e.velocity, h.e.ratchet, h.e.ratchetSpeed, h.e.rollShape});
        return notes;
    };
    for (int style = 0; style < static_cast<int>(model::kGenStyles.size()); ++style)
    {
        CAPTURE(style);
        const auto rested = playKit(style, false);
        CHECK(rested.size() > 100);
        CHECK(rested == playKit(style, true));
    }
}

TEST_CASE("Switching the last generators off lets every written step play", "[seq][generative][live]")
{
    // DRIFT, SWING and OFF SET can put a generated note later than the written step it stood for. The step loop then
    // rests until that later time, and has to wake when no generator is left.
    struct Setup
    {
        int tracks, drift, swing, offset, length;
        model::GenRoute route;
    };
    constexpr Setup kSetups[] = {
        {1, 100, 100, 0, 0, model::GenRoute::Play},  {1, 50, 60, 0, 0, model::GenRoute::Add},
        {1, 50, 0, 10, 0, model::GenRoute::Add},     {8, 100, 100, 0, 0, model::GenRoute::Add},
        {1, 100, 100, 0, 12, model::GenRoute::Play}, // on a grid of its own
    };
    const auto play = [](const Setup& setup, int block, bool afresh)
    {
        Rig r;
        model::Pattern p;
        p.length = 16;
        for (std::size_t t = 0; t < static_cast<std::size_t>(setup.tracks); ++t)
        {
            for (std::size_t s = 0; s < 16; s += 2)
                p.cells[t][s].trig = model::Trig::Full;
            p.loops.length[t] = setup.length;
        }
        r.setPattern(0, 0, p);
        r.seq.setSwing(setup.swing);
        const auto generate = [&](bool on)
        {
            for (int t = 0; t < setup.tracks; ++t)
            {
                model::GenerativeSettings s;
                s.enabled = on;
                s.hits = 16;
                s.drift = setup.drift;
                s.seed = 8;
                s.route = setup.route;
                r.seq.setGenerative(0, t, engine::seq::specFrom(s));
            }
        };
        for (int t = 0; t < setup.tracks; ++t)
            r.seq.setTrackOffset(0, t, setup.offset); // now: setting it wakes the loop too
        generate(true);
        r.clock.play();
        while (r.clock.ppqAt(r.clock.block) < 2.0)
        {
            if (r.clock.block == block)
                generate(false);
            if (afresh)
                r.seq.setSwing(setup.swing);
            r.step();
        }
        std::vector<std::array<std::int64_t, 3>> notes;
        for (const auto& h : r.hits)
            notes.push_back({h.frame, h.e.track, h.e.velocity});
        return notes;
    };
    for (const auto& setup : kSetups)
    {
        CAPTURE(setup.tracks, setup.drift, setup.swing, setup.offset, setup.length);
        int different = 0;
        for (int block = 1; block < 600; block += 3)
            different += play(setup, block, false) != play(setup, block, true);
        CHECK(different == 0);
    }
}

TEST_CASE("A GENERATE hit seen before its step is not kept while the track is off", "[seq][generative][live]")
{
    int late = 0;
    constexpr int kSeeds = 12;
    for (int seed = 1; seed <= kSeeds; ++seed)
    {
        CAPTURE(seed);
        const auto play = [&](bool off)
        {
            Rig r;
            r.setPattern(0, 0, pattern(16, 0, {}));
            auto g = fourOnFloor();
            g.seed = static_cast<std::uint8_t>(seed);
            const auto turn = [&](bool on, int drift)
            {
                g.enabled = on;
                g.drift = static_cast<std::uint8_t>(drift);
                r.seq.setGenerative(0, 0, g);
            };
            const auto notes = [&] { return r.of(NoteKind::On, 0).size(); };
            turn(true, 100);
            r.clock.play();
            r.runUntilPpq(0.95); // DRIFT can play the hit of 1.0 from 0.875 on
            const auto before = notes();
            turn(! off, 100);
            r.runUntilPpq(1.01);
            const bool waits = notes() == before;
            turn(true, 0);
            r.runUntilPpq(1.9);
            return std::pair{waits, notes() - before};
        };
        const auto [waits, plays] = play(false);
        if (! waits)
            continue;                  // it sounded early
        const bool early = plays == 0; // before 0.95
        late += early ? 0 : 1;
        CHECK(plays <= 1); // on all the while: DRIFT turned off plays it at once
        CHECK(play(true).second == 0);
    }
    CHECK(late > 2);
}

TEST_CASE("The next note moves with SWING, OFF SET and the pattern while the step loop rests",
          "[seq][generative][live]")
{
    enum class Change
    {
        Swing,
        Offset,
        Pattern
    };
    for (const bool generated : {false, true})
        for (const auto change : {Change::Swing, Change::Offset, Change::Pattern})
            for (const double at : {1.1, 1.27}) // before the step's own time, and between it and the note
            {
                CAPTURE(generated, static_cast<int>(change), at);
                constexpr int kStep = 5;
                const bool written = change == Change::Pattern; // GENERATE plays the lane's other track then
                Rig r;
                const auto write = [&](int step) { r.setPattern(0, 0, pattern(16, generated ? 1 : 0, {step})); };
                write(kStep);
                if (generated)
                {
                    auto g = fourOnFloor();
                    g.hits = 1;
                    g.rotate = kStep;
                    r.seq.setGenerative(0, 0, g);
                }
                r.seq.setSwing(100);
                r.clock.play();
                r.runUntilPpq(at); // the note of 1.25 waits for SWING's 1.333
                const auto notes = [&] { return r.of(NoteKind::On, generated && written ? 1 : 0); };
                REQUIRE(notes().empty());
                double due = 1.5;
                if (change == Change::Swing)
                {
                    r.seq.setSwing(75);
                    due = 1.25 + 0.75 / 12.0;
                }
                else if (change == Change::Offset)
                {
                    r.seq.setTrackOffset(0, 0, -4); // a twelfth of a step
                    due = 1.25 + 1.0 / 12.0 - 1.0 / 48.0;
                }
                else
                    write(kStep + 1);
                r.runUntilPpq(1.6);
                REQUIRE(notes().size() == 1);
                CHECK(std::abs(notes()[0].frame - frameOf(due)) <= 1);
            }
}

TEST_CASE("A GENERATE hit that sounded early does not sound again when the loop changes under it",
          "[seq][generative][live]")
{
    Rig r;
    auto p = pattern(16, 0, {});
    constexpr int kLoops[] = {13, 11};
    p.loops.length[0] = kLoops[1];
    r.setPattern(0, 0, p);
    auto g = fourOnFloor();
    g.groove = true;
    g.hits = g.length;
    g.pocket = -24;
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    for (int change = 0; change < 12; ++change)
    {
        CAPTURE(change);
        const double step = 1.0 + change * 0.25;
        r.runUntilPpq(step - 0.02); // the hit of this step has sounded, and its step is still to come
        const auto played = r.of(NoteKind::On, 0).size();
        p.loops.length[0] = static_cast<std::uint8_t>(kLoops[change % 2]);
        r.setPattern(0, 0, p);
        r.runUntilPpq(step + 0.02);
        CHECK(r.of(NoteKind::On, 0).size() == played);
    }
}

TEST_CASE("A GENERATE note ends where the next one starts under a followed clock, and the resting loop misses none",
          "[seq][generative][live]")
{
    // The tempo is corrected in every block. `afresh`: the step loop looks again in every block instead of resting.
    const bool own = GENERATE(false, true);
    CAPTURE(own);
    const auto play = [&](bool afresh)
    {
        Rig r;
        auto p = pattern(16, 0, {});
        if (own)
            p.loops.length[0] = 12;
        r.setPattern(0, 0, p);
        r.seq.setGateSteps(0, 0, 4.0f); // as far as the next beat
        r.seq.setGenerative(0, 0, fourOnFloor());
        const std::array<double, 7> steer{0.3, -0.2, 0.45, 0.0, -0.4, 0.15, -0.3};
        r.clock.play();
        while (r.clock.ppqAt(r.clock.block) < 16.1)
        {
            const auto b = static_cast<std::size_t>(r.clock.block);
            r.clock.setTempo(120.0 + 0.004 * static_cast<double>(b) + steer[b % steer.size()]);
            if (afresh)
                r.seq.setSwing(0);
            r.step();
        }
        return std::pair{r.of(NoteKind::On, 0), r.of(NoteKind::Off, 0)};
    };
    const auto [ons, offs] = play(false);
    const auto [allOns, allOffs] = play(true);
    REQUIRE(ons.size() > 12);
    REQUIRE(ons.size() == allOns.size());
    REQUIRE(offs.size() == allOffs.size());
    REQUIRE(offs.size() + 1 >= ons.size());
    for (std::size_t i = 0; i < ons.size(); ++i)
        CHECK(ons[i].frame == allOns[i].frame);
    for (std::size_t i = 0; i < offs.size(); ++i)
        CHECK(offs[i].frame == allOffs[i].frame);
    for (std::size_t i = 0; i + 1 < ons.size(); ++i)
    {
        CAPTURE(i);
        CHECK(offs[i].e.noteId == ons[i].e.noteId);
        const auto gap = ons[i + 1].frame - offs[i].frame;
        CHECK(gap >= 0);
        CHECK(gap <= 1); // the two roundings
    }
}
