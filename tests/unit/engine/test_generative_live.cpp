// GENERATE live: a knob turned while the pattern plays (DRIFT, SMOOTH, WOGGLE with FREE SLIDE) moves notes that a block
// has already seen ahead. Each note still sounds exactly once: none is dropped, none plays twice.
#include "SeqRig.h"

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
