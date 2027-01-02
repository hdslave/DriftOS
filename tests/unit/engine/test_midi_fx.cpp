// MIDI FX stage (engine/notes/mfx, ported from tristantinus's SP-16 APP): each effect on a bare stage driven block by
// block at 120 BPM (5512.5 samples per step), with notes fed at exact samples; the chain in series; the clock edges
// (STOP drops queues, PLAY reseeds); the ARP grid at block edges; repeatability.
#include "engine/notes/mfx/MidiFxStage.h"
#include "params/MidiFx.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using engine::notes::mfx::Ev;
using engine::notes::mfx::MidiFxStage;
using engine::notes::mfx::StageClock;
using engine::notes::mfx::TrackImage;
namespace fxp = params::midifx;

namespace
{
constexpr int kN = 64;

struct Note // an output with its absolute sample
{
    std::int64_t at;
    Ev e;
};

struct Rig
{
    std::unique_ptr<MidiFxStage> stage = std::make_unique<MidiFxStage>();
    double bpm = 120.0;
    double ppq = 0.0;
    std::int64_t t = 0;
    bool playing = true, wasPlaying = false, stopNext = false;
    std::uint16_t noteTracks = 0x0001;
    std::vector<Ev> pending; // inputs of the next block, offsets absolute
    std::vector<Note> out;

    void slot(int s, fxp::Type type, std::initializer_list<std::pair<int, int>> values = {}, int track = 0, int scene = 0)
    {
        auto im = stage->trackSettings(scene, track);
        auto& sl = im[static_cast<std::size_t>(s)];
        sl.type = static_cast<std::uint8_t>(type);
        const auto d = fxp::defaults(type);
        for (int k = 0; k < fxp::kValues; ++k)
            sl.values[static_cast<std::size_t>(k)] = d[static_cast<std::size_t>(k)];
        for (const auto& [k, v] : values)
            sl.values[static_cast<std::size_t>(k)] = v;
        stage->setTrack(scene, track, im);
    }
    double sps() const { return 0.25 * 60.0 / bpm * 44100.0; }
    // A note On at absolute sample `at` (len < 0: held), id given.
    void on(std::int64_t at, int key, int len, std::uint32_t id, int vel = 100, int track = 0, std::uint8_t src = engine::notes::mfx::FromSeq)
    {
        Ev e;
        e.off = static_cast<std::int32_t>(at);
        e.len = len;
        e.id = id;
        e.kind = engine::notes::mfx::On;
        e.key = static_cast<std::uint8_t>(key);
        e.vel = static_cast<std::uint8_t>(vel);
        e.src = src;
        e.track = static_cast<std::uint8_t>(track);
        pending.push_back(e);
    }
    void off(std::int64_t at, std::uint32_t id, int key = 60, int track = 0)
    {
        Ev e;
        e.off = static_cast<std::int32_t>(at);
        e.id = id;
        e.kind = engine::notes::mfx::Off;
        e.key = static_cast<std::uint8_t>(key);
        e.track = static_cast<std::uint8_t>(track);
        pending.push_back(e);
    }
    void block()
    {
        StageClock c;
        c.bpm = bpm;
        c.frames = kN;
        c.ppq = ppq;
        c.playing = playing;
        c.started = playing && ! wasPlaying;
        c.stopped = stopNext;
        stopNext = false;
        c.passSteps = playing ? ppq * 4.0 : -1.0;
        wasPlaying = playing;
        const auto routed = stage->beginBlock(c, 0, noteTracks);
        for (auto it = pending.begin(); it != pending.end();)
            if (it->off < t + kN)
            {
                Ev e = *it;
                e.off = static_cast<std::int32_t>(e.off - t);
                if (((routed >> e.track) & 1u) != 0)
                    stage->input(e);
                it = pending.erase(it);
            }
            else
                ++it;
        stage->run();
        for (const auto& e : stage->outputs())
            out.push_back({t + e.off, e});
        stage->endBlock();
        t += kN;
        if (playing)
            ppq += kN / (sps() * 4.0);
    }
    void blocks(int n)
    {
        for (int i = 0; i < n; ++i)
            block();
    }
    void steps(double s) { blocks(static_cast<int>(std::ceil(s * sps() / kN))); }
    std::vector<Note> ons() const
    {
        std::vector<Note> r;
        for (const auto& n : out)
            if (n.e.kind == engine::notes::mfx::On)
                r.push_back(n);
        return r;
    }
};
} // namespace

