// DRUM MACHINE: one GENERATE track plays the whole kit, each drum as a note of its own. It has to be the kit that eight
// GENERATE tracks play: the same strokes, times, velocities, rolls and note ends, whatever happens meanwhile.
#include "SeqRig.h"

#include "engine/seq/DrumMachine.h"
#include "model/Generative.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <utility>
#include <vector>

using namespace engine::seq;
using namespace model;
using engine::notes::NoteKind;

namespace
{
constexpr int kTrack = 11; // the kit's track, away from the player's own tracks 0–7
constexpr int kDrumCount = drums::kDrums;
constexpr drums::Kit kNotes{true, 0, {36, 38, 39, 42, 46, 70, 63, 45}};

// A written step plays NOTE, 36 without a lock, and NOTE2–8 above or below it.
StepNotes writtenNotes(const void*, int, int, const engine::notes::LockSet* locks, int velocity) noexcept
{
    StepKeys keys{36, -1, -1, -1, -1, -1, -1, -1};
    float note = 0.0f;
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (locks != nullptr && locks->values != nullptr && locks->get(static_cast<int>(kNoteSlots[i]), note))
            keys[i] = i == 0 ? static_cast<int>(note) : note != 0.0f ? keys[0] + static_cast<int>(note) : -1;
    return {keys, velocity};
}

struct Stroke
{
    std::int64_t frame = 0;
    int drum = 0, velocity = 0, source = 0;
    std::int64_t end = -1; // its note's end, -1 = none yet
    friend auto operator<=>(const Stroke&, const Stroke&) = default;
};

// One track with the mode, or the eight tracks it stands for.
struct Player : seqtest::Rig
{
    PerfStage rolls;
    std::unique_ptr<DrumMachines> kits; // null = eight tracks
    drums::Kit kit = kNotes;
    std::vector<StepKeys> keys; // of each hit. Its locks may only be lent for the block
    int crowd = 0;              // other tracks' events in each block

