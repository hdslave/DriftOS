// GENERATE's BASS, LEAD, CHORDS and TECHNO: their lines sit with the drums of the style, agree on one harmony, and
// reach every kind of track as notes of their own.
#include "SeqRig.h"

#include "engine/seq/DrumKit.h"
#include "engine/seq/GenNotes.h"
#include "engine/seq/GenPerformance.h"
#include "engine/seq/Generative.h"
#include "engine/seq/Sequencer.h"
#include "model/Generative.h"
#include "model/Scales.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <set>
#include <utility>
#include <vector>

using namespace seqtest;
using namespace engine::seq;
namespace kit = model::kit;

namespace
{
using Kit = std::array<GenSpec, base::kTracks>;
constexpr int kStyles = style::Count;

model::GenerativeSettings part(kit::Role role, int style, int beat)
{
    model::GenerativeSettings s;
    s.enabled = true;
    s.kitRole = role;
    s.style = style;
    s.beat = s.nextBeat = beat;
    s.feel = model::kGenFeelStart;
    s.hits = 4;
    s.length = 16;
    s.woggle = s.burst = s.roll = 0;
    return s;
}
Kit kitOf(std::vector<model::GenerativeSettings> parts)
{
    Kit tracks{};
    for (std::size_t i = 0; i < parts.size(); ++i)
        tracks[i] = specFrom(parts[i]);
    arrangeKit(tracks);
    return tracks;
}
// KICK, SNARE, CLOSED HAT, BASS, LEAD, CHORDS, TECHNO
enum Lane
{
    KickLane,
    SnareLane,
    HatLane,
    BassLane,
    LeadLane,
    ChordLane,
    TechnoLane,
    Lanes
};
std::vector<model::GenerativeSettings> band(int style, int beat)
{
    return {part(kit::Kick, style, beat), part(kit::Snare, style, beat), part(kit::Closed, style, beat),
            part(kit::Bass, style, beat), part(kit::Lead, style, beat),  part(kit::Chords, style, beat),
            part(kit::Techno, style, beat)};
}

// The line on a bare grid, straight and without a note of the player's.
GenNotes bareLine(const GenSpec& g, int phase, int span, GenClock clock, std::uint64_t seed = 0,
                  std::uint64_t starts = 0, bool slice = false)
{
    return sungOn(g, decide(g, false, phase, span, clock, seed, starts), slice, span, seed, starts, true,
                  [&](int i) { return GridStep{clock.advance(i), (phase + i) % span}; });
}

struct Sung
{
    int step;
    GenNotes notes;
    GenDecision decision;
};
std::vector<Sung> sung(const GenSpec& g, int bars = 4)
{
    std::vector<Sung> out;
    for (int s = 0; s < bars * base::kStepsPerBar; ++s)
    {
        const auto clock = GenClock{}.advance(s);
        const int phase = s % base::kStepsPerBar;
        if (const auto d = decide(g, false, phase, base::kStepsPerBar, clock, 0, 0); d.play)
            out.push_back({s, bareLine(g, phase, base::kStepsPerBar, clock), d});
    }
    return out;
}
int pitchClass(int key)
{
    return harmony::within(key);
}
unsigned strokes(const GenSpec& g, int bar)
{
    unsigned on = 0;
    for (int s = 0; s < base::kStepsPerBar; ++s)
        if (decide(g, false, s, base::kStepsPerBar, GenClock{}.advance(bar * base::kStepsPerBar + s), 0, 0).play)
            on |= 1u << s;
    return on;
}
} // namespace

TEST_CASE("Every melodic part plays in every style and beat, and leaves its drums alone", "[generative][notes]")
{
    for (int style = 0; style < kStyles; ++style)
        for (int beat = 0; beat < model::kGenBeatPicks; ++beat)
        {
            CAPTURE(style, beat);
            const auto all = band(style, beat);
            const auto with = kitOf(all), without = kitOf({all[0], all[1], all[2]});
            for (const auto lane : {KickLane, SnareLane, HatLane})
            {
                auto drum = with[lane];
                drum.kit.tune = {};
                CHECK(drum == without[lane]);
            }
            for (const auto lane : {BassLane, LeadLane, ChordLane, TechnoLane})
            {
                CAPTURE(lane);
                const auto line = sung(with[lane]);
                CHECK(line.size() >= 4);
                for (std::size_t i = 0; i < line.size(); ++i)
                {
                    const auto& n = line[i].notes;
                    CAPTURE(line[i].step, n.count, n.length);
                    CHECK(n.count >= (lane == ChordLane ? 2 : 1));
                    CHECK(n.count <= (lane == ChordLane ? 5 : 1));
                    CHECK(std::is_sorted(n.keys.begin(), n.keys.begin() + n.count));
                    CHECK(n.keys[0] >= (lane == BassLane ? 24 : 40));
                    CHECK(n.keys[static_cast<std::size_t>(n.count) - 1] <= (lane == BassLane ? 60 : 96));
                    CHECK(n.length > 0.0f);
                    // No line sounds over its own next note, or up to it: the same key would not start again.
                    if (i + 1 < line.size())
                        CHECK(static_cast<double>(n.length) <
                              line[i + 1].step - line[i].step +
                                  static_cast<double>(line[i + 1].decision.drift - line[i].decision.drift) /
                                      kGenDriftUnits);
                    CHECK(line[i].decision.ratchet < 2);
                    CHECK(line[i].decision.velocity >= 1);
                }
            }
        }
}

TEST_CASE("BASS stands with the kick", "[generative][notes]")
{
    int together = 0, kicks = 0;
    for (int style = 0; style < kStyles; ++style)
        for (int beat = 0; beat < model::kGenBeatPicks && lines::followsKick(style); ++beat)
            for (int line = 0; line < model::kGenLines; line += 5)
            {
                CAPTURE(style, beat, line);
                auto all = band(style, beat);
                all[BassLane].line = line;
                const auto tracks = kitOf(all);
                for (int bar = 0; bar < 2; ++bar)
                {
                    const unsigned kick = strokes(tracks[KickLane], bar), bass = strokes(tracks[BassLane], bar);
                    together += std::popcount(kick & bass);
                    kicks += std::popcount(kick);
                }
            }
    CHECK(together * 100 >= kicks * 95);

    // ... and with one the player wrote.
    KitSteps steps;
    const unsigned mine = 1u << 0 | 1u << 5 | 1u << 11;
    steps.fold(KickLane, base::kStepsPerBar, true, [&](int s) { return (mine >> s & 1u) != 0; });
    Kit tracks{};
    const auto all = band(style::Hats, 0);
    for (std::size_t i = 0; i < all.size(); ++i)
    {
        tracks[i] = specFrom(all[i]);
        tracks[i].mine = true;
    }
    tracks[KickLane].enabled = false;
    arrangeKit(tracks, steps);
    CHECK((strokes(tracks[BassLane], 0) & mine) == mine);
}

TEST_CASE("The parts of a kit share one harmony", "[generative][notes]")
{
    for (int style = 0; style < kStyles; ++style)
        for (int beat = 0; beat < style::kBeats; ++beat)
        {
            CAPTURE(style, beat);
            auto all = band(style, beat);
            for (const auto lane : {BassLane, LeadLane, ChordLane})
                all[lane].key = 9;
            all[LeadLane].key = 2; // CHORDS lead: they decide
            const auto tracks = kitOf(all);
            for (const auto& s : sung(tracks[ChordLane]))
            {
                const auto clock = GenClock{}.advance(s.step);
                const auto now = chordAt(tracks[ChordLane], clock),
                           next = barChord(tracks[ChordLane].kit.tune, s.step / 16 + 1);
                std::set<int> allowed;
                for (const auto& chord : {now, next})
                {
                    allowed.insert(pitchClass(9 + chord.root));
                    for (const int tone : chord.tones)
                        allowed.insert(pitchClass(9 + chord.root + tone));
                }
                for (int i = 0; i < s.notes.count; ++i)
                    CHECK(allowed.count(pitchClass(s.notes.keys[static_cast<std::size_t>(i)])) == 1);
            }
            CHECK(tracks[LeadLane].kit.tune.key == 9);
            // The first note of a bar's bass is a note of its chord.
            int last = -1;
            for (const auto& s : sung(tracks[BassLane]))
                if (s.step / 16 != std::exchange(last, s.step / 16) && s.step % 16 < 4)
                {
                    const auto chord = chordAt(tracks[BassLane], GenClock{}.advance(s.step));
                    const int above = pitchClass(s.notes.keys[0] - 9 - chord.root);
                    CAPTURE(s.step, above);
                    CHECK((above == 0 || above == chord.tones[0] || above == chord.tones[1] ||
                           above == chord.tones[2]));
                }
        }
}

TEST_CASE("KEY, SCALE and a chord picked for a bar hold in every style", "[generative][notes]")
{
    for (int scale = model::kGenScaleFirst + 1; scale <= model::scales::kScales; ++scale)
        for (int style = 0; style < kStyles; ++style)
        {
            CAPTURE(scale, style);
            const int key = (scale * 5 + style) % 12;
            auto all = band(style, scale % style::kBeats);
            for (const auto lane : {BassLane, LeadLane, ChordLane})
            {
                all[lane].key = key;
                all[lane].scale = scale;
                all[lane].motion = 100; // as far away as they go
                all[lane].chords = {0, 4, 0, 5};
            }
            const auto tracks = kitOf(all);
            const auto mask = model::scales::scaleMask(scale - model::kGenScaleFirst);
            for (const auto lane : {BassLane, LeadLane, ChordLane})
                for (const auto& s : sung(tracks[lane]))
                    for (int i = 0; i < s.notes.count; ++i)
                    {
                        const int note = s.notes.keys[static_cast<std::size_t>(i)];
                        CAPTURE(lane, s.step, note);
                        CHECK(harmony::has(mask, note - key));
                    }
        }
}