TEST_CASE("MIDI FX definitions: extended types, defaults inside their ranges, stored numbers fixed", "[midifx]")
{
    REQUIRE(fxp::all().size() == 17);
    CHECK(fxp::def(fxp::Type::Gate)->name == "GATE");
    CHECK(fxp::def(4)->name == "NOTE ECHO");
    CHECK(fxp::def(4)->rowName == "ECHO");
    CHECK(fxp::def(5)->treeName == "Arp");
    CHECK(fxp::def(0) == nullptr);
    CHECK(fxp::def(18) == nullptr);
    CHECK(fxp::byTreeName("Ratchet")->type == fxp::Type::Ratchet);
    for (const auto& d : fxp::all())
        for (int k = 0; k < d.count; ++k)
        {
            const auto& v = d.values[static_cast<std::size_t>(k)];
            CHECK(v.lo <= v.def);
            CHECK(v.def <= v.hi);
            if (! v.names.empty())
                CHECK(static_cast<int>(v.names.size()) == v.hi - v.lo + 1);
        }
    char b[24];
    fxp::format(b, sizeof b, fxp::Type::Arp, fxp::arp::Rate, 3);
    CHECK(std::string(b) == "1/16");
    fxp::format(b, sizeof b, fxp::Type::Echo, fxp::echo::Pitch, 3);
    CHECK(std::string(b) == "+3");
    fxp::format(b, sizeof b, fxp::Type::Gate, fxp::gate::Length, 150);
    CHECK(std::string(b) == "150%");
    fxp::summary(b, sizeof b, fxp::Type::Echo, fxp::defaults(fxp::Type::Echo));
    CHECK(std::string(b) == "x3");
    auto v = fxp::defaults(fxp::Type::Echo);
    CHECK(fxp::shown(fxp::Type::Echo, fxp::echo::Time, v));
    CHECK_FALSE(fxp::shown(fxp::Type::Echo, fxp::echo::Ms, v));
    v[fxp::echo::Sync] = 0;
    CHECK(fxp::shown(fxp::Type::Echo, fxp::echo::Ms, v));
    CHECK(fxp::clampValue(fxp::Type::Arp, fxp::arp::Octaves, 9) == 4);
}

TEST_CASE("MIDI FX: empty slots route nothing; a track that takes no notes is never routed", "[midifx]")
{
    Rig r;
    r.block();
    CHECK(r.stage->routed() == 0);
    r.slot(0, fxp::Type::Velocity);
    r.block();
    CHECK(r.stage->routed() == 1);
    r.noteTracks = 0;
    r.block();
    CHECK(r.stage->routed() == 0);
}

TEST_CASE("MIDI FX GATE: SCALE scales a note's length, FIXED sets it, a held note's release moves or is swallowed", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Gate, {{fxp::gate::Length, 50}});
    r.on(10, 60, 1000, 1);
    r.blocks(2);
    REQUIRE(r.ons().size() == 1);
    CHECK(r.ons()[0].e.len == 500);
    CHECK(r.ons()[0].at == 10);

    Rig f;
    f.slot(0, fxp::Type::Gate, {{fxp::gate::Mode, 1}, {fxp::gate::Fixed, 3}}); // FIXED 1/16
    f.on(0, 60, -1, 7, 100, 0, engine::notes::mfx::FromLive);
    f.off(3000, 7);
    f.steps(1.0);
    REQUIRE(f.ons().size() == 1);
    CHECK(f.ons()[0].e.len == static_cast<int>(f.sps())); // rounded down: it ends no later than the next step starts
    CHECK(f.out.size() == 1); // the release swallowed

    Rig h;
    h.slot(0, fxp::Type::Gate, {{fxp::gate::Length, 200}});
    h.on(0, 60, -1, 9, 100, 0, engine::notes::mfx::FromLive);
    h.off(1000, 9);
    h.blocks(40);
    REQUIRE(h.out.size() == 2);
    CHECK(h.out[1].e.kind == engine::notes::mfx::Off);
    CHECK(h.out[1].at == 2000); // held 1000 samples: released 1000 later
}

TEST_CASE("MIDI FX VELOCITY: rate, offset, curve, a seeded random", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Velocity, {{fxp::velocity::Rate, 50}, {fxp::velocity::Offset, 10}});
    r.on(0, 60, 100, 1, 100);
    r.block();
    REQUIRE(r.ons().size() == 1);
    CHECK(r.ons()[0].e.vel == 60);

    Rig c;
    c.slot(0, fxp::Type::Velocity, {{fxp::velocity::Curve, 50}}); // exponent 1/2
    c.on(0, 60, 100, 1, 32);
    c.block();
    CHECK(c.ons()[0].e.vel == static_cast<int>(std::lround(127.0 * std::sqrt(32.0 / 127.0))));

    auto run = [] {
        Rig x;
        x.slot(0, fxp::Type::Velocity, {{fxp::velocity::Random, 40}});
        for (int i = 0; i < 20; ++i)
            x.on(i * 100, 60, 50, static_cast<std::uint32_t>(i + 1), 64);
        x.blocks(40);
        std::vector<int> v;
        for (const auto& n : x.ons())
            v.push_back(n.e.vel);
        return v;
    };
    const auto a = run(), b = run();
    REQUIRE(a.size() == 20);
    CHECK(a == b);
    CHECK(std::any_of(a.begin(), a.end(), [](int v) { return v != 64; }));
    for (const int v : a)
        CHECK((v >= 24 && v <= 104));
}