    explicit Player(bool machine)
    {
        rolls.prepare(clock.sampleRate);
        rolls.setSequencer(&seq);
        if (! machine)
            return;
        kits = std::make_unique<DrumMachines>();
        kits->prepare(clock.sampleRate);
        kits->setStepKeys({&writtenNotes, nullptr});
        kits->make(kTrack);
        seq.setDrumMachines(kits.get());
    }
    template <typename Set> void each(Set&& set) // a track setting
    {
        if (kits)
            return set(kTrack);
        for (int d = 0; d < kDrumCount; ++d)
            set(d);
    }
    void setKit(int scene, const GenSpec& track)
    {
        if (kits)
        {
            auto g = track;
            g.drums = kit.on;
            kits->setKit(scene, kTrack, kit);
            seq.setGenerative(scene, kTrack, g);
            return;
        }
        for (int d = 0; d < kDrumCount; ++d)
            seq.setGenerative(scene, d, kit.on ? drums::voiceOf(track, kit, d) : GenSpec{});
    }
    void perform(int key, int value)
    {
        if (kits)
            kits->perform(seq, key, value);
        else
            seq.perform(key, value);
    }
    void block()
    {
        lastBlockStart = clock.block * engine::kBlockFrames;
        const auto ctx = clock.next();
        sw.process(ctx, timing, transport, mixer, switchEvents);
        for (int i = 0; i < crowd; ++i)
            router.push({.kind = NoteKind::LockOnly});
        const bool runs = kits && kits->begin(seq, rolls, timing, ctx.playing);
        if (runs)
        {
            kits->collect(ctx, timing, router);
            kits->sendEnds(router);
        }
        seq.collect(ctx, timing, router);
        rolls.process(ctx, timing, router);
        if (runs)
            kits->send(router);
        for (const auto& e : router.pendingEvents())
        {
            hits.push_back({lastBlockStart + e.frame, e});
            keys.push_back(writtenNotes(nullptr, 0, 0, e.locks, 0).keys);
        }
        router.process();
        rolls.afterRouter(router);
    }
    std::vector<Stroke> strokes() const
    {
        std::vector<Stroke> out;
        std::multimap<std::int32_t, std::size_t> sounding;
        for (std::size_t n = 0; n < hits.size(); ++n)
        {
            const auto& [frame, e] = hits[n];
            if (e.kind == NoteKind::Off)
            {
                const auto [from, to] = sounding.equal_range(e.noteId);
                for (auto it = from; it != to; ++it)
                    out[it->second].end = frame;
                sounding.erase(from, to);
                continue;
            }
            if (e.kind != NoteKind::On && e.kind != NoteKind::Half)
                continue;
            const auto strike = [&](int drum)
            {
                sounding.emplace(e.noteId, out.size());
                out.push_back({frame, drum, e.velocity, static_cast<int>(e.source), -1});
            };
            if (! kits)
            {
                strike(e.track);
                continue;
            }
            REQUIRE(e.track == kTrack);
            CHECK((e.absoluteNote < 0 || e.memberVelocity == e.velocity));
            if (e.absoluteNote >= 0)
                strike(kNotes.drumOf(e.absoluteNote));
            else
                for (std::size_t i = 0; i < keys[n].size(); ++i)
                    if (keys[n][i] >= 0 && (e.restNotes >> i & 1) == 0)
                        strike(kNotes.drumOf(keys[n][i]));
        }
        std::sort(out.begin(), out.end());
        return out;
    }
};

struct Pair
{
    Player eight{false}, machine{true};
    std::vector<std::pair<std::int64_t, std::int64_t>> edits; // each edit and pattern switch, and a step later
    std::vector<Stroke> loose;                                // what sameBut() let one side have alone
    void edited()
    {
        const auto at = eight.clock.block * engine::kBlockFrames;
        edits.emplace_back(at, at + static_cast<std::int64_t>(eight.clock.sampleRate * 15.0 / eight.clock.bpm));
    }
    template <typename Do> void both(Do&& run)
    {
        run(eight);
        run(machine);
    }
    void run(int blocks)
    {
        for (int i = 0; i < blocks; ++i)
        {
            both([](Player& p) { p.block(); });
            if (eight.timing.boundary.has)
                edited();
        }
    }
    void runUntilPpq(double ppq)
    {
        while (eight.clock.ppqAt(eight.clock.block) < ppq)
            run(1);
    }
    std::size_t same() // how many strokes, after checking that they are
    {
        const auto want = eight.strokes(), got = machine.strokes();
        REQUIRE(got.size() == want.size());
        for (std::size_t i = 0; i < want.size(); ++i)
        {
            CAPTURE(i, want[i].frame, want[i].drum, want[i].velocity, want[i].source, want[i].end, got[i].frame,
                    got[i].drum, got[i].velocity, got[i].source, got[i].end);
            REQUIRE(got[i] == want[i]);
        }
        CHECK(machine.seq.routerDropped() == 0);
        return want.size();
    }
    // The same for a kit with written steps. A step sounds once, for all its drums: when an edit moves the one that
    // plays, or gives back a drum it left out, a track of that drum's own does as it would alone. So either of the two
    // may have a stroke more in the step after an edit.
    std::size_t sameBut()
    {
        const auto want = eight.strokes(), got = machine.strokes();
        loose.clear();
        std::set_symmetric_difference(want.begin(), want.end(), got.begin(), got.end(), std::back_inserter(loose));
        for (const auto& s : loose)
        {
            CAPTURE(s.frame, s.drum, s.velocity, s.source, s.end);
            REQUIRE(std::any_of(edits.begin(), edits.end(),
                                [&](const auto& e) { return s.frame >= e.first && s.frame < e.second; }));
        }
        CHECK(machine.seq.routerDropped() == 0);
        return want.size();
    }
};

GenerativeSettings groove(int style)
{
    GenerativeSettings s;
    s.enabled = s.groove = true;
    s.feel = 60;
    s.roll = 50;
    s.style = style;
    s.seed = 3;
    return s;
}
// One step's strokes: two drums, or one twice. The kit's track has them as notes, the eight tracks a step each.
void write(model::Pattern& p, int step, unsigned drums, bool machine)
{
    const std::array<unsigned, 2> struck{drums & 7u, drums >> 3 & 7u};
    const auto at = static_cast<std::size_t>(step);
    if (machine)
    {
        if (p.cells[static_cast<std::size_t>(kTrack)][at].trig == Trig::Full)
            for (std::size_t i = 0; i < (struck[0] == struck[1] ? 1u : 2u); ++i)
                p.setLock({static_cast<std::uint8_t>(step), kTrack, kNoteSlots[i],
                           static_cast<double>(kNotes.notes[struck[i]] - (i == 0 ? 0 : kNotes.notes[struck[0]]))});
        return;
    }
    for (unsigned d = 0; d < static_cast<unsigned>(kDrumCount); ++d)
        if (d != struck[0] && d != struck[1])
            p.cells[d][at] = {};
}
model::Pattern empty(int length = 16)
{
    model::Pattern p;
    p.length = length;
    return p;
}
} // namespace