TEST_CASE("CHORDS leaves the root to BASS, and the AS-1 plays one note of them", "[generative][notes]")
{
    auto all = band(style::Lazy, 0); // ninths
    const auto together = kitOf(all);
    const auto alone = kitOf({all[ChordLane]});
    const auto chord = harmony::chordOf(alone[0].kit.tune, 0, 0);
    const auto has = [&](const GenNotes& n, int pitch)
    { return std::any_of(n.keys.begin(), n.keys.begin() + n.count, [&](int k) { return pitchClass(k) == pitch; }); };
    CHECK_FALSE(has(sung(together[ChordLane])[0].notes, chord.root));
    CHECK(has(sung(alone[0])[0].notes, chord.root));
    for (const auto sounds : {Sounds::OneKey, Sounds::OneSample})
    {
        auto g = together[ChordLane];
        g.sounds = sounds;
        for (const auto& s : sung(g))
            CHECK(s.notes.count == 1);
    }
    for (int size = 1; size < static_cast<int>(model::kGenTones.size()); ++size)
    {
        auto g = alone[0];
        g.tones = static_cast<std::uint8_t>(size);
        CHECK(sung(g)[0].notes.count == size + 1);
    }
}

TEST_CASE("LENGTH, MOVEMENT, OCTAVE and SAMPLE NOTE shape a line without moving its rhythm", "[generative][notes]")
{
    int ahead = 0; // bass notes on the next chord's root, before it
    for (int style = 0; style < kStyles; ++style)
    {
        CAPTURE(style);
        const auto tracks = kitOf(band(style, 0));
        for (const auto lane : {BassLane, LeadLane, ChordLane})
        {
            CAPTURE(lane);
            const auto base = sung(tracks[lane]);
            const auto turned = [&](auto change)
            {
                auto g = tracks[lane];
                change(g);
                const auto line = sung(g);
                REQUIRE(line.size() == base.size());
                for (std::size_t i = 0; i < line.size(); ++i)
                    CHECK(line[i].step == base[i].step);
                return line;
            };
            const auto dry = turned([](GenSpec& g) { g.noteLength = 0; }),
                       tied = turned([](GenSpec& g) { g.noteLength = 100; });
            for (std::size_t i = 0; i < base.size(); ++i)
            {
                CHECK(dry[i].notes.length <= base[i].notes.length);
                CHECK(tied[i].notes.length >= base[i].notes.length);
                CHECK(dry[i].notes.length < 5.0f);
            }
            const auto higher = turned([](GenSpec& g) { g.octave = 1; });
            for (std::size_t i = 0; i < base.size(); ++i)
                for (int k = 0; k < base[i].notes.count; ++k)
                    CHECK(higher[i].notes.keys[static_cast<std::size_t>(k)] ==
                          base[i].notes.keys[static_cast<std::size_t>(k)] + 12);
            for (int key = 0; key < 12; ++key)
            {
                const auto sample = turned(
                    [&](GenSpec& g)
                    {
                        g.sounds = Sounds::Sample;
                        g.sampleKey = static_cast<std::uint8_t>(key);
                    });
                for (std::size_t i = 0; i < base.size(); ++i)
                    for (int k = 0; k < sample[i].notes.count; ++k)
                    {
                        const int note = sample[i].notes.keys[static_cast<std::size_t>(k)];
                        CHECK(std::abs(note - kSampleKey) <= kSampleReach);
                        // The sample's own note is `key`. BASS may step into the next root from its other side.
                        if (lane == BassLane)
                        {
                            const int off = pitchClass(note + key - base[i].notes.keys[0]);
                            CHECK((off == 0 || ((off == 2 || off == 10) && base[i].step % 16 > 8)));
                        }
                    }
            }
            const auto still = turned([](GenSpec& g) { g.motion = 0; });
            const auto moving = turned([](GenSpec& g) { g.motion = 100; });
            int same = 0;
            for (std::size_t i = 0; i < base.size(); ++i)
                same += moving[i].notes.keys == still[i].notes.keys;
            CHECK(same < static_cast<int>(base.size()));
        }
        // MOVEMENT 0 leaves BASS on the root, and only steps into another chord.
        auto g = tracks[BassLane];
        g.motion = 0;
        for (const auto& s : sung(g))
        {
            const auto clock = GenClock{}.advance(s.step);
            const auto now = chordAt(g, clock), next = barChord(g.kit.tune, s.step / 16 + 1);
            const int note = pitchClass(s.notes.keys[0]);
            CAPTURE(s.step, note);
            CHECK((note == now.root || note == next.root));
            ahead += note != now.root;
        }
    }
    CHECK(ahead > 0);
}

TEST_CASE("LINE gives every part other lines of the same style", "[generative][notes]")
{
    for (int style = 0; style < kStyles; ++style)
        for (const auto lane : {BassLane, LeadLane, ChordLane, TechnoLane})
        {
            CAPTURE(style, lane);
            std::set<std::vector<int>> lines;
            for (int line = 0; line < model::kGenLines; ++line)
            {
                auto all = band(style, 0);
                all[lane].line = line;
                std::vector<int> notes;
                for (const auto& s : sung(kitOf(all)[lane]))
                    notes.insert(notes.end(), {s.step, s.notes.keys[0], static_cast<int>(s.notes.length * 100)});
                lines.insert(notes);
            }
            CHECK(lines.size() >= (style == style::Original ? model::kGenLines / 2 : model::kGenLines * 3 / 4));
        }
}

namespace
{
constexpr unsigned bits(std::initializer_list<int> steps)
{
    unsigned on = 0;
    for (const int step : steps)
        on |= 1u << step;
    return on;
}
unsigned drumsIn(const Kit& tracks, int bar) // the kick and the backbeat, without their ghosts
{
    const auto clock = GenClock{}.advance(bar * base::kStepsPerBar);
    return kitBar(tracks[KickLane], clock).part | kitBar(tracks[SnareLane], clock).part;
}
} // namespace

TEST_CASE("A stroke in the way of another part moves to the nearest free step, or goes", "[generative][notes]")
{
    static_assert(makeRoom(bits({2, 6}), bits({6}), 0, 0).hits == bits({2, 6}));
    static_assert(makeRoom(bits({2, 6}), bits({6}), 0, 0).loud == bits({6}));
    // After the kick, before it, or two steps on. Its accent goes along.
    static_assert(makeRoom(bits({4}), bits({4}), bits({4}), 0).hits == bits({5}));
    static_assert(makeRoom(bits({4}), bits({4}), bits({4}), 0).loud == bits({5}));
    static_assert(makeRoom(bits({4}), 0, bits({4, 5}), 0).hits == bits({3}));
    static_assert(makeRoom(bits({4}), 0, bits({3, 4, 5}), 0).hits == bits({6}));
    static_assert(makeRoom(bits({4}), 0, bits({3, 4, 5, 6}), 0).hits == 0);
    // It shares a step with a line of notes before it goes, and never with a drum.
    static_assert(makeRoom(bits({4}), 0, bits({4, 5}), bits({3, 6})).hits == bits({3}));
    static_assert(makeRoom(bits({4}), 0, 0, bits({4})).hits == bits({5}));
    // Two of them never meet, and the bar line holds.
    static_assert(makeRoom(bits({4, 5}), 0, bits({4}), 0).hits == bits({3, 5}));
    static_assert(makeRoom(bits({15}), 0, bits({14, 15}), 0).hits == 0);
    static_assert(makeRoom(bits({0}), 0, bits({0, 1, 2}), 0).hits == 0);
    SUCCEED();
}

TEST_CASE("TECHNO plays off the kick and the backbeat, whatever the rest does", "[generative][notes][techno]")
{
    int shared = 0, all = 0;
    for (int style = 0; style < kStyles; ++style)
        for (int beat = 0; beat < model::kGenBeatPicks; ++beat)
            for (const int line : {0, 1, 7, 23})
                for (const int activity : {50, 100})
                {
                    CAPTURE(style, beat, line, activity);
                    auto parts = band(style, beat);
                    parts[TechnoLane].line = line;
                    parts[TechnoLane].activity = activity;
                    parts[TechnoLane].rotate = line % 3;
                    const auto tracks = kitOf(parts);
                    int strokesInAll = 0;
                    for (int bar = 0; bar < 4; ++bar)
                    {
                        const unsigned own = strokes(tracks[TechnoLane], bar);
                        CAPTURE(bar, own, drumsIn(tracks, bar));
                        CHECK((own & drumsIn(tracks, bar)) == 0);
                        CHECK(std::popcount(own) <= (activity > 50 ? 13 : 12)); // sparse
                        strokesInAll += std::popcount(own);
                        if (activity == 50 && line == 0)
                        {
                            all += std::popcount(own);
                            shared += std::popcount(own & (strokes(tracks[BassLane], bar) |
                                                           strokes(tracks[ChordLane], bar)));
                        }
                    }
                    CHECK(strokesInAll >= 4);
                }
    CHECK(shared * 4 < all); // most of it is on steps nobody else has
}

TEST_CASE("TECHNO stays off the kick at every point of MORPH", "[generative][notes][techno]")
{
    for (int style = 1; style < kStyles; ++style)
        for (int beat = 0; beat < style::kBeats; ++beat)
        {
            const int next = (beat + 1) % style::kBeats;
            const auto alone = [&](int which)
            {
                const auto tracks = kitOf(band(style, which));
                std::vector<unsigned> bars;
                for (int bar = 0; bar < 4; ++bar)
                    bars.push_back(strokes(tracks[TechnoLane], bar));
                return bars;
            };
            for (int morph = 0; morph <= 100; morph += 10)
            {
                CAPTURE(style, beat, morph);
                auto parts = band(style, beat);
                for (auto& s : parts)
                {
                    s.nextBeat = next;
                    s.morph = morph;
                }
                const auto tracks = kitOf(parts);
                std::vector<unsigned> bars;
                for (int bar = 0; bar < 4; ++bar)
                {
                    bars.push_back(strokes(tracks[TechnoLane], bar));
                    CHECK((bars.back() & drumsIn(tracks, bar)) == 0);
                }
                if (morph == 0)
                    CHECK(bars == alone(beat)); // the beat it leaves plays as it does by itself
                if (morph == 100)
                    CHECK(bars == alone(next));
            }
        }
}