TEST_CASE("MIDI FX SHIFT: later through the queue (its release too), earlier left to the sequencer", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, 12}});
    r.on(0, 60, 100, 1);
    r.steps(1.0);
    REQUIRE(r.ons().size() == 1);
    CHECK(std::abs(r.ons()[0].at - static_cast<std::int64_t>(0.5 * r.sps())) <= 1);

    Rig e;
    e.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, -6}});
    e.on(100, 60, 100, 1);
    e.blocks(2);
    CHECK(e.stage->earlySteps(0) == Catch::Approx(-0.25));
    REQUIRE(e.ons().size() == 1);
    CHECK(e.ons()[0].at == 100); // the input passes unshifted (the sequencer moved the step)

    Rig ms;
    ms.slot(0, fxp::Type::Shift, {{fxp::shift::Mode, 1}, {fxp::shift::Ms, -500}});
    ms.block();
    CHECK(ms.stage->earlySteps(0) == Catch::Approx(-1.0)); // capped at one step
}

TEST_CASE("MIDI FX NOTE ECHO: repeats on the synced grid with feedback, pitch steps, ms time", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 3}, {fxp::echo::Pitch, 2}}); // 1/16, 3 repeats, 25 %
    r.on(0, 60, 1000, 1, 100);
    r.steps(4.5);
    const auto n = r.ons();
    REQUIRE(n.size() == 4);
    const int vel[] = {100, 75, 56, 42};
    for (int i = 0; i < 4; ++i)
    {
        CHECK(std::abs(n[static_cast<std::size_t>(i)].at - static_cast<std::int64_t>(i * r.sps())) <= 1);
        CHECK(n[static_cast<std::size_t>(i)].e.vel == vel[i]);
        CHECK(n[static_cast<std::size_t>(i)].e.key == 60 + 2 * i);
    }
    CHECK(n[1].e.len == 1000);

    Rig m;
    m.slot(0, fxp::Type::Echo, {{fxp::echo::Sync, 0}, {fxp::echo::Ms, 100}, {fxp::echo::Repeats, 1}});
    m.on(0, 60, 1000, 1);
    m.blocks(100);
    REQUIRE(m.ons().size() == 2);
    CHECK(std::abs(m.ons()[1].at - 4410) <= 1);

    Rig k; // SCALE ON in C major: +1 degree each
    k.stage->setKey(0, false);
    k.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 3}, {fxp::echo::Pitch, 1}, {fxp::echo::Scale, 1}, {fxp::echo::Feedback, 0}});
    k.on(0, 64, 100, 1);
    k.steps(3.5);
    REQUIRE(k.ons().size() == 4);
    CHECK(k.ons()[1].e.key == 65); // E → F
    CHECK(k.ons()[2].e.key == 67);
    CHECK(k.ons()[3].e.key == 69);
}

TEST_CASE("MIDI FX ARP: the held chord one note per tick, UP / DOWN / UP-DN / OCTAVES / LATCH", "[midifx]")
{
    auto keys = [](fxp::Type, std::initializer_list<std::pair<int, int>> v, bool latch = false) {
        Rig r;
        r.slot(0, fxp::Type::Arp, v);
        const int len = static_cast<int>(6 * r.sps());
        if (latch)
        {
            r.on(0, 64, -1, 1, 100, 0, engine::notes::mfx::FromLive);
            r.on(0, 60, -1, 2, 100, 0, engine::notes::mfx::FromLive);
            r.off(static_cast<std::int64_t>(0.5 * r.sps()), 1);
            r.off(static_cast<std::int64_t>(0.5 * r.sps()), 2);
        }
        else
        {
            r.on(0, 64, len, 1);
            r.on(0, 60, len, 2);
            r.on(0, 67, len, 3);
        }
        r.steps(6.0);
        std::vector<int> k;
        for (const auto& n : r.ons())
            k.push_back(n.e.key);
        return k;
    };
    CHECK(keys(fxp::Type::Arp, {}) == std::vector<int> {60, 64, 67, 60, 64, 67});
    CHECK(keys(fxp::Type::Arp, {{fxp::arp::Mode, fxp::arp::Down}}) == std::vector<int> {67, 64, 60, 67, 64, 60});
    CHECK(keys(fxp::Type::Arp, {{fxp::arp::Mode, fxp::arp::UpDown}}) == std::vector<int> {60, 64, 67, 64, 60, 64});
    CHECK(keys(fxp::Type::Arp, {{fxp::arp::Octaves, 2}}) == std::vector<int> {60, 64, 67, 72, 76, 79});
    CHECK(keys(fxp::Type::Arp, {{fxp::arp::Mode, fxp::arp::Played}}) == std::vector<int> {64, 60, 67, 64, 60, 67});
    CHECK(keys(fxp::Type::Arp, {{fxp::arp::Latch, 1}}, true) == std::vector<int> {60, 64, 60, 64, 60, 64, 60}); // still held at step 7
    CHECK(keys(fxp::Type::Arp, {}, true) == std::vector<int> {60}); // no LATCH: released after half a step

    Rig g; // the notes: GATE % of the rate, one per 1/16
    g.slot(0, fxp::Type::Arp, {{fxp::arp::Gate, 50}});
    g.on(0, 60, static_cast<int>(4 * g.sps()), 1);
    g.steps(4.0);
    const auto n = g.ons();
    REQUIRE(n.size() == 4);
    for (std::size_t i = 0; i < n.size(); ++i)
    {
        CHECK(std::abs(n[i].at - static_cast<std::int64_t>(static_cast<double>(i) * g.sps())) <= 1);
        CHECK(n[i].e.len == static_cast<int>(0.5 * g.sps()));
    }
}