TEST_CASE("DRUM MACHINE plays every KIT STYLE as eight tracks do", "[generative][drums]")
{
    for (int style = 0; style < static_cast<int>(kGenStyles.size()); ++style)
    {
        CAPTURE(kGenStyles[static_cast<std::size_t>(style)]);
        Pair pair;
        pair.both(
            [&](Player& p)
            {
                p.setPattern(0, 0, empty());
                p.each([&](int t) { p.seq.setGateSteps(0, t, 1.0f); });
                p.setKit(0, specFrom(groove(style)));
                p.clock.play();
            });
        pair.runUntilPpq(16.0);
        pair.both([](Player& p) { p.clock.stop(); });
        pair.run(2);
        CHECK(pair.same() > 60);
    }
}

TEST_CASE("CATCH BAR repeats what a DRUM MACHINE played of a bar it came in on", "[generative][drums]")
{
    Player p(true);
    p.setPattern(0, 0, empty());
    p.each([&](int t) { p.seq.setGateSteps(0, t, 0.5f); });
    auto other = specFrom(groove(2));
    p.seq.setGenerative(0, 0, other); // GENERATE on another track
    p.clock.play();
    const auto to = [&](double ppq)
    {
        while (p.clock.ppqAt(p.clock.block) < ppq)
            p.block();
    };
    to(5.3);
    p.setKit(0, specFrom(groove(1)));
    to(8.4);
    p.perform(3, 0);
    REQUIRE(p.seq.caught());
    to(20.1);
    const auto bar = [&](int n)
    {
        std::vector<std::pair<long, int>> hits;
        const double frames = p.clock.sampleRate * 240.0 / p.clock.bpm;
        for (const auto& [frame, e] : p.hits)
            if (const auto at = std::lround(static_cast<double>(frame) / frames * 960);
                e.track == kTrack && e.absoluteNote >= 0 && at / 960 == n)
                hits.emplace_back(at % 960, e.absoluteNote);
        std::ranges::sort(hits);
        return hits;
    };
    CHECK(bar(1).size() > 4);
    CHECK(bar(3) == bar(1));
    CHECK(bar(4) == bar(1));
    p.perform(3, 0);
    CHECK_FALSE(p.seq.caught());
    to(26);
    CHECK(bar(5).size() > bar(1).size());
}