namespace
{
// Kits that differ in everything that moves a stroke. The same ones on every run.
struct Dice
{
    std::uint32_t state;
    int operator()(int below)
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<int>((state >> 16) % static_cast<std::uint32_t>(below));
    }
    bool one(int in) { return (*this)(in) == 0; }
};
struct Mixed
{
    Kit tracks{};
    KitSteps steps;
    std::array<std::uint64_t, Lanes> written{};
    int length = base::kStepsPerBar;
};
Mixed mixedKit(Dice& dice, bool plain)
{
    Mixed out;
    constexpr std::array kLengths{12, 16, 16, 24, 32, 64};
    out.length = plain ? 16 : kLengths[static_cast<std::size_t>(dice(static_cast<int>(kLengths.size())))];
    const int style = dice(kStyles), beat = dice(model::kGenBeatPicks), next = dice(model::kGenBeatPicks);
    const int morph = dice(2) * dice(101), travel = dice.one(8) ? 1 + dice(3) : 0;
    const int feel = std::array{0, 30, 50, 100}[static_cast<std::size_t>(dice(4))];
    const int phrase = dice.one(3) ? dice(256) : 0;
    // Whether FIXED keeps a voice out of the phrase. Loops of 12 and 24 steps share theirs: it goes by the bar line.
    const bool react = out.length % base::kStepsPerBar == 0 && dice.one(3);
    auto parts = band(style, beat);
    for (int i = 0; i < Lanes; ++i)
    {
        auto& s = parts[static_cast<std::size_t>(i)];
        const bool beats = i == KickLane || i == SnareLane;
        s.nextBeat = next;
        s.morph = morph;
        s.travel = travel;
        s.feel = feel;
        s.phrase = phrase;
        s.groove = s.phraseReact = react;
        if (plain)
            continue;
        if (dice.one(4))
            s.rotate = dice(16);
        if (dice.one(6))
            s.part = static_cast<model::GenPart>(dice(4));
        s.fixed = dice.one(6);
        if (dice.one(6))
            s.morph = dice(101);
        if (beats && out.length % base::kStepsPerBar == 0 && dice.one(6))
            s.phrase = 0; // it stays where it is while the others answer
        if (beats && dice.one(4))
        {
            s.kitCell = true;
            s.hits = 1 + dice(7);
            // A loop of twelve counts in threes, and an ANSWER moves its strokes in another way.
            s.length = out.length == 12 || dice.one(2) ? 16 : 0;
        }
        s.enabled = ! beats || ! dice.one(4);
        s.mine = beats && dice.one(3);
        if (i == TechnoLane)
        {
            s.line = dice(model::kGenLines);
            s.activity = 50 + dice(51);
        }
    }
    for (std::size_t i = 0; i < parts.size(); ++i)
    {
        out.tracks[i] = specFrom(parts[i]);
        if (i <= SnareLane && (! parts[i].enabled || parts[i].mine))
            for (int s = 0; s < out.length; ++s)
                out.written[i] |= std::uint64_t{dice.one(5)} << s;
        out.steps.fold(static_cast<int>(i), out.length, true, [&](int s) { return (out.written[i] >> s & 1u) != 0; });
    }
    arrangeKit(out.tracks, out.steps);
    return out;
}
// The steps where TECHNO plays on a kick or a backbeat, over eight bars. Their ghosts and the soft strokes that a
// phrase adds as it lifts do not count.
int meetings(const Kit& tracks, const Mixed& kit, int& own)
{
    int met = 0;
    for (int s = 0; s < 8 * base::kStepsPerBar; ++s)
    {
        const auto clock = GenClock{}.advance(s);
        const auto plays = [&](std::size_t lane)
        {
            auto g = tracks[lane];
            if (lane != TechnoLane)
            {
                g.kit.ghosts = false;
                if (barShape(g, clock) == 3 && (! g.turnaround || lastCount(clock).in))
                    g.activity = 38;
            }
            const bool stored = (kit.written[lane] >> s % kit.length & 1u) != 0;
            return decide(g, stored, s % kit.length, kit.length, clock, 0, 0).play;
        };
        if (! plays(TechnoLane))
            continue;
        ++own;
        met += plays(KickLane) || plays(SnareLane);
    }
    return met;
}
} // namespace

TEST_CASE("TECHNO never meets the kick or the backbeat, however the kit is turned", "[generative][notes][techno]")
{
    Dice dice{20261230};
    int silent = 0, total = 0;
    constexpr int kKits = 3000;
    for (int n = 0; n < kKits; ++n)
    {
        const auto kit = mixedKit(dice, false);
        const auto& g = kit.tracks[TechnoLane];
        const auto& kick = kit.tracks[KickLane];
        const auto& snare = kit.tracks[SnareLane];
        int own = 0;
        CAPTURE(n, kit.length, int{g.style}, int{g.beat}, int{g.nextBeat}, int{g.feel}, int{g.rotate}, int{g.part},
                int{g.phrase}, int{g.travel}, g.fixed, int{g.activity}, int{g.morph}, int{kick.morph},
                int{snare.morph});
        CAPTURE(kick.enabled, kick.mine, kick.kitCell, int{kick.hits}, int{kick.length}, int{kick.rotate},
                int{kick.part}, kick.fixed, kit.written[KickLane]);
        CAPTURE(snare.enabled, snare.mine, snare.kitCell, int{snare.hits}, int{snare.length}, int{snare.rotate},
                int{snare.part}, snare.fixed, kit.written[SnareLane]);
        CHECK(meetings(kit.tracks, kit, own) == 0);
        silent += own == 0;
        total += own;
    }
    // It still has something to say.
    CHECK(silent * 20 < kKits);
    CHECK(total > kKits * 8 * 2);
}

TEST_CASE("TECHNO never meets the kick or the backbeat in a JAM", "[generative][notes][techno][perform]")
{
    Dice dice{1230};
    for (int n = 0; n < 600; ++n)
    {
        const auto kit = mixedKit(dice, n % 2 == 0);
        for (const auto& [action, value] : {std::pair{0, 1}, {0, 2}, {0, 3}, {0, 4}, {2, 1}})
        {
            GenPerformance performance;
            performance.begin(0, 0, kit.tracks, 120);
            performance.control(action, value);
            performance.begin(0, 4, kit.tracks, 120);
            REQUIRE(performance.active);
            int own = 0;
            CAPTURE(n, action, value, kit.length);
            CHECK(meetings(performance.live, kit, own) == 0);
        }
    }
}

TEST_CASE("TECHNO stays off the kick and the backbeat of a DRUM MACHINE", "[generative][notes][techno]")
{
    Dice dice{808};
    drums::Kit all;
    all.on = true;
    all.notes = {36, 38, 39, 42, 46, 70, 75, 45};
    int silent = 0;
    for (int n = 0; n < 600; ++n)
    {
        const int style = dice(kStyles), beat = dice(model::kGenBeatPicks), next = dice(model::kGenBeatPicks);
        const int morph = dice(2) * dice(101);
        auto drums = part(kit::Off, style, beat), techno = part(kit::Techno, style, beat);
        for (auto* s : {&drums, &techno})
        {
            s->nextBeat = next;
            s->morph = morph;
            s->rotate = dice.one(2) ? dice(16) : 0;
            s->feel = std::array{0, 50, 100}[static_cast<std::size_t>(dice(3))];
        }
        if (dice.one(3))
            drums.part = static_cast<model::GenPart>(dice(4));
        if (dice.one(3)) // its percussion plays MY RHYTHM, and in CLAVE all of the kit follows it
        {
            drums.kitCell = true;
            drums.cell = 1 + dice(6);
            drums.style = style::Clave;
        }
        drums.style = dice.one(4) ? dice(kStyles) : style; // a kit in a style of its own
        Kit tracks{}, voices{};
        tracks[0] = specFrom(drums);
        tracks[0].drums = true;
        tracks[1] = specFrom(techno);
        arrangeKit(tracks);
        for (int d = 0; d < drums::kDrums; ++d)
            voices[static_cast<std::size_t>(d)] = drums::voiceOf(tracks[0], all, d);
        arrangeKit(voices);
        REQUIRE(strokes(voices[0], 0) != 0);
        unsigned own = 0;
        const bool half = drums.part == model::GenPart::Half; // of either beat: any of its strokes may play
        for (int bar = 0; bar < 4; ++bar)
        {
            CAPTURE(n, style, int{tracks[0].style}, beat, next, morph, bar, int{tracks[0].rotate},
                    int{tracks[1].rotate});
            const unsigned here = strokes(tracks[1], bar);
            own |= here;
            unsigned beats = 0;
            for (auto voice : voices)
            {
                voice.kit.ghosts = false;
                if (voice.role == kit::Kick || voice.role == kit::Snare || voice.role == kit::Clap)
                    beats |= strokes(voice, bar);
            }
            CHECK((here & beats) == 0);
            if (morph == 0 && ! half)
            {
                const int phrased = tracks[0].feel >= style::kPhrase ? bar : kStill;
                CHECK(turned(machineBeat(tracks[0], false, phrased), 16, tracks[0].rotate) == beats);
            }
        }
        silent += own == 0;
    }
    CHECK(silent < 60); // the rests of such a kit are strokes too, with PART on GHOST
}