TEST_CASE("MIDI FX ARP: turning LATCH off stops the latched notes; a new note plays alone", "[midifx][arplatch]")
{
    using engine::notes::mfx::FromLive;
    Rig r;
    r.slot(0, fxp::Type::Arp, {{fxp::arp::Latch, 1}});
    r.on(0, 64, -1, 1, 100, 0, FromLive);
    r.on(0, 60, -1, 2, 100, 0, FromLive);
    r.off(static_cast<std::int64_t>(0.5 * r.sps()), 1);
    r.off(static_cast<std::int64_t>(0.5 * r.sps()), 2);
    r.steps(4.0);
    REQUIRE(r.ons().size() >= 4); // positive control: the released pair keeps playing under LATCH

    r.slot(0, fxp::Type::Arp, {{fxp::arp::Latch, 0}});
    r.block(); // the switch lands
    const auto before = r.ons().size();
    r.steps(4.0);
    CHECK(r.ons().size() == before); // nothing is held: no more notes

    const std::int64_t at = r.t + 8;
    r.on(at, 67, -1, 3, 100, 0, FromLive);
    r.steps(3.0);
    std::vector<int> k;
    for (const auto& n : r.ons())
        if (n.at >= at)
            k.push_back(n.e.key);
    REQUIRE_FALSE(k.empty());
    CHECK(std::ranges::all_of(k, [](int key) { return key == 67; })); // the old latched notes do not join it
}

// The edge tolerance: at 172.265625 BPM a step is exactly 3840 samples = 60 blocks, so every grid tick falls on a
// block boundary, where the position summed block by block and the block's own end differ in the last bits. Each tick
// must play exactly once, in the later block, one step apart.
TEST_CASE("MIDI FX ARP: a tick on a block boundary plays once, in the later block", "[midifx][arp-edge]")
{
    for (const int rate : {0, 1, 3, 4, 6})
    {
        Rig r;
        r.bpm = 172.265625;
        REQUIRE(r.sps() == Catch::Approx(3840.0));
        r.slot(0, fxp::Type::Arp, {{fxp::arp::Rate, rate}});
        r.on(0, 60, -1, 1, 100, 0, engine::notes::mfx::FromLive);
        const double steps = 64.0;
        r.blocks(static_cast<int>(steps * 60));
        const auto n = r.ons();
        const double grid = fxp::syncSteps(rate) * r.sps();
        CAPTURE(rate, n.size());
        REQUIRE(n.size() == static_cast<std::size_t>(std::ceil(steps * r.sps() / grid - 1e-9)));
        for (std::size_t i = 1; i < n.size(); ++i)
        {
            const auto gap = n[i].at - n[i - 1].at;
            CAPTURE(i, gap);
            CHECK(std::abs(static_cast<double>(gap) - grid) <= 1.0);
        }
    }
}

// The same edge with the two sums made to disagree on purpose: block A's end lands a hair after the tick (1e-12 step),
// block B's start a hair before it. Without the one tolerance for both edges the tick plays at the end of A and again
// at the start of B.
TEST_CASE("MIDI FX ARP: block edges that disagree in the last bits still play a tick once", "[midifx][arp-edge]")
{
    Rig r;
    r.slot(0, fxp::Type::Arp, {});
    r.on(0, 60, -1, 1, 100, 0, engine::notes::mfx::FromLive);
    r.block(); // tick 0 (PLAY)
    REQUIRE(r.ons().size() == 1);
    const double blockSteps = kN / r.sps();
    r.ppq = (1.0 - blockSteps + 1e-12) / 4.0; // A: [1 − n/sps + ε, 1 + ε)
    r.block();
    r.ppq = (1.0 - 1e-12) / 4.0; // B starts just before the tick
    r.block();
    CHECK(r.ons().size() == 2);
}

// The free-running grid ticks while stopped; a tick a block before PLAY finds no notes. PLAY must not play that missed
// tick on top of its own first tick: the chord's first note once, then one note per tick.
TEST_CASE("MIDI FX ARP: PLAY right after an empty tick of the stopped grid plays the first note once", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Arp, {});
    r.playing = false;
    r.block(); // stopped: the grid's tick at 0 finds nothing held
    r.playing = true;
    const auto len = static_cast<int>(4 * r.sps());
    r.on(kN, 60, len, 1);
    r.on(kN, 64, len, 2);
    r.on(kN, 67, len, 3);
    r.steps(2.5);
    const auto n = r.ons();
    REQUIRE(n.size() == 3);
    CHECK(n[0].at == kN);
    CHECK(n[0].e.key == 60);
    CHECK(n[1].e.key == 64);
    CHECK(n[2].e.key == 67);
}