TEST_CASE("DRUM MACHINE keeps to the kit through edits, gestures, switches and stops", "[generative][drums]")
{
    std::size_t strokes = 0, loose = 0;
    for (unsigned round = 0; round < 60; ++round)
    {
        CAPTURE(round);
        std::mt19937 rng(round * 104723u + 7u);
        const auto R = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
        // PLAY leaves the written steps out, so the eight tracks have none. GATE opens them, on every drum. ADD and
        // MY PARTS play each note as a stroke of its drum. With GENERATE off the kit's track plays its steps as any
        // track does: that takes a round without them, or one where the eight tracks have the same notes.
        enum Way
        {
            Nothing,
            Rests,
            Gates,
            Adds,
            Parts,
            Ways
        };
        const int way = static_cast<int>(round % Ways);
        const bool strokesOf = way == Adds || way == Parts;
        // A drum that is switched off is a track whose GENERATE is off, but for two things. In GATE it is silent, where
        // the track would play its steps. And DRIFT still times its written notes, as notes of the kit's track.
        const bool drifts = ! strokesOf || round / Ways % 2 == 0, dropsDrums = way < Gates || ! drifts;
        const auto settings = [&]
        {
            auto s = groove(R(static_cast<int>(kGenStyles.size())));
            s.enabled = way == Rests || way == Gates || R(8) != 0;
            s.feel = R(4) ? R(101) : 0;
            s.roll = R(3) ? R(101) : 0;
            s.beat = R(kGenBeatPicks);
            s.nextBeat = R(kGenBeatPicks);
            s.morph = R(3) * 50;
            s.travel = R(4) ? 0 : R(5);
            s.groove = R(4) != 0;
            s.woggle = R(2) * R(101);
            s.seed = R(4);
            s.hits = R(17);
            s.length = R(3) ? 16 : R(33);
            s.activity = R(2) ? 50 : R(101);
            s.phrase = R(3) ? 0 : R(256);
            s.drift = R(5) || ! drifts ? 0 : R(101);
            s.pocket = R(5) ? 0 : R(49) - 24;
            s.kitCell = R(3) == 0;
            s.cell = R(3) ? 0 : R(kGenCells);
            s.listen = R(5) ? 0 : 1 + R(16);
            s.route = way == Gates ? GenRoute::Gate : way == Adds ? GenRoute::Add : GenRoute::Play;
            s.mine = way == Parts;
            return specFrom(s);
        };
        const auto pattern = [&]
        {
            auto p = empty(R(2) ? 16 : 4 + R(60));
            auto& loops = p.loops;
            loops.length.fill(R(3) ? 0 : 1 + R(p.length));
            loops.rate.fill(static_cast<TrackRate>(R(3) ? 0 : R(6)));
            for (int s = 0; s < p.length; ++s)
                if (R(3) == 0)
                    for (auto& cells : p.cells)
                    {
                        cells[static_cast<std::size_t>(s)].trig = Trig::Full;
                        cells[static_cast<std::size_t>(s)].velocity = static_cast<std::uint8_t>(20 + 5 * (s % 20));
                    }
            return p;
        };
        Pair pair;
        const auto put = [&](int s, int i)
        {
            const auto made = pattern();
            const auto drums = static_cast<unsigned>(rng());
            pair.both(
                [&](Player& p)
                {
                    auto own = made;
                    for (int t = 0; t < base::kTracks; ++t)
                        if (p.kits ? t != kTrack || way == Nothing : t >= kDrumCount || way < Gates)
                            own.cells[static_cast<std::size_t>(t)] = {};
                    for (int step = 0; strokesOf && step < own.length; ++step)
                        write(own, step, drums >> step % 24, p.kits != nullptr);
                    p.setPattern(s, i, own);
                });
        };
        for (const int s : {0, 1})
        {
            for (const int i : {0, 1})
                put(s, i);
            const auto g = settings();
            pair.both([&](Player& p) { p.setKit(s, g); });
            pair.both([&](Player& p) { p.each([&](int t) { p.seq.setGateSteps(s, t, 0.5f); }); });
        }
        const int swing = R(2) * R(100);
        pair.both(
            [&](Player& p)
            {
                p.seq.setSwing(swing);
                p.seq.setChanceSeed(round);
                p.clock.play();
            });
        for (int edit = 0; edit < 40; ++edit)
        {
            pair.run(R(500));
            pair.edited();
            const int s = R(2), value = R(5), at = R(95) - 47, chance = R(101);
            const auto g = settings();
            const auto each = [&](auto&& set) { pair.both([&](Player& p) { p.each([&](int t) { set(p, t); }); }); };
            switch (R(12))
            {
            case 0:
            case 1:
                pair.both([&](Player& p) { p.setKit(s, g); });
                break;
            case 2:
                pair.both(
                    [&](Player& p)
                    {
                        p.kit.off = static_cast<std::uint8_t>(dropsDrums ? chance : 0);
                        p.setKit(s, g);
                    });
                break;
            case 3:
                pair.both([&](Player& p) { p.sw.request(s, value & 1); });
                break;
            case 4:
                put(s, value & 1);
                break;
            case 5:
                pair.both([&](Player& p) { p.perform(0, value); });
                break;
            case 6:
                pair.both([&](Player& p) { p.perform(1, chance); });
                break;
            case 7:
                pair.both([&](Player& p) { p.perform(2 + value % 2, 0); });
                break;
            case 8:
                pair.both([&](Player& p) { p.clock.setTempo(60.0 + chance); });
                break;
            case 9:
                each([&](Player& p, int t) { p.seq.setTrackOffset(s, t, value ? 0 : at); });
                break;
            case 10: // it falls for a whole written step, so for every track on its own
                each([&](Player& p, int t) { p.seq.setTrackProbability(s, t, value || strokesOf ? 100 : chance); });
                break;
            default:
                pair.both([](Player& p) { p.clock.stop(); });
                pair.run(value);
                pair.both([](Player& p) { p.clock.play(); });
            }
        }
        strokes += strokesOf ? pair.sameBut() : pair.same();
        loose += pair.loose.size();
    }
    CHECK(strokes > 10000);
    CHECK(loose * 2000 < strokes);
}