TEST_CASE("TECHNO hears what the player wrote, and rhythms of the player's own", "[generative][notes][techno]")
{
    // MY PARTS is off, and the kick is written on another track.
    const auto kit = [](unsigned kick, bool mine = false)
    {
        auto parts = band(style::Funk, 0);
        parts[KickLane].enabled = false;
        KitSteps steps;
        steps.fold(KickLane, base::kStepsPerBar, true, [&](int s) { return (kick >> s & 1u) != 0; });
        Kit tracks{};
        for (std::size_t i = 0; i < parts.size(); ++i)
        {
            tracks[i] = specFrom(parts[i]);
            tracks[i].mine = mine;
        }
        arrangeKit(tracks, steps);
        return tracks;
    };
    std::set<unsigned> bars;
    for (const unsigned kick : {bits({0, 4, 8, 12}), bits({1, 5, 9, 13}), bits({2, 6, 10, 14}), bits({3, 7, 11, 15})})
        for (const bool mine : {false, true})
        {
            CAPTURE(kick, mine);
            const auto tracks = kit(kick, mine);
            for (int bar = 0; bar < 4; ++bar)
                CHECK((strokes(tracks[TechnoLane], bar) & kick) == 0);
            bars.insert(strokes(tracks[TechnoLane], 0));
        }
    CHECK(bars.size() >= 3);

    // A stroke that moves takes its note and its accent along: the octave of DRIVE's first riff, between two at home.
    const auto octaveIn = [&](unsigned kick)
    {
        auto parts = band(style::Drive, 0);
        parts[KickLane].enabled = false;
        for (const auto lane : {BassLane, LeadLane, ChordLane})
            parts[lane].enabled = false;
        KitSteps steps;
        steps.fold(KickLane, base::kStepsPerBar, true, [&](int s) { return (kick >> s & 1u) != 0; });
        Kit tracks{};
        for (std::size_t i = 0; i < parts.size(); ++i)
            tracks[i] = specFrom(parts[i]);
        arrangeKit(tracks, steps);
        std::vector<int> at;
        for (const auto& s : sung(tracks[TechnoLane], 1))
        {
            CHECK((s.notes.keys[0] >= 60) == (s.decision.velocity > 100));
            if (s.notes.keys[0] >= 60)
                at.push_back(s.step);
        }
        return at;
    };
    CHECK(octaveIn(bits({0, 4, 8})) == std::vector{14});
    CHECK(octaveIn(bits({0, 4, 8, 14})) == std::vector{13});
    CHECK(octaveIn(bits({0, 4, 8, 13, 14})).empty());
    // Of two such strokes, the one that moved: TRAIN turns around on the octave at 13 and the one above it at 15.
    {
        auto parts = band(style::Train, 1);
        for (const auto lane : {KickLane, SnareLane, HatLane, BassLane, LeadLane, ChordLane})
            parts[lane].enabled = false;
        KitSteps steps;
        steps.fold(KickLane, base::kStepsPerBar, true, [](int step) { return step == 15; });
        Kit tracks{};
        for (std::size_t i = 0; i < parts.size(); ++i)
            tracks[i] = specFrom(parts[i]);
        arrangeKit(tracks, steps);
        const auto turn = sung(tracks[TechnoLane]);
        REQUIRE(turn.size() >= 2);
        const auto &last = turn.back(), &before = turn[turn.size() - 2];
        CHECK(last.step == 3 * base::kStepsPerBar + 14);
        CHECK(before.step == 3 * base::kStepsPerBar + 13);
        CHECK(last.notes.keys[0] == before.notes.keys[0] + 12);
    }

    // Only TECHNO reads the steps while MY PARTS is off.
    const auto with = kit(bits({3, 7, 11, 15})), without = kit(0);
    for (const auto lane : {SnareLane, HatLane, BassLane, LeadLane, ChordLane})
        CHECK(with[lane] == without[lane]);

    // A kick with a cell of its own: EUCLID, and a named rhythm that comes out even.
    for (const int hits : {4, 5, 7})
    {
        CAPTURE(hits);
        auto parts = band(style::Drive, 0);
        parts[KickLane].kitCell = true;
        parts[KickLane].hits = hits;
        parts[KickLane].rotate = 2;
        const auto tracks = kitOf(parts);
        const unsigned kick = strokes(tracks[KickLane], 0);
        REQUIRE(std::popcount(kick) == hits);
        for (int bar = 0; bar < 4; ++bar)
            CHECK((strokes(tracks[TechnoLane], bar) & kick) == 0);
    }

    // Two of them do not play on top of each other.
    auto parts = band(style::Electro, 0);
    parts.push_back(parts[TechnoLane]);
    const auto two = kitOf(parts);
    const unsigned first = strokes(two[TechnoLane], 0), second = strokes(two[TechnoLane + 1], 0);
    CHECK(first == strokes(kitOf(band(style::Electro, 0))[TechnoLane], 0));
    CHECK(second != 0);
    CHECK((first & second) == 0);

    // No free step at all.
    KitSteps full;
    full.fold(KickLane, base::kStepsPerBar, true, [](int) { return true; });
    auto crowd = kit(0);
    arrangeKit(crowd, full);
    CHECK(crowd[TechnoLane].kit.now.hits != 0); // or its own cell would play
}

TEST_CASE("TECHNO is a riff around one note, and MOVEMENT how much of it leaves", "[generative][notes][techno]")
{
    int away = 0, roams = 0, total = 0, changes = 0;
    for (int style = 0; style < kStyles; ++style)
        for (int line = 0; line < 27; ++line)
        {
            CAPTURE(style, line);
            auto parts = band(style, 0);
            for (auto& s : parts)
                s.chords = {1, 1, 1, 1}; // one chord, so its home stays
            parts[TechnoLane].line = line;
            const auto tracks = kitOf(parts);
            const auto at = [&](int motion)
            {
                auto g = tracks[TechnoLane];
                g.motion = static_cast<std::uint8_t>(motion);
                return sung(g);
            };
            const auto still = at(0), riff = at(50), wild = at(100);
            REQUIRE(still.size() == riff.size());
            REQUIRE(wild.size() == riff.size());
            const int home = still[0].notes.keys[0];
            std::set<int> notes;
            int left = 0;
            for (std::size_t i = 0; i < riff.size(); ++i)
            {
                CAPTURE(riff[i].step);
                CHECK(still[i].notes.keys[0] == home);
                CHECK(still[i].decision.velocity == riff[i].decision.velocity); // the accents stay without the notes
                notes.insert(riff[i].notes.keys[0]);
                left += riff[i].notes.keys[0] != home;
                roams += wild[i].notes.keys[0] != home;
            }
            CHECK(notes.size() >= 2);                         // a little of a tune
            CHECK(left * 2 <= static_cast<int>(riff.size())); // but never the most of it
            away += left;
            total += static_cast<int>(riff.size());
            const auto barOfNotes = [](const std::vector<Sung>& from, int bar)
            {
                std::vector<int> out;
                for (const auto& s : from)
                    if (s.step / base::kStepsPerBar == bar)
                        out.insert(out.end(), {s.step % base::kStepsPerBar, s.notes.keys[0]});
                return out;
            };
            CHECK(barOfNotes(riff, 0) == barOfNotes(riff, 2)); // the loop comes back as it was
            changes += barOfNotes(wild, 0) != barOfNotes(wild, 2);
        }
    CHECK(away * 8 >= total);
    CHECK(away * 3 <= total);
    CHECK(roams * 5 >= total * 3);
    CHECK(changes * 10 >= kStyles * 27 * 9);
}

TEST_CASE("TECHNO leaves home for a note of the chord, and hits it harder", "[generative][notes][techno]")
{
    int homes = 0, steady = 0, ghosts = 0, quietest = 127;
    for (int style = 0; style < kStyles; ++style)
        for (int beat = 0; beat < model::kGenBeatPicks; ++beat)
            for (const auto& [feel, fixed] : {std::pair{0, false}, {60, false}, {100, false}, {100, true}})
            {
                CAPTURE(style, beat, feel, fixed);
                auto parts = band(style, beat);
                for (auto& s : parts)
                {
                    s.feel = feel;
                    s.fixed = fixed;
                }
                auto g = kitOf(parts)[TechnoLane];
                auto still = g;
                still.motion = 0;
                if (fixed) // the same bar again, hit the same way
                    for (int step = 0; step < base::kStepsPerBar; ++step)
                    {
                        const auto at = [&](int bar)
                        {
                            const auto clock = GenClock{}.advance(bar * base::kStepsPerBar + step);
                            return decide(g, false, step, base::kStepsPerBar, clock, 0, 0);
                        };
                        CHECK(at(0).play == at(3).play);
                        CHECK((! at(0).play || std::abs(at(0).velocity - at(3).velocity) < 15));
                    }
                for (const int motion : {50, 100})
                {
                    g.motion = static_cast<std::uint8_t>(motion);
                    for (const auto& s : sung(g))
                    {
                        CAPTURE(motion, s.step);
                        const auto clock = GenClock{}.advance(s.step);
                        const int home =
                            bareLine(still, s.step % base::kStepsPerBar, base::kStepsPerBar, clock).keys[0];
                        const auto chord = chordAt(g, clock);
                        const auto inChord = [&](int key)
                        {
                            const int above = pitchClass(key - g.kit.tune.key - chord.root);
                            return above == 0 || above == pitchClass(chord.tones[0]) ||
                                   above == pitchClass(chord.tones[1]) || above == pitchClass(chord.tones[2]);
                        };
                        ++homes;
                        steady += pitchClass(home - g.kit.tune.key) == 0;
                        if (! inChord(home)) // nothing in the chord rubs on it
                            CHECK_FALSE((inChord(home - 1) || inChord(home + 1)));
                        const int leap = s.notes.keys[0] - home;
                        if (leap % 12 != 0)
                            CHECK(inChord(s.notes.keys[0]));
                        if (motion == 50)
                            CHECK((leap == 0 || s.decision.velocity > 105));
                        // GROOVE's ghosts stay at home, at their own level.
                        if (s.decision.velocity < 65)
                        {
                            ++ghosts;
                            quietest = std::min(quietest, int{s.decision.velocity});
                            CHECK(leap == 0);
                        }
                    }
                }
            }
    CHECK(steady * 5 >= homes * 4);
    CHECK(ghosts > 100);
    CHECK(quietest >= 40);
}

TEST_CASE("TECHNO's accents leave the player's own steps alone", "[generative][notes][techno]")
{
    auto parts = band(style::Drive, 0);
    parts[TechnoLane].feel = 0;
    parts[TechnoLane].mine = true;
    KitSteps steps;
    steps.fold(TechnoLane, base::kStepsPerBar, true, [](int step) { return step == 2; });
    Kit tracks{};
    for (std::size_t i = 0; i < parts.size(); ++i)
        tracks[i] = specFrom(parts[i]);
    arrangeKit(tracks, steps);
    const auto written = decide(tracks[TechnoLane], true, 2, base::kStepsPerBar, GenClock{}.advance(2), 0, 0);
    REQUIRE(written.play);
    CHECK(written.kept);
    CHECK(written.velocity == 100);
}