TEST_CASE("MIDI FX ARP: a step note handed to the next pass keeps the grid (no double, no gap)", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Arp, {});
    const double sps = r.sps();
    // A 4-step loop: a note on step 1 lasting the whole pass, struck again at every pass start.
    for (int pass = 0; pass < 4; ++pass)
        r.on(static_cast<std::int64_t>(std::llround(pass * 4 * sps)), 60 + pass, static_cast<int>(std::llround(4 * sps)),
             static_cast<std::uint32_t>(pass + 1));
    r.steps(16.0);
    const auto n = r.ons();
    REQUIRE(n.size() == 16);
    for (std::size_t i = 0; i < n.size(); ++i)
    {
        CHECK(std::abs(n[i].at - static_cast<std::int64_t>(std::llround(static_cast<double>(i) * sps))) <= 1);
        CHECK(n[i].e.key == 60 + static_cast<int>(i / 4)); // each pass plays its own note
    }
}

TEST_CASE("MIDI FX RATCHET: hits inside the note, ramps, probability, a held note's release swallowed", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Ratchet, {{fxp::ratchet::Ramp, 0}}); // 3 hits, DOWN
    r.on(0, 60, 3000, 1, 100);
    r.blocks(60);
    auto n = r.ons();
    REQUIRE(n.size() == 3);
    CHECK(n[0].at == 0);
    CHECK(n[1].at == 1000);
    CHECK(n[2].at == 2000);
    CHECK(n[0].e.vel == 100);
    CHECK(n[1].e.vel == 63);
    CHECK(n[2].e.vel == 25);
    CHECK(n[0].e.len == 500);

    Rig p;
    p.slot(0, fxp::Type::Ratchet, {{fxp::ratchet::Prob, 0}});
    p.on(0, 60, 3000, 1);
    p.blocks(60);
    CHECK(p.ons().size() == 1);

    Rig h;
    h.slot(0, fxp::Type::Ratchet, {{fxp::ratchet::Repeats, 2}});
    h.on(0, 60, -1, 5, 100, 0, engine::notes::mfx::FromLive);
    h.off(4000, 5);
    h.steps(2.0);
    CHECK(h.ons().size() == 2);
    CHECK(h.out.size() == 2); // the hits end themselves: the release is swallowed
    CHECK(h.ons()[1].at == static_cast<std::int64_t>(h.sps() / 2 + 1e-6));
}

TEST_CASE("MIDI FX SWING: off-beats later on the pattern's phase, grooves, seeded DRUNK", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Swing, {{fxp::swing::Amount, 75}});
    const auto sps = r.sps();
    r.on(0, 60, 100, 1);
    r.on(static_cast<std::int64_t>(sps), 62, 100, 2);
    r.steps(3.0);
    const auto n = r.ons();
    REQUIRE(n.size() == 2);
    CHECK(n[0].at == 0);
    CHECK(std::abs(n[1].at - static_cast<std::int64_t>(1.5 * sps)) <= 1);

    Rig l;
    l.slot(0, fxp::Type::Swing, {{fxp::swing::Amount, 50}, {fxp::swing::Groove, 1}});
    l.on(static_cast<std::int64_t>(4 * sps), 60, 100, 1);
    l.steps(6.0);
    REQUIRE(l.ons().size() == 1);
    CHECK(std::abs(l.ons()[0].at - static_cast<std::int64_t>((4.0 + 4.0 / 24.0) * sps)) <= 1);

    auto drunk = [] {
        Rig d;
        d.slot(0, fxp::Type::Swing, {{fxp::swing::Amount, 50}, {fxp::swing::Groove, 3}, {fxp::swing::Drunk, 12}});
        for (int i = 0; i < 8; ++i)
            d.on(static_cast<std::int64_t>(i * d.sps()), 60, 100, static_cast<std::uint32_t>(i + 1));
        d.steps(10.0);
        std::vector<std::int64_t> at;
        for (const auto& on : d.ons())
            at.push_back(on.at);
        return at;
    };
    CHECK(drunk() == drunk());
}

TEST_CASE("MIDI FX PITCH: transpose, scale degrees of the MASTER KEY, out of range dropped", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 5}});
    r.on(0, 60, 100, 1);
    r.on(10, 125, 100, 2);
    r.block();
    REQUIRE(r.ons().size() == 1);
    CHECK(r.ons()[0].e.key == 65);

    Rig s;
    s.stage->setKey(9, true); // A minor
    s.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}, {fxp::pitch::Scale, 1}});
    s.on(0, 57, 100, 1); // A → C
    s.on(1, 59, 100, 2); // B → D
    s.block();
    REQUIRE(s.ons().size() == 2);
    CHECK(s.ons()[0].e.key == 60);
    CHECK(s.ons()[1].e.key == 62);
}

TEST_CASE("MIDI FX chain: slots in series (FX1 → FX2 → FX3), a bypassed slot passes notes", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 3}, {fxp::echo::Repeats, 2}, {fxp::echo::Feedback, 0}});
    r.slot(1, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    r.on(0, 60, 100, 1);
    r.steps(3.0);
    auto n = r.ons();
    REQUIRE(n.size() == 3);
    for (const auto& x : n)
        CHECK(x.e.key == 72); // the echoes went through PITCH too

    Rig b;
    b.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    auto im = b.stage->trackSettings(0, 0);
    im[0].bypass = true;
    b.stage->setTrack(0, 0, im);
    b.block();
    CHECK(b.stage->routed() == 0); // only a bypassed slot: the direct path
    b.slot(2, fxp::Type::Velocity, {{fxp::velocity::Offset, -10}});
    b.on(b.t, 60, 100, 1);
    b.block();
    REQUIRE(b.ons().size() == 1);
    CHECK(b.ons()[0].e.key == 60);
    CHECK(b.ons()[0].e.vel == 90);
}