TEST_CASE("A track exchange ends JAM's gestures for a DRUM MACHINE as for eight tracks", "[generative][drums]")
{
    for (const int scene : {0, 1})
        for (int key = 0; key < 4; ++key)
            for (const int value : {1, 2, 3, 4})
            {
                CAPTURE(scene, key, value);
                Pair pair;
                pair.both(
                    [&](Player& p)
                    {
                        p.setPattern(0, 0, empty());
                        p.each([&](int t) { p.seq.setGateSteps(0, t, 0.5f); });
                        p.setKit(0, specFrom(groove(1)));
                        p.clock.play();
                    });
                pair.runUntilPpq(9.0);
                pair.both([&](Player& p) { p.perform(key, key == 1 ? 25 * value : value); });
                pair.runUntilPpq(10.0 + value);
                pair.both(
                    [&](Player& p)
                    {
                        p.seq.exchangeTracks(scene, 13, 14, scene == 0);
                        if (p.kits)
                            p.kits->exchangeTracks(scene, 13, 14, scene == 0);
                    });
                pair.runUntilPpq(17.0);
                pair.both([](Player& p) { p.perform(2, 0); }); // FILL counts its bar anew on both sides
                pair.runUntilPpq(28.0);
                CHECK(pair.same() > 60);
            }
}

TEST_CASE("DRUM MACHINE is in step again after edits while the transport stood still", "[generative][drums]")
{
    for (int round = 0; round < 24; ++round)
    {
        CAPTURE(round);
        Pair pair;
        pair.both(
            [&](Player& p)
            {
                p.setPattern(0, 0, empty());
                p.setPattern(0, 1, empty(32));
                p.setPattern(1, 0, empty(24));
                p.each([&](int t) { p.seq.setGateSteps(0, t, 1.5f); });
                p.setKit(0, specFrom(groove(round % 12)));
                p.setKit(1, specFrom(groove(3)));
                if (round % 3 != 0) // else its first block is a still one
                    p.clock.play();
            });
        pair.run(round % 3 * 700);
        pair.both([](Player& p) { p.clock.stop(); });
        pair.run(1 + round % 5 * 40);
        pair.both(
            [&](Player& p)
            {
                if (round & 1)
                    p.clock.setTempo(90.0 + round);
                if (round & 2)
                    p.seq.setSwing(100);
                if (round & 4)
                    p.each([&](int t) { p.seq.setTrackOffset(0, t, 7); });
                if (round & 8)
                    p.setKit(0, specFrom(groove((round + 5) % 12)));
                p.perform(0, round % 5);
                p.setPattern(0, 0, empty(16 + round % 3 * 8));
                p.sw.request(round % 4 == 3 ? 1 : 0, round % 4 == 1 ? 1 : 0);
            });
        pair.run(1 + round % 7);
        pair.both([&](Player& p) { p.clock.play(round % 4 * 1.25); });
        pair.run(3000);
        CHECK(pair.same() > 40);
    }
}