TEST_CASE("TECHNO is plucked, one note at a time, within what its sound can play", "[generative][notes][techno]")
{
    auto g = kitOf(band(style::Drive, 0))[TechnoLane];
    const auto longest = [&](int length)
    {
        g.noteLength = static_cast<std::uint8_t>(length);
        float most = 0;
        for (const auto& s : sung(g))
            most = std::max(most, s.notes.length);
        return most;
    };
    CHECK(longest(0) == Catch::Approx(0.1f));
    CHECK(longest(50) == Catch::Approx(0.5f));
    CHECK(longest(100) > 1.5f);
    g.noteLength = 50;
    g.motion = 100;
    for (const auto sounds : {Sounds::OneKey, Sounds::OneSample, Sounds::Sample, Sounds::Keys})
        for (int key = 0; key < 12; ++key)
        {
            g.sounds = sounds;
            g.sampleKey = static_cast<std::uint8_t>(key);
            std::set<int> played;
            for (const auto& s : sung(g))
            {
                CAPTURE(static_cast<int>(sounds), key, s.step);
                CHECK(s.notes.count == 1);
                played.insert(s.notes.keys[0]);
                if (sounds == Sounds::Sample || sounds == Sounds::OneSample)
                    CHECK(std::abs(s.notes.keys[0] - kSampleKey) <= kSampleReach);
            }
            CHECK(played.size() >= 4);
        }
}

TEST_CASE("MORPH takes the chords over with the kit, and FILL leads into the next bar", "[generative][notes]")
{
    auto all = band(style::Shuffle, 0);
    for (auto& s : all)
        s.nextBeat = 2;
    for (const int morph : {0, 40, 60, 100})
    {
        for (auto& s : all)
            s.morph = morph;
        const auto tracks = kitOf(all);
        for (int bar = 0; bar < 4; ++bar)
            CHECK(barChord(tracks[ChordLane].kit.tune, bar) ==
                  harmony::chordOf(tracks[ChordLane].kit.tune, morph < 50 ? 0 : 2, bar));
        CHECK(tracks[BassLane].kit.tune == tracks[ChordLane].kit.tune);
        CHECK(tracks[LeadLane].kit.tune == tracks[ChordLane].kit.tune);
    }
    auto g = kitOf(band(style::Drive, 2))[ChordLane];
    g.fillBar = true;
    const auto first = chordAt(g, GenClock{}), second = barChord(g.kit.tune, 1);
    CHECK(first == barChord(g.kit.tune, 0));
    CHECK(chordAt(g, GenClock{}.advance(14)) == harmony::leading(g.kit.tune, second));
}

namespace
{
struct Heard
{
    std::int64_t frame;
    int track, velocity, count, root, second;
    float length;
    bool gate;
    bool operator==(const Heard&) const = default;
};
// Runs to `ppq` and reads every note while the block that lent its locks is still the current one.
void listen(Rig& r, double ppq, std::vector<Heard>& out)
{
    using model::LockSlot;
    const auto at = [](const NoteEvent& e, LockSlot slot)
    {
        float v = -1.0f;
        return e.locks != nullptr && e.locks->get(static_cast<int>(slot), v) ? v : -1.0f;
    };
    while (r.clock.ppqAt(r.clock.block) < ppq)
    {
        const auto before = r.hits.size();
        r.step();
        for (std::size_t i = before; i < r.hits.size(); ++i)
            if (const auto& e = r.hits[i].e; e.kind == NoteKind::On)
            {
                int count = 0;
                for (const auto slot : model::kNoteSlots)
                    count += at(e, slot) > 0.0f;
                const float root = at(e, LockSlot::MidiNote);
                out.push_back({r.hits[i].frame, e.track, e.velocity, count,
                               root >= 0.0f ? static_cast<int>(root) : 60 + e.semitones,
                               static_cast<int>(at(e, LockSlot::Note2)), at(e, LockSlot::MidiLength), e.gate});
            }
    }
}
void setType(Rig& r, int track, model::TrackType type)
{
    r.router.setTrackParam(0, track, engine::notes::TrackField::Type, static_cast<float>(type));
    r.seq.setGateSteps(0, track, type == model::TrackType::Sample ? 0.0f : 1.0f);
}
} // namespace

TEST_CASE("TECHNO moves with the steps of the pattern that plays", "[generative][notes][techno][live]")
{
    Rig r;
    const std::array kicks{bits({0, 4, 8, 12}), bits({2, 6, 10, 14})};
    r.setPattern(0, 0, pattern(16, KickLane, {0, 4, 8, 12}));
    r.setPattern(0, 1, pattern(16, KickLane, {2, 6, 10, 14}));
    auto tracks = kitOf(band(style::Electro, 0));
    for (int t = 0; t < Lanes; ++t)
    {
        auto g = tracks[static_cast<std::size_t>(t)];
        g.enabled = t == SnareLane || t == TechnoLane;
        g.feel = g.amount = 0; // on the grid
        g.style = style::Original;
        g.sampleRole = g.role;
        if (t == TechnoLane)
            setType(r, t, model::TrackType::Midi);
        r.seq.setGenerative(0, t, g);
        tracks[static_cast<std::size_t>(t)] = g;
    }
    std::array<unsigned, 2> played{};
    for (int p = 0; p < 2; ++p)
    {
        CAPTURE(p);
        const unsigned mine = kicks[static_cast<std::size_t>(p)];
        r.clock.stop();
        r.run(4);
        r.hits.clear();
        r.sw.request(0, p);
        r.clock.play();
        std::vector<Heard> heard;
        const double from = r.clock.ppqAt(r.clock.block);
        listen(r, from + 3.9, heard);
        const auto first = std::ranges::find(heard, KickLane, &Heard::track);
        REQUIRE(first != heard.end());
        const auto start = first->frame - frameOf(std::countr_zero(mine) * 0.25);
        for (const auto& h : heard)
            if (h.track == TechnoLane)
                played[static_cast<std::size_t>(p)] |=
                    1u << std::lround(static_cast<double>(h.frame - start) * 16.0 / static_cast<double>(frameOf(4.0)));
        CHECK((played[static_cast<std::size_t>(p)] & mine) == 0);
        KitSteps steps;
        steps.fold(KickLane, base::kStepsPerBar, true, [&](int s) { return (mine >> s & 1u) != 0; });
        auto want = tracks;
        arrangeKit(want, steps);
        CHECK(played[static_cast<std::size_t>(p)] == strokes(want[TechnoLane], 0));
    }
    CHECK(played[0] != played[1]);
}

TEST_CASE("A knob that says nothing to the rest of the kit leaves it as it was arranged", "[generative][notes][live]")
{
    using Knob = std::uint8_t GenSpec::*;
    constexpr std::array kOwn{&GenSpec::woggle,     &GenSpec::rate,       &GenSpec::smooth,    &GenSpec::disturb,
                              &GenSpec::burst,      &GenSpec::roll,       &GenSpec::seed,      &GenSpec::dest,
                              &GenSpec::input,      &GenSpec::drift,      &GenSpec::clock,     &GenSpec::freeRate,
                              &GenSpec::activity,   &GenSpec::maxCount,   &GenSpec::response,  &GenSpec::listen,
                              &GenSpec::relation,   &GenSpec::balance,    &GenSpec::hitDepth,  &GenSpec::turnDepth,
                              &GenSpec::velDepth,   &GenSpec::noteLength, &GenSpec::motion,    &GenSpec::tones,
                              &GenSpec::sampleKey};
    constexpr std::array kShared{&GenSpec::hits,  &GenSpec::length, &GenSpec::rotate, &GenSpec::part,
                                 &GenSpec::cell,  &GenSpec::route,  &GenSpec::phrase, &GenSpec::feel,
                                 &GenSpec::style, &GenSpec::beat,   &GenSpec::nextBeat, &GenSpec::morph,
                                 &GenSpec::travel, &GenSpec::key,   &GenSpec::scale,  &GenSpec::line};
    Dice dice{20261231};
    int moved = 0;
    for (int n = 0; n < 1500; ++n)
    {
        const auto kit = mixedKit(dice, false), other = mixedKit(dice, false);
        const auto t = static_cast<std::size_t>(dice(Lanes));
        const auto turn = [&](Knob knob, int value)
        {
            auto tracks = kit.tracks;
            tracks[t].*knob = static_cast<std::uint8_t>(value);
            const bool alike = arrangesAlike(kit.tracks[t], tracks[t]);
            arrangeKit(tracks, kit.steps);
            const bool same = std::ranges::equal(tracks, kit.tracks, {}, &GenSpec::kit, &GenSpec::kit);
            if (alike)
                CHECK(same);
            moved += ! same;
        };
        CAPTURE(n, t);
        for (const auto knob : kShared)
            turn(knob, other.tracks[t].*knob);
        auto tracks = kit.tracks;
        for (std::size_t i = 0; i < tracks.size(); ++i) // every other setting at once, on every track
        {
            auto& g = tracks[i];
            for (const auto knob : kOwn)
                g.*knob = static_cast<std::uint8_t>(dice(5));
            g.pins = static_cast<std::uint16_t>(dice(65536));
            g.rests = static_cast<std::uint16_t>(dice(65536));
            g.octave = static_cast<std::int8_t>(dice(5) - 2);
            g.sounds = static_cast<Sounds>(dice(4));
            g.pocket = static_cast<std::int8_t>(dice(101) - 50);
            g.pocketUnits = static_cast<std::int16_t>(dice(400) - 200);
            g.freeSteps = static_cast<float>(1 + dice(64));
            CHECK(arrangesAlike(kit.tracks[i], g));
        }
        arrangeKit(tracks, kit.steps);
        for (std::size_t i = 0; i < tracks.size(); ++i)
            CHECK(tracks[i].kit == kit.tracks[i].kit);
    }
    CHECK(moved > 500);

    // In the sequencer, the kit that was kept plays like one that is worked out again.
    std::vector<Knob> knobs(kOwn.begin(), kOwn.end());
    knobs.insert(knobs.end(), kShared.begin(), kShared.end());
    int heardIt = 0;
    for (const auto knob : knobs)
        for (const int lane : {int{KickLane}, int{BassLane}, int{TechnoLane}})
        {
            CAPTURE(std::ranges::find(knobs, knob) - knobs.begin(), lane);
            std::array<std::vector<Heard>, 3> heard;
            for (std::size_t way = 0; way < heard.size(); ++way) // as it was, turned, and turned with all worked out
            {
                Rig r;
                r.seq.setChanceSeed(7);
                r.setPattern(0, 0, pattern(16, SnareLane, {4, 11}));
                auto parts = band(style::Funk, 0);
                parts[SnareLane].mine = true;
                for (int t = 0; t < Lanes; ++t)
                {
                    if (t >= BassLane)
                        setType(r, t, model::TrackType::Midi);
                    r.seq.setGenerative(0, t, specFrom(parts[static_cast<std::size_t>(t)]));
                }
                r.clock.play();
                listen(r, 5.1, heard[way]);
                auto g = specFrom(parts[static_cast<std::size_t>(lane)]);
                if (way > 0)
                    g.*knob = static_cast<std::uint8_t>(g.*knob == 3 ? 2 : 3);
                if (way > 1)
                {
                    auto away = g;
                    away.cell = 5;
                    away.line = away.line == 1 ? 2 : 1;
                    away.style = style::Drive;
                    r.seq.setGenerative(0, lane, away);
                }
                r.seq.setGenerative(0, lane, g);
                listen(r, 20.0, heard[way]);
            }
            CHECK(heard[1] == heard[2]);
            heardIt += heard[0] != heard[1];
        }
    CHECK(heardIt > 25);
}