TEST_CASE("MIDI FX STOP drops the queues; a type change keeps what was queued; slots emptied let a tail ring", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 6}}); // 1/8, 3 repeats
    r.on(0, 60, 100, 1);
    r.block();
    CHECK(r.stage->chain(0).pending());
    r.playing = false;
    r.stopNext = true;
    r.steps(8.0);
    CHECK(r.ons().size() == 1); // the echoes never played

    Rig t;
    t.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 6}});
    t.on(0, 60, 100, 1);
    t.block();
    auto im = t.stage->trackSettings(0, 0);
    im[0] = {};
    t.stage->setTrack(0, 0, im); // slot emptied: the queue still rings out
    t.steps(8.0);
    CHECK(t.ons().size() == 4);
    t.out.clear();
    t.block();
    CHECK(t.stage->routed() == 0); // nothing left: the track is back on the direct path
}

TEST_CASE("MIDI FX ARP STOP: the sequencer's notes leave, held live notes stay", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Arp, {});
    r.on(0, 60, static_cast<int>(64 * r.sps()), 1);                // a long sequencer note
    r.on(0, 64, -1, 2, 100, 0, engine::notes::mfx::FromLive);     // a held pad
    r.steps(2.0);
    r.playing = false;
    r.stopNext = true;
    r.out.clear();
    r.steps(4.0); // stopped: the arp free-runs on the held pad alone
    REQUIRE(! r.ons().empty());
    for (const auto& n : r.ons())
        CHECK(n.e.key == 64);
}

TEST_CASE("MIDI FX random: the same from every PLAY, per track and slot", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Pitch, {{fxp::pitch::Random, 12}});
    auto pass = [&r] {
        r.out.clear();
        for (int i = 0; i < 8; ++i)
            r.on(r.t + i * 200, 60, 100, static_cast<std::uint32_t>(100 + i));
        r.blocks(30);
        std::vector<int> k;
        for (const auto& n : r.ons())
            k.push_back(n.e.key);
        return k;
    };
    const auto a = pass();
    r.playing = false;
    r.stopNext = true;
    r.block();
    r.playing = true;
    const auto b = pass(); // PLAY again: reseeded
    CHECK(a == b);
    CHECK(std::any_of(a.begin(), a.end(), [](int k) { return k != 60; }));
}

TEST_CASE("MIDI FX: queued echoes age off route and follow a live exchange until flushed", "[midifx][idle]")
{
    Rig r;
    r.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 6}});
    r.on(0, 60, 100, 1);
    r.block();
    REQUIRE(r.stage->chain(0).pending());
    auto image = r.stage->trackSettings(0, 0);
    image[0].bypass = true;
    r.stage->setTrack(0, 0, image);
    r.noteTracks = 0;
    r.steps(2.5); // the first eighth-note repeat is due, but the track cannot take notes
    REQUIRE(r.ons().size() == 1);
    CHECK(r.stage->routed() == 0);
    r.stage->exchangeTracks(0, 0, 15, true);
    r.noteTracks = 0x8001;
    r.block();
    REQUIRE(r.ons().size() == 2);
    CHECK(r.ons().back().e.track == 15);
    CHECK(r.stage->routed() == 0x8000);
    REQUIRE(r.stage->chain(15).pending());
    r.stage->flushTrack(15);
    r.block();
    CHECK(r.stage->routed() == 0);
    r.steps(8.0);
    CHECK(r.ons().size() == 2);
}