TEST_CASE("DRUM MACHINE loses no note's end in blocks without room", "[generative][drums]")
{
    Player p(true);
    p.setPattern(0, 0, empty());
    p.each([&](int t) { p.seq.setGateSteps(0, t, 64.0f); });
    auto s = groove(1);
    s.roll = 100;
    s.feel = 100;
    s.activity = 100;
    p.setKit(0, specFrom(s));
    p.clock.play();
    while (p.clock.ppqAt(p.clock.block) < 15.9)
        p.block();
    p.crowd = engine::notes::NoteRouter::kMaxEvents;
    while (p.clock.ppqAt(p.clock.block) < 31.0)
        p.block();
    p.crowd = 0;
    p.clock.stop();
    for (int i = 0; i < 40; ++i)
        p.block();
    const auto strokes = p.strokes();
    CHECK(strokes.size() > engine::notes::NoteRouter::kMaxEvents);
    CHECK(std::ranges::none_of(strokes, [](const Stroke& n) { return n.end < 0; }));
}

TEST_CASE("DRUM MACHINE works nothing out again for an edit it does not play", "[generative][drums]")
{
    seqtest::Rig r;
    PerfStage rolls;
    rolls.prepare(r.clock.sampleRate);
    rolls.setSequencer(&r.seq);
    r.setPattern(0, 0, empty());
    r.setPattern(0, 1, empty());
    r.setPattern(1, 0, empty());
    auto spec = specFrom(groove(1));
    spec.drums = spec.mine = true;
    r.seq.setGenerative(0, kTrack, spec);
    DrumMachine::Kits kits{};
    kits[0][kTrack] = kNotes;
    DrumMachine player(r.clock.sampleRate);
    engine::notes::NoteRouter scratch;
    scratch.prepare();
    r.clock.play();
    bool join = true;
    const auto written = [&] // how often its pattern was written in a few blocks
    {
        const auto before = player.sequencer().installs();
        for (int i = 0; i < 4; ++i)
        {
            const auto ctx = r.clock.next();
            r.sw.process(ctx, r.timing, r.transport, r.mixer, r.switchEvents);
            player.begin(r.seq, rolls, kits, {&writtenNotes, nullptr}, kTrack, r.timing, std::exchange(join, false));
            player.collect(ctx, r.timing, scratch, r.router);
            r.seq.collect(ctx, r.timing, r.router);
            r.router.process();
        }
        return player.sequencer().installs() - before;
    };
    CHECK(written() == 1);
    CHECK(written() == 0);
    r.setPattern(0, 1, empty()); // another pattern
    r.setPattern(1, 0, empty()); // another scene
    CHECK(written() == 0);
    auto edited = empty();
    edited.cells[2][5].trig = Trig::Full; // a track that plays no drum
    r.setPattern(0, 0, edited);
    CHECK(written() == 0);
    edited.cells[kTrack][5].trig = Trig::Full; // MY PARTS: a note of its own
    r.setPattern(0, 0, edited);
    CHECK(written() == 1);
    edited.cells[kTrack][5].velocity = 99;
    r.setPattern(0, 0, edited);
    CHECK(written() == 1);
    CHECK(written() == 0);
}