TEST_CASE("Every kind of track gets the notes the preview shows, at their time and length", "[generative][notes][live]")
{
    for (const auto type : {model::TrackType::Sample, model::TrackType::Midi, model::TrackType::Plugin})
        for (const bool own : {false, true})
        {
            CAPTURE(static_cast<int>(type), own);
            Rig r;
            model::Pattern p = pattern(16, 0, {});
            if (own)
                for (int t = BassLane; t < Lanes; ++t)
                    p.loops.length[static_cast<std::size_t>(t)] = 15; // a grid of its own
            r.setPattern(0, 0, p);
            auto tracks = kitOf(band(style::Funk, 0));
            for (int t = 0; t < Lanes; ++t)
            {
                auto& g = tracks[static_cast<std::size_t>(t)];
                g.feel = g.amount = 0; // on the grid
                g.style = style::Original;
                if (t >= BassLane)
                {
                    setType(r, t, type);
                    g.sounds = type == model::TrackType::Sample ? Sounds::Sample : Sounds::Keys;
                }
                r.seq.setGenerative(0, t, g);
            }
            arrangeKit(tracks);
            r.clock.play();
            std::vector<Heard> notes;
            listen(r, 15.9, notes);
            int compared = 0;
            for (int t = BassLane; t < Lanes; ++t)
            {
                const auto& g = tracks[static_cast<std::size_t>(t)];
                const int span = own ? 15 : 16;
                std::vector<Heard> got;
                std::copy_if(notes.begin(), notes.end(), std::back_inserter(got),
                             [&](const Heard& h) { return h.track == t; });
                std::size_t n = 0;
                for (int s = 0; s < 63; ++s)
                {
                    const auto clock = GenClock{}.advance(s);
                    const auto d = decide(g, false, s % span, span, clock, r.seq.chanceSeed(), 1);
                    if (! d.play)
                        continue;
                    CAPTURE(t, s);
                    const auto want = bareLine(g, s % span, span, clock, r.seq.chanceSeed(), 1);
                    REQUIRE(n < got.size());
                    const auto& h = got[n++];
                    CHECK(std::abs(h.frame - frameOf(s * 0.25)) <= 1);
                    CHECK(h.root == want.keys[0]);
                    CHECK(h.velocity == d.velocity);
                    CHECK(h.gate == (type == model::TrackType::Sample));
                    if (want.count > 1)
                    {
                        CHECK(h.count == want.count);
                        CHECK(h.second == want.keys[1] - want.keys[0]);
                    }
                    if (type != model::TrackType::Sample || want.count > 1)
                        CHECK(h.length == Catch::Approx(want.length));
                    ++compared;
                }
                CHECK(n == got.size());
            }
            CHECK(compared > 30);
            r.clock.stop();
            r.run(4);
            std::set<std::int32_t> on;
            for (const auto& h : r.hits)
            {
                if (h.e.kind == NoteKind::On && h.e.track >= BassLane)
                    on.insert(h.e.noteId);
                if (h.e.kind == NoteKind::Off)
                    on.erase(h.e.noteId);
                if (h.e.kind == NoteKind::AllOff)
                    on.clear();
            }
            CHECK(on.empty()); // every note ended
        }
}

TEST_CASE("A held line ends before its next note when swing and GROOVE move them", "[generative][notes][live]")
{
    int late = 0, notes = 0;
    for (int style = 0; style < kStyles; ++style)
        for (const int swing : {0, 90, 180}) // more on top of SHUFFLE's own leaves no room at all
        {
            Rig r;
            r.setPattern(0, 0, pattern(16, 0, {}));
            r.seq.setSwing(swing);
            auto all = band(style, 1);
            for (auto& s : all)
            {
                s.feel = 100;
                s.noteLength = 100;
            }
            const auto tracks = kitOf(all);
            for (int t = 0; t < Lanes; ++t)
            {
                if (t >= BassLane)
                    setType(r, t, model::TrackType::Plugin);
                r.seq.setGenerative(0, t, tracks[static_cast<std::size_t>(t)]);
            }
            r.clock.play();
            std::vector<Heard> heard;
            listen(r, 15.9, heard);
            for (int t = BassLane; t < Lanes; ++t)
            {
                const Heard* before = nullptr;
                for (const auto& h : heard)
                    if (h.track == t)
                    {
                        const double sixteenth = static_cast<double>(frameOf(4.0)) / 16.0;
                        if (before != nullptr)
                        {
                            CAPTURE(style, swing, t, before->frame / sixteenth, before->length, h.frame / sixteenth);
                            CHECK(static_cast<double>(before->frame) + static_cast<double>(before->length) * sixteenth <
                                  static_cast<double>(h.frame));
                        }
                        late += std::abs(std::remainder(static_cast<double>(h.frame), sixteenth)) > 2.0;
                        ++notes;
                        before = &h;
                    }
            }
        }
    CHECK(notes > 500);
    CHECK(late > notes / 8); // most lines stay near the grid

    // Only the room it needs: a short note keeps its length.
    CHECK(heldFor(0.95f, 0.5) == Catch::Approx(0.45));
    CHECK(heldFor(0.95f, 2.0) == Catch::Approx(0.95));
    CHECK(heldFor(0.3f, 0.5) == Catch::Approx(0.3));
    CHECK(heldFor(0.3f, 0.2) == Catch::Approx(0.15));
    CHECK(heldFor(0.3f, 0.1) == Catch::Approx(0.05)); // half of a gap that leaves no room to breathe
    CHECK(heldFor(0.3f, -0.25) == Catch::Approx(0.1));
}

namespace
{
// Notes that still sound when the next one of their track starts, among those that start at `from` or later.
struct Rings
{
    int notes = 0, over = 0, endless = 0;
};
Rings ringing(const Rig& r, std::int64_t from = 0)
{
    Rings out;
    std::array<const Hit*, base::kTracks> last{};
    for (const auto& h : r.hits)
    {
        if (h.e.kind != NoteKind::On || h.e.track < BassLane || h.frame < from)
            continue;
        if (const auto* before = std::exchange(last[h.e.track], &h))
        {
            const auto off = std::find_if(r.hits.begin(), r.hits.end(), [&](const Hit& o)
                                          { return o.e.kind == NoteKind::Off && o.e.noteId == before->e.noteId; });
            ++out.notes;
            out.endless += off == r.hits.end();
            out.over += off != r.hits.end() && off->frame >= h.frame;
        }
    }
    return out;
}
// The four parts at full LENGTH, so each note reaches for the next one.
struct LongLines
{
    LongLines(int style, const std::function<void(model::GenerativeSettings&)>& turn,
              const std::function<void(model::Pattern&)>& shape = {})
    {
        auto p = pattern(16, 0, {});
        if (shape)
            shape(p);
        r.setPattern(0, 0, p);
        auto all = band(style, 1);
        for (auto& s : all)
        {
            s.noteLength = 100;
            turn(s);
        }
        const auto tracks = kitOf(all);
        for (int t = 0; t < Lanes; ++t)
        {
            if (t >= BassLane)
                setType(r, t, model::TrackType::Plugin);
            r.seq.setGenerative(0, t, tracks[static_cast<std::size_t>(t)]);
        }
        r.clock.play();
    }
    Rig r;
};
void playersNotes(model::Pattern& p)
{
    for (const std::uint8_t lane : {BassLane, LeadLane, ChordLane, TechnoLane})
        for (const std::uint8_t s : {std::uint8_t{1}, std::uint8_t{6}, std::uint8_t{7}, std::uint8_t{11}})
        {
            p.cells[lane][s].trig = model::Trig::Full;
            p.cells[lane][s].velocity = 100;
            p.setLock({s, lane, model::LockSlot::MidiNote, 72});
            p.setLock({s, lane, model::LockSlot::MidiLength, 0.25});
        }
}
} // namespace