TEST_CASE("Extended MIDI effects keep releases, time and pitch", "[midifx]")
{
    using T = fxp::Type;
    Rig r;
    SECTION("Harmonizer and stack release every live voice even after a parameter edit")
    {
        for (auto type : {T::Harmonize, T::Stack})
        {
            Rig chord;
            chord.slot(0, type);
            chord.on(0, 60, -1, 999);
            chord.block();
            const auto n = chord.out.size();
            REQUIRE(n == (type == T::Stack ? 2u : 3u));
            chord.slot(0, T::Pitch);
            chord.off(kN, 999);
            chord.block();
            REQUIRE(chord.out.size() == 2 * n);
            for (std::size_t i = 0; i < n; ++i)
                CHECK(std::any_of(chord.out.begin() + static_cast<std::ptrdiff_t>(n), chord.out.end(),
                                  [&](const Note& a) { return a.e.id == chord.out[i].e.id && a.e.kind == engine::notes::mfx::Off; }));
        }
    }
    SECTION("A short harmony releases inside the same block")
    {
        r.slot(0, T::Harmonize);
        r.on(1, 60, -1, 901);
        r.off(12, 901);
        r.block();
        REQUIRE(r.out.size() == 6);
        for (std::size_t i = 3; i < r.out.size(); ++i)
        {
            CHECK(r.out[i].e.kind == engine::notes::mfx::Off);
            CHECK(r.out[i].at == 12);
        }
    }
    SECTION("Key quantizer and every second note")
    {
        r.slot(0, T::Quantize, {{0,1},{1,1}});
        r.slot(1, T::Chance, {{0,100},{1,2}});
        for (int i = 0; i < 3; ++i)
            r.on(i, 61 + i, 90, 20 + i);
        r.block();
        REQUIRE(r.out.size() == 2);
        CHECK(r.out[0].e.key == 60);
        CHECK(r.out[1].e.key == 62);
    }
    SECTION("Strum delays the higher note across blocks")
    {
        r.slot(0, T::Strum, {{0,10}});
        r.on(0, 67, 44, 42);
        r.on(0, 60, 44, 43);
        r.blocks(8);
        REQUIRE(r.out.size() == 2);
        CHECK(r.out[0].e.key == 60);
        CHECK(r.out[1].at == 441);
    }
    SECTION("Delay feedback changes interval and note")
    {
        r.slot(0, T::Delay, {{0,120},{2,2},{4,2},{6,60}});
        r.on(0, 60, 50, 9);
        r.blocks(230);
        REQUIRE(r.out.size() == 3);
        CHECK(r.out.back().at == 13781);
        CHECK(r.out.back().e.key == 64);
    }
    SECTION("Play FX scales lengths and the sequencer rate")
    {
        r.slot(0, T::Play, {{0,8},{2,75}});
        r.on(0, 60, 100, 3);
        r.block();
        CHECK(r.stage->stretch(0) == 2.0);
        REQUIRE(r.out.size() == 1);
        CHECK(r.out[0].e.len == 150);
    }
    SECTION("Only the first enabled Play FX stretches a note, even across bypass")
    {
        r.slot(0, T::Play, {{0, 8}}); // 200%
        r.slot(2, T::Play, {{0, 10}, {2, 75}}); // 400% held in reserve, 75% gate active
        r.on(0, 60, 100, 1);
        r.block();
        CHECK(r.stage->stretch(0) == 2.0);
        REQUIRE(r.out.size() == 1);
        CHECK(r.out[0].e.len == 150);
        auto image = r.stage->trackSettings(0, 0);
        image[0].bypass = true;
        r.stage->setTrack(0, 0, image);
        r.on(kN, 60, 100, 2);
        r.block();
        CHECK(r.stage->stretch(0) == 4.0);
        REQUIRE(r.out.size() == 2);
        CHECK(r.out[1].e.len == 300);
    }
    SECTION("Grid offsets are per cell")
    {
        r.slot(0, T::Grid);
        auto image = r.stage->trackSettings(0,0);
        image[0].groove[0] = 7;
        r.stage->setTrack(0,0,image);
        r.on(0,60,100,1);
        r.on(5513,60,100,2);
        r.blocks(88);
        REQUIRE(r.out.size() == 2);
        CHECK(r.out[0].e.key == 67);
        CHECK(r.out[1].e.key == 60);
    }
    SECTION("Humanize stays inside the selected ranges")
    {
        r.slot(0, T::Humanize);
        r.on(0,60,100,1);
        r.blocks(8);
        REQUIRE(r.out.size() == 1);
        CHECK(r.out.front().at <= 353);
        CHECK(std::abs(r.out.front().e.vel - 100) <= 10);
    }
}

TEST_CASE("Live MIDI FX release every child after the last slot is bypassed", "[midifx][held]")
{
    Rig r;
    r.slot(0, GENERATE(fxp::Type::Harmonize, fxp::Type::Stack));
    r.on(0, 60, -1, 901);
    r.block();
    const auto voices = r.out.size();
    REQUIRE(voices > 1);
    auto image = r.stage->trackSettings(0, 0);
    image[0].bypass = true;
    r.stage->setTrack(0, 0, image);
    r.off(kN + 12, 901);
    r.block();
    REQUIRE(r.out.size() == 2 * voices);
    for (std::size_t i = 0; i < voices; ++i)
        CHECK(std::count_if(r.out.begin(), r.out.end(), [&](const Note& n) {
            return n.e.kind == engine::notes::mfx::Off && n.e.id == r.out[i].e.id && n.at == kN + 12;
        }) == 1);
    r.block();
    CHECK(r.stage->routed() == 0);
}

TEST_CASE("Strum keeps a finite gate when key up overtakes an attack in its delivery block", "[midifx][held]")
{
    const int ms = GENERATE(1, 2, 10);
    Rig r;
    r.slot(0, fxp::Type::Strum, {{0, ms}});
    r.on(0, 60, -1, 901);
    r.on(0, 64, -1, 902);
    const int attack = ms * 44100 / 1000;
    const int release = attack - 4;
    r.off(release, 902, 64);
    r.blocks(attack / kN + 2);
    REQUIRE(r.out.size() == 2);
    CHECK(r.out.back().e.key == 64);
    CHECK(r.out.back().at == attack);
    CHECK(r.out.back().e.len == release);
}