TEST_CASE("A held line ends before what its track plays next", "[generative][notes][live]")
{
    using model::TrackDirection;
    struct Case
    {
        const char* name;
        std::function<void(model::GenerativeSettings&)> turn;
        std::function<void(model::Pattern&)> shape;
    };
    const auto way = [](TrackDirection direction)
    {
        return [direction](model::Pattern& p)
        {
            for (int t = BassLane; t < Lanes; ++t)
                p.loops.direction[static_cast<std::size_t>(t)] = direction;
        };
    };
    const auto plain = [](model::GenerativeSettings&) {};
    const std::vector<Case> cases{
        {"ADD", [](auto& s) { s.route = model::GenRoute::Add; }, playersNotes},
        {"MY PARTS with MY RHYTHM",
         [](auto& s)
         {
             s.mine = s.kitCell = true;
             s.cell = 0;
             s.hits = 3;
         },
         playersNotes},
        {"DRIFT", [](auto& s) { s.drift = 100; }, {}},
        {"POCKET", [](auto& s) { s.pocket = -24; }, {}},
        {"POCKET beside the player's notes",
         [](auto& s)
         {
             s.pocket = -24;
             s.route = model::GenRoute::Add;
         },
         [](model::Pattern& p)
         {
             playersNotes(p);
             for (int t = BassLane; t < Lanes; ++t)
                 p.cells[static_cast<std::size_t>(t)][6].offset = -30;
         }},
        {"REVERSE", plain, way(TrackDirection::Reverse)},
        {"PENDULUM", plain, way(TrackDirection::Pendulum)},
        {"PING-PONG", plain, way(TrackDirection::PingPong)},
        {"a loop that RESET cuts short", plain,
         [](model::Pattern& p)
         {
             p.length = 15; // seven eighths and a half
             p.loops.reset = model::PhaseReset::Pattern;
             for (int t = BassLane; t < Lanes; ++t)
                 p.loops.rate[static_cast<std::size_t>(t)] = model::TrackRate::Eighth;
         }},
    };
    for (const auto& c : cases)
    {
        int notes = 0;
        for (int style = 0; style < kStyles; ++style)
        {
            CAPTURE(c.name, style);
            LongLines lines(style, c.turn, c.shape);
            lines.r.runUntilPpq(16.5);
            const auto rings = ringing(lines.r);
            CHECK(rings.over == 0);
            CHECK(rings.endless == 0);
            notes += rings.notes;
        }
        CAPTURE(c.name);
        CHECK(notes > 200);
    }
}

TEST_CASE("CATCH BAR and FILL end a held line in time too", "[generative][notes][perform]")
{
    for (const int control : {2, 3})
        for (int style = 0; style < kStyles; ++style)
            for (const int loop : {0, 7})
            {
                CAPTURE(control, style, loop);
                LongLines lines(
                    style, [](auto&) {},
                    [&](model::Pattern& p)
                    {
                        for (int t = BassLane; t < Lanes; ++t)
                            p.loops.length[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(loop);
                    });
                auto& r = lines.r;
                r.runUntilPpq(5.0);
                r.seq.perform(control, 0);
                r.runUntilPpq(16.5);
                const auto rings = ringing(r, frameOf(control == 2 ? 0.0 : 5.05)); // the bar takes over in mid-note
                CHECK(rings.notes > 10);
                CHECK(rings.over == 0);
                CHECK(rings.endless == 0);
            }
}

TEST_CASE("CATCH BAR holds the notes of the bar while the chords move on", "[generative][notes][perform]")
{
    for (const auto type : {model::TrackType::Sample, model::TrackType::Plugin})
    {
        CAPTURE(static_cast<int>(type));
        Rig r;
        r.setPattern(0, 0, pattern(16, 0, {}));
        const auto tracks = kitOf(band(style::Electro, 0));
        for (int t = 0; t < Lanes; ++t)
        {
            auto g = tracks[static_cast<std::size_t>(t)];
            if (t >= BassLane)
            {
                setType(r, t, type);
                g.sounds = type == model::TrackType::Sample ? Sounds::Sample : Sounds::Keys;
            }
            r.seq.setGenerative(0, t, g);
        }
        r.clock.play();
        std::vector<Heard> first, held;
        listen(r, 4.05, first);
        r.seq.perform(3, 0);
        REQUIRE(r.seq.performanceStatus() == 3);
        listen(r, 12.0, held);
        int compared = 0;
        for (const auto& h : first)
        {
            if (h.frame >= frameOf(4) || h.track < BassLane)
                continue;
            CHECK(std::count_if(held.begin(), held.end(),
                                [&](const Heard& a)
                                {
                                    return std::abs(a.frame - h.frame - frameOf(8)) <= 1 && a.track == h.track &&
                                           a.root == h.root && a.count == h.count && a.second == h.second &&
                                           a.gate == h.gate && a.velocity == h.velocity;
                                }) == 1);
            ++compared;
        }
        CHECK(compared >= 12);
    }
}

TEST_CASE("PLAY puts the line in place of the notes a step holds, and MY PARTS plays them", "[generative][notes][live]")
{
    const auto play = [](bool locked, bool mine)
    {
        Rig r;
        auto p = pattern(16, 0, {0, 8});
        if (locked)
        {
            p.setLock({0, 0, model::LockSlot::MidiNote, 71.0});
            p.setLock({8, 0, model::LockSlot::Pitch, 5.0}); // a PLUGIN track's notes move by it
            p.setLock({8, 0, model::LockSlot::MidiLength, 3.0});
        }
        r.setPattern(0, 0, p);
        setType(r, 0, model::TrackType::Plugin);
        auto s = part(kit::Bass, style::Electro, 0); // eighths
        s.mine = mine;
        r.seq.setGenerative(0, 0, kitOf({s})[0]);
        r.clock.play();
        std::vector<Heard> notes;
        listen(r, 3.9, notes);
        CHECK(r.seq.routerDropped() == 0);
        return notes;
    };
    const auto line = play(false, false);
    REQUIRE(line.size() == 8);
    CHECK(play(true, false) == line);
    const auto mine = play(true, true);
    REQUIRE(mine.size() >= 2);
    CHECK(mine[0].root == 71);
    CHECK(std::any_of(mine.begin(), mine.end(), [](const Heard& n) { return n.length == 3.0f; }));
}

namespace
{
// A trigger with its locks, read while the block that lent them is the current one. No lock: kNone.
constexpr float kNone = -100.0f;
struct Trigger
{
    int step;
    NoteEvent event;
    std::array<float, model::kLockSlotCount> locks;
    float operator[](model::LockSlot slot) const { return locks[static_cast<std::size_t>(slot)]; }
};
std::vector<Trigger> triggers(Rig& r, int track, double ppq)
{
    std::vector<Trigger> out;
    while (r.clock.ppqAt(r.clock.block) < ppq)
    {
        const auto before = r.hits.size();
        r.step();
        for (std::size_t i = before; i < r.hits.size(); ++i)
        {
            const auto& e = r.hits[i].e;
            if (e.track != track || e.kind != NoteKind::On)
                continue;
            Trigger t{static_cast<int>(std::lround(static_cast<double>(r.hits[i].frame) / frameOf(0.25))), e, {}};
            for (int slot = 0; slot < model::kLockSlotCount; ++slot)
                if (float value = 0.0f; e.locks != nullptr && e.locks->get(slot, value))
                    t.locks[static_cast<std::size_t>(slot)] = value;
                else
                    t.locks[static_cast<std::size_t>(slot)] = kNone;
            out.push_back(t);
        }
    }
    return out;
}
// One part of notes on a SAMPLE track, on the grid, over steps the player wrote.
struct OnSample
{
    OnSample(kit::Role role, Sounds sounds, model::Pattern pattern, std::uint8_t route = 0)
    {
        auto s = part(role, style::Electro, 0);
        s.key = 5;
        spec = kitOf({s})[0];
        spec.sounds = sounds;
        spec.route = route;
        r.setPattern(0, 0, pattern);
        setType(r, 0, model::TrackType::Sample);
        r.seq.setGenerative(0, 0, spec);
        r.clock.play();
        heard = triggers(r, 0, 3.9);
    }
    GenNotes line(int step, bool slice = false) const
    {
        return bareLine(spec, step, 16, GenClock{}.advance(step), r.seq.chanceSeed(), 1, slice);
    }
    Rig r;
    GenSpec spec;
    std::vector<Trigger> heard;
};
model::Pattern everyStep(std::initializer_list<std::pair<model::LockSlot, double>> locks)
{
    auto p = pattern(16, 0, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15});
    for (std::uint8_t s = 0; s < 16; ++s)
        for (const auto& [slot, value] : locks)
            p.setLock({s, 0, slot, value});
    return p;
}
} // namespace