TEST_CASE("MIDI FX ARP alternate repeats the endpoints in pitch or arrival order", "[midifx]")
{
    const auto played = GENERATE(0, 1);
    Rig r;
    r.slot(0, fxp::Type::Arp, {{fxp::arp::Mode, fxp::arp::Alternate}, {fxp::arp::Order, played}});
    const int len = static_cast<int>(6 * r.sps());
    r.on(0, 67, len, 10);
    r.on(0, 60, len, 11);
    r.on(0, 64, len, 12);
    r.steps(6);
    std::vector<int> keys;
    for (const auto& note : r.ons())
        keys.push_back(note.e.key);
    if (played)
        CHECK(keys == std::vector<int>{67, 60, 64, 64, 60, 67});
    else
        CHECK(keys == std::vector<int>{60, 64, 67, 67, 64, 60});
}

TEST_CASE("MIDI FX Quantizer follows project key and respects snap direction", "[midifx]")
{
    const auto mode = GENERATE(0, 1, 2);
    Rig r;
    r.slot(0, fxp::Type::Quantize, {{2, mode}});
    r.stage->setKey(-1, false);
    r.on(0, 61, 50, 1);
    r.block();
    REQUIRE(r.out.size() == 1);
    CHECK(r.out[0].e.key == 61);
    r.stage->setKey(0, false);
    r.on(kN, 61, 50, 2);
    r.block();
    REQUIRE(r.out.size() == 2);
    CHECK(r.out[1].e.key == (mode == 1 ? 62 : 60));
}

TEST_CASE("MIDI FX Chance handles zero and full probability at EVERY three", "[midifx]")
{
    const auto percent = GENERATE(0, 100);
    Rig r;
    r.slot(0, fxp::Type::Chance, {{0, percent}, {1, 3}});
    for (int i = 0; i < 7; ++i)
        r.on(i, 60 + i, 8, static_cast<std::uint32_t>(100 + i));
    r.block();
    std::vector<int> keys;
    for (const auto& n : r.ons())
        keys.push_back(n.e.key);
    if (percent)
        CHECK(keys == std::vector<int>{60, 63, 66});
    else
        CHECK(keys.empty());
}

TEST_CASE("MIDI FX Strum descending order and velocity ramp", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Strum, {{0, 10}, {1, 1}, {2, -20}});
    r.on(0, 60, 50, 1);
    r.on(0, 67, 50, 2);
    r.on(0, 64, 50, 3);
    r.blocks(16);
    auto notes = r.ons();
    REQUIRE(notes.size() == 3);
    for (int i = 0; i < 3; ++i)
    {
        const auto& n = notes[static_cast<std::size_t>(i)];
        CHECK(n.at == 441 * i);
        CHECK(n.e.vel == 100 - 20 * i);
    }
    CHECK(notes[0].e.key == 67);
    CHECK(notes[1].e.key == 64);
    CHECK(notes[2].e.key == 60);
}

TEST_CASE("MIDI FX Humanize timing velocity and duration stay inside the controls", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Humanize, {{0, 30}, {1, 40}, {2, 50}});
    for (int i = 0; i < 64; ++i)
        r.on(1500 * i, 60, 100, static_cast<std::uint32_t>(100 + i));
    r.blocks(1501);
    auto notes = r.ons();
    REQUIRE(notes.size() == 64);
    for (int i = 0; i < 64; ++i)
    {
        const auto& n = notes[static_cast<std::size_t>(i)];
        CHECK(n.at >= 1500 * i);
        CHECK(n.at <= 1500 * i + 1323);
        CHECK(n.e.vel >= 60);
        CHECK(n.e.vel <= 127);
        CHECK(n.e.len >= 50);
        CHECK(n.e.len <= 150);
    }
}

TEST_CASE("MIDI FX Unison adds octave and harmony while dropping impossible pitches", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Stack, {{0, 3}, {1, 1}, {2, -7}, {3, 7}});
    r.on(0, 60, 100, 20);
    r.on(1, 126, 100, 21);
    r.block();
    std::vector<int> keys;
    for (const auto& n : r.ons())
        keys.push_back(n.e.key);
    std::sort(keys.begin(), keys.end());
    CHECK(keys == std::vector<int>{53, 60, 60, 60, 67, 72, 119, 126, 126, 126});
}

TEST_CASE("MIDI FX Harmonizer dry off, two intervals and voice level", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Harmonize, {{0, 3}, {1, 7}, {2, 0}, {3, 0}, {4, 50}, {5, 0}});
    r.on(0, 60, 100, 4);
    r.block();
    auto notes = r.ons();
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].e.key == 63);
    CHECK(notes[1].e.key == 67);
    CHECK(notes[0].e.vel == 50);
    CHECK(notes[1].e.vel == 50);
}

TEST_CASE("MIDI FX Delay repeat level and gate feedback", "[midifx]")
{
    Rig r;
    r.slot(0, fxp::Type::Delay, {{0, 120}, {1, 127}, {2, 2}, {3, -20}, {4, 0}, {5, -50}});
    r.on(0, 60, 200, 1);
    r.steps(3);
    auto notes = r.ons();
    REQUIRE(notes.size() == 3);
    CHECK(notes[1].e.len == 200);
    CHECK(notes[2].e.len == 100);
    CHECK(notes[1].e.vel == 100);
    CHECK(notes[2].e.vel == 80);
}