TEST_CASE("A line on a SAMPLE track replaces its notes, and moves a slice or a stretched sample as a whole",
          "[generative][notes][live]")
{
    using model::LockSlot;
    for (const auto role : {kit::Bass, kit::Lead, kit::Chords})
    {
        CAPTURE(static_cast<int>(role));
        // NOTE2-8 are off, so a chord of the track's own does not sound with the line. Nor do the levels, the lengths
        // and the starts of the notes a step had.
        const auto old = {std::pair{LockSlot::NoteVel1, 0.5}, std::pair{LockSlot::NoteLen1, 0.5},
                          std::pair{LockSlot::NoteDelay2, 1.0}};
        const OnSample plain(role, Sounds::Sample, everyStep(old));
        REQUIRE(plain.heard.size() >= 2);
        for (const auto& t : plain.heard)
        {
            const auto want = plain.line(t.step);
            CAPTURE(t.step);
            CHECK(t[LockSlot::MidiNote] == static_cast<float>(want.keys[0]));
            CHECK((t[LockSlot::Note2] > 0.0f) == (want.count > 1));
            CHECK(t[LockSlot::Note8] == 0.0f);
            CHECK(t[LockSlot::Strum] == 0.0f);
            CHECK(t[LockSlot::NoteVel1] == kNone);
            CHECK(t[LockSlot::NoteLen1] == kNone);
            CHECK(t[LockSlot::NoteDelay2] == kNone);
            CHECK(t.event.semitones == 0);
            CHECK(t.event.gate);
        }
        const OnSample sliced(role, Sounds::Sample, everyStep({{LockSlot::Slice, 3}}));
        const OnSample stretched(role, Sounds::OneSample, everyStep({}));
        const OnSample whole(role, Sounds::Sample, everyStep({{LockSlot::Slice, -1}}));
        for (const auto* on : {&sliced, &stretched})
        {
            REQUIRE(on->heard.size() == plain.heard.size());
            for (const auto& t : on->heard)
            {
                const auto want = on->line(t.step, on == &sliced);
                CAPTURE(t.step);
                CHECK(want.whole);
                CHECK(want.count == 1);
                CHECK(t.event.semitones == want.keys[0] - kSampleKey);
                CHECK(t[LockSlot::MidiNote] == kNone);
                CHECK(t.event.gate);
            }
        }
        for (const auto& t : whole.heard) // SLICE OFF is no slice
            CHECK(t[LockSlot::MidiNote] == static_cast<float>(whole.line(t.step).keys[0]));
        // A NOTE and a PITCH the steps hold are not the line's either. Anything else on them stays.
        const auto own = {std::pair{LockSlot::MidiNote, 71.0}, std::pair{LockSlot::Pitch, 7.0},
                          std::pair{LockSlot::MidiLength, 3.0}, std::pair{LockSlot::Volume, 5.0}};
        const OnSample pitched(role, Sounds::OneSample, everyStep(own)), noted(role, Sounds::Sample, everyStep(own));
        for (const auto* on : {&pitched, &noted})
        {
            REQUIRE(on->heard.size() == plain.heard.size());
            for (const auto& t : on->heard)
            {
                const auto want = on->line(t.step);
                CAPTURE(t.step);
                CHECK(t[LockSlot::Pitch] == kNone);
                CHECK(t[LockSlot::Volume] == 5.0f);
                CHECK(t.event.semitones == (want.whole ? want.keys[0] - kSampleKey : 0));
                CHECK(t[LockSlot::MidiNote] == (want.whole ? kNone : static_cast<float>(want.keys[0])));
                CHECK(t[LockSlot::MidiLength] != 3.0f);
            }
        }
    }
}

TEST_CASE("CATCH BAR moves a stretched sample as a whole too", "[generative][notes][perform]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    auto spec = kitOf({part(kit::Bass, style::Electro, 0)})[0];
    spec.sounds = Sounds::OneSample;
    setType(r, 0, model::TrackType::Sample);
    r.seq.setGenerative(0, 0, spec);
    r.clock.play();
    const auto first = triggers(r, 0, 4.05);
    r.seq.perform(3, 0);
    REQUIRE(r.seq.performanceStatus() == 3);
    const auto held = triggers(r, 0, 7.9);
    REQUIRE(held.size() >= 6);
    for (const auto& t : held)
    {
        CAPTURE(t.step);
        CHECK(t[model::LockSlot::MidiNote] == kNone);
        CHECK(std::any_of(first.begin(), first.end(), [&](const Trigger& a)
                          { return a.step % 16 == t.step % 16 && a.event.semitones == t.event.semitones; }));
    }
}

TEST_CASE("In ADD the line plays on a PARAM step, and a note the player wrote stays", "[generative][notes][live]")
{
    using model::LockSlot;
    auto p = pattern(16, 0, {0, 2, 4, 6, 8});
    for (const std::size_t s : {std::size_t{2}, std::size_t{6}, std::size_t{10}})
        p.cells[0][s].trig = model::Trig::Param;
    p.cells[0][10].velocity = 100;
    p.setLock({2, 0, LockSlot::Volume, 5});
    const OnSample add(kit::Bass, Sounds::Sample, p, 2);
    int params = 0, own = 0, bare = 0;
    for (const auto& t : add.heard)
    {
        CAPTURE(t.step);
        const auto trig = p.cells[0][static_cast<std::size_t>(t.step)].trig;
        if (trig == model::Trig::Full)
        {
            CHECK(t[LockSlot::MidiNote] == kNone);
            CHECK(t.event.semitones == 0);
            ++own;
            continue;
        }
        CHECK(t[LockSlot::MidiNote] == static_cast<float>(add.line(t.step).keys[0]));
        CHECK((t.step != 2 || t[LockSlot::Volume] == 5.0f));
        ++(trig == model::Trig::Param ? params : bare);
    }
    CHECK(own == 3);
    CHECK(params == 3);
    CHECK(bare > 0);
}

TEST_CASE("FUNKY ROLL rolls the drums and never a line, with GROOVE or without", "[generative][notes][live]")
{
    for (const int feel : {0, 100})
    {
        CAPTURE(feel);
        int drums = 0, lines = 0;
        for (int style = 0; style < kStyles; ++style)
        {
            Rig r;
            r.setPattern(0, 0, pattern(16, 0, {}));
            auto all = band(style, 0);
            for (auto& s : all)
            {
                s.feel = feel;
                s.roll = 100;
                s.line = style;
            }
            const auto tracks = kitOf(all);
            for (int t = 0; t < Lanes; ++t)
            {
                if (t >= BassLane)
                    setType(r, t, model::TrackType::Midi);
                r.seq.setGenerative(0, t, tracks[static_cast<std::size_t>(t)]);
            }
            r.clock.play();
            r.run(static_cast<int>(frameOf(15.9) / engine::kBlockFrames));
            for (const auto& h : r.hits)
                (h.e.track >= BassLane ? lines : drums) += h.e.ratchet > 1;
        }
        CHECK(drums > 0);
        CHECK(lines == 0);
    }
}

TEST_CASE("A part with GEN OFF shows its own key and chords until another one plays", "[generative][notes]")
{
    auto bass = part(kit::Bass, style::Funk, 2), lead = part(kit::Lead, style::Lazy, 0);
    bass.enabled = false;
    bass.key = 6;
    bass.chords = {0, 4, 0, 5};
    lead.key = 2;
    const auto alone = kitOf({part(kit::Kick, style::Funk, 2), bass});
    CHECK(alone[1].kit.tune.key == 6);
    CHECK(alone[1].kit.tune.chords == alone[1].chords);
    CHECK(alone[1].kit.tune.style == style::Funk);
    CHECK(alone[1].kit.tune.beat == 2);
    CHECK(alone[0].kit.tune == harmony::Tune{});
    CHECK(kitOf({bass, lead})[0].kit.tune == kitOf({bass, lead})[1].kit.tune);
    CHECK(kitOf({bass, lead})[0].kit.tune.key == 2);
}

TEST_CASE("The LENGTH of a written SAMPLE chord ends it on a grid of its own too", "[generative][notes]")
{
    for (const auto& [loop, strum] : {std::pair{0, 0}, std::pair{12, 0}, std::pair{0, 24}, std::pair{12, 24}})
    {
        CAPTURE(loop, strum);
        Rig r;
        auto p = pattern(16, 0, {0, 8});
        p.loops.length[0] = static_cast<std::uint8_t>(loop);
        for (const std::uint8_t s : {std::uint8_t{0}, std::uint8_t{8}})
        {
            p.setLock({s, 0, model::LockSlot::MidiNote, 55});
            p.setLock({s, 0, model::LockSlot::Note2, 4});
            p.setLock({s, 0, model::LockSlot::MidiLength, 2});
        }
        p.setLock({0, 0, model::LockSlot::Strum, static_cast<double>(strum)}); // the second has none: a one-shot
        r.setPattern(0, 0, p);
        setType(r, 0, model::TrackType::Sample);
        r.clock.play();
        const auto heard = triggers(r, 0, 2.9);
        REQUIRE(heard.size() == 2);
        CHECK(heard[0].event.gate);
        CHECK_FALSE(heard[1].event.gate);
        const auto off = std::find_if(r.hits.begin(), r.hits.end(),
                                      [&](const Hit& h)
                                      { return h.e.kind == NoteKind::Off && h.e.noteId == heard[0].event.noteId; });
        REQUIRE(off != r.hits.end());
        // STRUM starts the second note later, and it sounds as long as the first.
        const auto late = r.router.lastNote(0, heard[0].event).frames;
        CHECK((late > 0) == (strum > 0));
        CHECK(std::abs(off->frame - frameOf(0.5) - late) <= 1);
    }
}

TEST_CASE("Two tracks that change places keep their lines and hear each other from there", "[generative][notes][live]")
{
    // The kit keeps what it worked out while a knob that plays no other step turns (Sequencer::arrangeAround).
    for (int style = 0; style < kStyles; ++style)
    {
        CAPTURE(style);
        const auto all = band(style, 1);
        Rig moved, fresh;
        const auto fill = [&](Rig& r, int bass, int lead)
        {
            r.setPattern(0, 0, pattern(16, 0, {}));
            std::vector<model::GenerativeSettings> order(static_cast<std::size_t>(Lanes));
            for (int t = 0; t < Lanes; ++t)
                order[static_cast<std::size_t>(t == BassLane ? bass : t == LeadLane ? lead : t)] =
                    all[static_cast<std::size_t>(t)];
            for (int t = 0; t < Lanes; ++t)
            {
                setType(r, t, t >= BassLane ? model::TrackType::Midi : model::TrackType::Sample);
                r.seq.setGenerative(0, t, specFrom(order[static_cast<std::size_t>(t)]));
            }
            r.clock.play();
        };
        fill(moved, BassLane, LeadLane);
        fill(fresh, LeadLane, BassLane);
        std::vector<Heard> before, there, here;
        listen(moved, 4.0, before);
        listen(fresh, 4.0, before);
        moved.seq.exchangeTracks(0, BassLane, LeadLane, true);
        moved.router.exchangeTracks(0, BassLane, LeadLane, true);
        for (auto* r : {&moved, &fresh}) // turned right after: the kit that was kept is from before the exchange
            r->seq.setGenerative(0, ChordLane,
                                 [&]
                                 {
                                     auto s = all[ChordLane];
                                     s.noteLength = 100;
                                     return specFrom(s);
                                 }());
        listen(moved, 12.0, there);
        listen(fresh, 12.0, here);
        CHECK(there == here);
        CHECK(there.size() > 30);
    }
}
