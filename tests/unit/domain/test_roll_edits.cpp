// domain/RollEdits: QUANTIZE puts the roll's notes on a grid and ORIGINAL brings back where each was played; SHIFT and
// NOTE move one note, out of its chord and into another, or a whole chord; TRANSPOSE moves them all. What a step
// already plays is never replaced, and every edit undoes to the exact pattern.
#include "domain/RollEdits.h"

#include "domain/StepChord.h"
#include "edit/CommandBus.h"
#include "model/MusicTime.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace
{
using model::LockSlot;

model::Pattern& pat(edit::CommandBus& bus)
{
    return const_cast<model::Project&>(bus.project()).scenes[1].patterns[2];
}
model::Track& trk(edit::CommandBus& bus)
{
    return const_cast<model::Project&>(bus.project()).scenes[1].tracks[5];
}
constexpr domain::TrackPattern kAt {1, 2, 5};
constexpr int kAllSteps = base::kStepsPerPattern;

base::StepMask allSteps()
{
    base::StepMask m;
    m.set();
    return m;
}
void put(edit::CommandBus& bus, int step, int pitch, int offset = 0)
{
    auto& c = pat(bus).cells[5][static_cast<std::size_t>(step)];
    c.trig = model::Trig::Full;
    c.offset = static_cast<std::int8_t>(offset);
    pat(bus).setLock({static_cast<std::uint8_t>(step), 5, LockSlot::MidiNote, static_cast<double>(pitch)});
}
void lock(edit::CommandBus& bus, int step, LockSlot slot, double value)
{
    pat(bus).setLock({static_cast<std::uint8_t>(step), 5, slot, value});
}

struct Heard // a note as it plays, in ticks (480 to the quarter note)
{
    int step = 0, pitch = 0;
    double at = 0.0; // after its step
    int velocity = 0, length = 0;
    friend bool operator== (const Heard&, const Heard&) = default;
};
[[maybe_unused]] std::ostream& operator<< (std::ostream& o, const Heard& h)
{
    return o << "{step " << h.step << ", note " << h.pitch << ", at " << h.at << ", velocity " << h.velocity
             << ", length " << h.length << "}";
}
std::vector<Heard> heard(edit::CommandBus& bus)
{
    std::vector<Heard> out;
    for (int s = 0; s < kAllSteps; ++s)
    {
        const auto chord = domain::chordOf(pat(bus), trk(bus), 5, s, trk(bus).seq.offset);
        const auto from = out.size();
        for (int k = 0; k < chord.count; ++k)
        {
            const auto& n = chord.notes[static_cast<std::size_t>(k)];
            // Half ticks: what a start is kept to.
            out.push_back({s, n.pitch, std::round(n.at * domain::kStartGrain) / 2.0,
                           static_cast<int>(std::lround(n.velocity)),
                           static_cast<int>(std::lround(n.length * domain::kRollTicksPerStep))});
        }
        std::sort(out.begin() + static_cast<std::ptrdiff_t>(from), out.end(),
                  [](const Heard& a, const Heard& b) { return a.pitch < b.pitch; });
    }
    return out;
}
int takes(edit::CommandBus& bus)
{
    return static_cast<int>(std::ranges::count_if(
        pat(bus).locks, [](const model::StepLock& l) { return l.takeAt != model::StepLock::kNoTake; }));
}
// {step, pitch, start in ticks}
using Places = std::vector<std::array<int, 3>>;
Places places(edit::CommandBus& bus)
{
    Places out;
    for (const auto& h : heard(bus))
        out.push_back({h.step, h.pitch, static_cast<int>(std::lround(h.at))});
    return out;
}
} // namespace

TEST_CASE("roll: QUANTIZE puts each step's note on the nearest line of the grid and swing", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin, model::TrackType::As1);
    pat(bus).length = 32;
    put(bus, 0, 60, 5);   // the 1/32 lines are 24/48 of a step apart: → 0
    put(bus, 1, 60, 18);  // → +24
    put(bus, 2, 60, 1);
    lock(bus, 2, LockSlot::Offset, 30.0); // → +24, the lock dropped
    put(bus, 3, 60, -10); // → 0
    put(bus, 4, 60, 15);  // → +24
    auto& c = pat(bus).cells[5];
    c[5].offset = 17; // an empty step is not a note: untouched
    const auto before = pat(bus);

    const auto steps = domain::barSteps(0, 0b111111);
    const auto done = domain::quantizeNotes(bus, kAt, steps, 60, 0);
    CHECK(done.moved == 5);
    CHECK(done.kept == 0);
    CHECK(c[0].offset == 0);
    CHECK(c[1].offset == 24);
    CHECK(c[2].offset == 24);
    CHECK(pat(bus).lock(2, 5, LockSlot::Offset) == nullptr);
    CHECK(c[3].offset == 0);
    CHECK(c[4].offset == 24);
    CHECK(c[5].offset == 17);
    CHECK(bus.undoLabel() == "QUANTIZE");
    CHECK(domain::quantizeNotes(bus, kAt, steps, 60, 0).moved == 0); // on the grid already: no undo step
    CHECK(bus.history().undoDepth() == 1);
    REQUIRE(domain::quantizeNotes(bus, kAt, steps, domain::kOriginalTiming, 0).moved == 5);
    CHECK(bus.undoLabel() == "ORIGINAL TIMING");
    CHECK(places(bus) == Places {{0, 60, 13}, {1, 60, 45}, {2, 60, 75}, {3, 60, -25}, {4, 60, 38}});
    CHECK(takes(bus) == 0);
    CHECK(domain::quantizeNotes(bus, kAt, steps, domain::kOriginalTiming, 0).moved == 0);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(pat(bus) == before);

    // Swing moves every odd line by swing % × grid / 2: 1/16 grid, +50 % → +12.
    edit::CommandBus swung;
    trk(swung).type = model::TrackType::Midi;
    for (int s = 0; s < 4; ++s)
        put(swung, s, 60);
    CHECK(domain::quantizeNotes(swung, kAt, domain::barSteps(0, 0b1111), 120, 50).moved == 2);
    CHECK(places(swung) == Places {{0, 60, 0}, {1, 60, 30}, {2, 60, 0}, {3, 60, 30}});
}

TEST_CASE("roll: QUANTIZE to 1/16T puts straight sixteenths on the beat's triplets", "[domain][roll]")
{
    constexpr int kTriplet = 80; // 2/3 of a 1/16 step
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    auto& p = pat(bus);
    p.length = 32;
    const auto offsets = [&](int from, int count) {
        std::vector<int> out;
        for (int s = from; s < from + count; ++s)
            out.push_back(p.cells[5][static_cast<std::size_t>(s)].offset);
        return out;
    };
    const auto reset = [&](int count) {
        p.cells[5].fill({});
        p.locks.clear(); // … and what each note remembers
        for (int s = 0; s < count; ++s)
            put(bus, s, 60);
    };
    const auto snap = [&](int swing = 0) {
        const auto done = domain::quantizeNotes(bus, kAt, domain::barSteps(0, 0xFFFF), kTriplet, swing);
        CHECK(done.kept == 0);
        return done.moved;
    };

    // Steps at 0, 48, 96, 144: the lines are 0, 32, 64, 96 …; 48 and 144 lie half way and go to the later one.
    reset(8);
    CHECK(snap() == 4);
    CHECK(offsets(0, 8) == std::vector {0, 16, 0, 16, 0, 16, 0, 16});
    CHECK(snap() == 0); // on the grid now
    // Played early instead, the same note takes the earlier line.
    reset(8);
    p.cells[5][1].offset = -3;
    CHECK(snap() == 4);
    CHECK(p.cells[5][1].offset == -16);

    // The lines start with the track's loop.
    reset(8);
    p.loops.start[5] = 1;
    p.loops.length[5] = 6;
    CHECK(snap() == 4);
    CHECK(offsets(1, 6) == std::vector {0, 16, 0, 16, 0, 16});
    p.loops.start[5] = p.loops.length[5] = 0;

    // A track at another RATE: the lines keep their note value, so its own triplet steps are on them already and a
    // 1/32 step (24 apart) goes to the nearest.
    reset(8);
    p.loops.rate[5] = model::TrackRate::SixteenthTriplet;
    CHECK(snap() == 0);
    p.loops.rate[5] = model::TrackRate::ThirtySecond;
    CHECK(snap() == 6);
    CHECK(offsets(0, 4) == std::vector {0, 8, 16, -8});
    p.loops.rate[5] = model::TrackRate::Sixteenth;

    // Swing moves the odd lines (32, 96, 160 …) later: +50 % of half a line, 8.
    reset(4);
    p.cells[5][1].offset = -10;
    CHECK(snap(50) == 3);
    CHECK(offsets(0, 4) == std::vector {0, -8, 8, 24}); // 0, 40, 104, 168
}

TEST_CASE("roll: every grid and swing takes each note to its nearest line, and ORIGINAL brings all of them back",
          "[domain][roll]")
{
    const auto fill = [](edit::CommandBus& bus) {
        trk(bus).type = model::TrackType::Midi;
        pat(bus).length = 32;
        put(bus, 0, 60);
        put(bus, 5, 62, -47);
        put(bus, 11, 64, 47);
        put(bus, 18, 65, 7); // a chord whose upper note starts later, softer and shorter
        lock(bus, 18, LockSlot::Note2, 4.0);
        lock(bus, 18, LockSlot::NoteDelay2, 31.0 / 120.0);
        lock(bus, 18, LockSlot::NoteVel2, 0.5);
        lock(bus, 18, LockSlot::NoteLen2, 0.5);
        lock(bus, 18, LockSlot::MidiLength, 2.0);
        put(bus, 27, 71, 13);
        lock(bus, 27, LockSlot::MidiVelocity, 33.0);
        put(bus, 31, 72, 20);
    };
    edit::CommandBus bus, fresh;
    fill(bus);
    const auto before = pat(bus);
    const auto played = heard(bus);
    REQUIRE(played.size() == 7);
    for (const int grid : {1920, 960, 480, 240, 120, 60, 160, 80, 40})
        for (const int swing : {-50, -20, 0, 50})
        {
            CAPTURE(grid, swing);
            // Straight on the notes as played, and after another grid: a QUANTIZE starts from where a note was played.
            pat(fresh) = {};
            fill(fresh);
            REQUIRE(domain::quantizeNotes(fresh, kAt, allSteps(), grid, swing).kept == 0);
            REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), grid, swing).kept == 0);
            const auto now = heard(bus);
            REQUIRE(now == heard(fresh));
            REQUIRE(now.size() == played.size());
            for (const auto& was : played)
            {
                const auto n = std::ranges::find(now, was.pitch, &Heard::pitch);
                REQUIRE(n != now.end());
                CAPTURE(was, *n);
                CHECK(n->velocity == was.velocity);
                CHECK(n->length == was.length);
                CHECK(std::abs(n->at) < 120.0 * 47.5 / 48.0);
                const double time = n->step * 120 + n->at, from = was.step * 120 + was.at;
                const double late = swing * grid / 200.0;
                const auto offLine = [&](double t, double shift)
                { return std::abs(std::remainder(t - shift, 2.0 * grid)); };
                CHECK(std::min(offLine(time, 0.0), offLine(time, grid + late)) <= 0.5); // half ticks
                CHECK(std::abs(std::remainder(time - from, 32.0 * 120)) <= grid / 2.0 + std::abs(late) + 0.5);
            }
        }
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0).kept == 0);
    CHECK(heard(bus) == played);
    CHECK(takes(bus) == 0);
    while (bus.history().undoDepth() > 0)
        REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
}

TEST_CASE("roll: QUANTIZE leaves other bars and tracks alone, and a step that plays something else keeps it",
          "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).length = 32;
    put(bus, 3, 60, 40); // played almost on step 5, which repeats its note: no place for this one
    put(bus, 4, 67);
    lock(bus, 4, LockSlot::RetriggerCount, 3.0);
    put(bus, 17, 62, 9);
    auto& other = pat(bus).cells[6];
    other[3].trig = model::Trig::Full;
    other[3].offset = 11;
    pat(bus).setLock({3, 6, LockSlot::MidiNote, 50.0});
    const auto before = pat(bus);

    const auto blocked = domain::quantizeNotes(bus, kAt, domain::barSteps(0, 0xFFFF), 120, 0);
    CHECK(blocked.moved == 0);
    CHECK(blocked.kept == 1);
    CHECK(pat(bus) == before);
    CHECK_FALSE(bus.canUndo());

    put(bus, 8, 64, 6); // the notes that can go still do
    const auto some = domain::quantizeNotes(bus, kAt, domain::barSteps(0, 0xFFFF), 120, 0);
    CHECK(some.moved == 1);
    CHECK(some.kept == 1);
    CHECK(places(bus) == Places {{3, 60, 100}, {4, 67, 0}, {8, 64, 0}, {17, 62, 23}});
    CHECK(other[3].offset == 11);

    // Without the repeats the two steps play alike, and the note joins the other: two notes of one chord.
    pat(bus).clearLock(4, 5, LockSlot::RetriggerCount);
    CHECK(domain::quantizeNotes(bus, kAt, domain::barSteps(0, 0xFFFF), 120, 0).kept == 0);
    CHECK(places(bus) == Places {{4, 60, 0}, {4, 67, 0}, {8, 64, 0}, {17, 62, 23}});
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0).moved == 2);
    CHECK(places(bus) == Places {{3, 60, 100}, {4, 67, 0}, {8, 64, 15}, {17, 62, 23}});

    // … but the same pitch is there already.
    lock(bus, 4, LockSlot::MidiNote, 60.0);
    CHECK(domain::quantizeNotes(bus, kAt, domain::barSteps(0, 0b11000), 120, 0).kept == 1);
}

TEST_CASE("roll: ORIGINAL reaches a note that a coarse PAD QUANTIZE took several steps away", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).length = 16;
    const auto played = [&](int step, double sixteenths) { // as the recorder stores it
        model::StepLock l {static_cast<std::uint8_t>(step), 5, LockSlot::NoteDelay1, 0.0};
        l.takeAt = static_cast<std::int16_t>(std::lround(sixteenths * domain::kStartGrain));
        pat(bus).setLock(l);
    };
    put(bus, 4, 60);
    played(4, -1.9);
    put(bus, 8, 62);
    played(8, 1.75);
    put(bus, 0, 64);
    played(0, -1.5); // before the pattern's top: the end of the pass before
    const auto before = pat(bus);
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0).moved == 3);
    CHECK(places(bus) == Places {{2, 60, 12}, {10, 62, -30}, {15, 64, -60}});
    CHECK(takes(bus) == 0);
    REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
    // A finer grid starts from there too.
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), 120, 0).kept == 0);
    CHECK(places(bus) == Places {{2, 60, 0}, {10, 62, 0}, {15, 64, 0}});
}

TEST_CASE("roll: SHIFT moves one note by ticks and by steps, out of its chord and into another", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin);
    pat(bus).length = 16;
    put(bus, 4, 60);
    lock(bus, 4, LockSlot::Note2, 4.0);
    lock(bus, 4, LockSlot::Note3, 7.0);
    lock(bus, 4, LockSlot::Volume, 80.0); // a lock the chord shares
    const auto before = pat(bus);

    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, 1}, 30)); // within the step: a start of its own
    CHECK(places(bus) == Places {{4, 60, 0}, {4, 64, 30}, {4, 67, 0}});
    CHECK(pat(bus).cells[5][4].offset == 0);
    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, 1}, -30));
    CHECK(pat(bus) == before); // nothing left behind
    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, 0}, -30)); // before the others: the step starts with it
    CHECK(places(bus) == Places {{4, 60, -30}, {4, 64, 0}, {4, 67, 0}});
    CHECK(pat(bus).cells[5][4].offset == -12);
    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, 0}, 30));

    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, 1}, 130)); // past its step: on the next one, with the shared lock
    CHECK(places(bus) == Places {{4, 60, 0}, {4, 67, 0}, {5, 64, 10}});
    REQUIRE(pat(bus).lock(5, 5, LockSlot::Volume) != nullptr);
    CHECK(pat(bus).lock(5, 5, LockSlot::Volume)->value == 80.0);
    REQUIRE(domain::moveNoteSteps(bus, kAt, {5, 0}, -1)); // the steps play alike: back into the chord
    CHECK(places(bus) == Places {{4, 60, 0}, {4, 64, 10}, {4, 67, 0}});
    CHECK(pat(bus).cells[5][5].empty());
    CHECK(pat(bus).lock(5, 5, LockSlot::Volume) == nullptr);

    // Not over what another step plays, nor past the pattern's ends.
    put(bus, 6, 60);
    lock(bus, 6, LockSlot::Volume, 80.0);
    put(bus, 7, 70);
    const auto held = pat(bus);
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {4, 0}, 2)); // the same pitch
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {4, 0}, 3)); // another VOLUME
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {4, 5}, 1)); // no note
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {-1, 0}, 1));
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {kAllSteps, 0}, 1));
    CHECK(pat(bus) == held);
    REQUIRE(domain::moveNoteSteps(bus, kAt, {7, 0}, 100));
    CHECK(places(bus).back() == std::array {15, 70, 0});
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {15, 0}, 1));
    CHECK_FALSE(domain::moveNoteTicks(bus, kAt, {15, 0}, 120)); // the loop's end
    REQUIRE(domain::moveNoteSteps(bus, kAt, {15, 0}, -100));
    CHECK(places(bus).front() == std::array {0, 70, 0});
    REQUIRE(domain::moveNoteTicks(bus, kAt, {0, 0}, -100)); // as early as OFF SET goes
    CHECK(places(bus).front() == std::array {0, 70, -100});
    CHECK_FALSE(domain::moveNoteTicks(bus, kAt, {0, 0}, -100));
    CHECK(std::is_sorted(pat(bus).locks.begin(), pat(bus).locks.end(), model::StepLock::before));
}

TEST_CASE("roll: SHIFT moves a whole chord as one, its notes as far apart as they were", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin);
    pat(bus).length = 16;
    constexpr int kChord = domain::kWholeChord;
    put(bus, 4, 60, -12); // a rolled chord: 30 ticks early, on the step, 70 late
    lock(bus, 4, LockSlot::Note2, 4.0);
    lock(bus, 4, LockSlot::Note3, 7.0);
    lock(bus, 4, LockSlot::NoteDelay2, 0.25);
    lock(bus, 4, LockSlot::NoteDelay3, 100.0 / 120.0);
    lock(bus, 4, LockSlot::NoteVel2, 0.5);
    lock(bus, 4, LockSlot::Volume, 80.0);
    const auto before = pat(bus);
    REQUIRE(places(bus) == Places {{4, 60, -30}, {4, 64, 0}, {4, 67, 70}});

    REQUIRE(domain::moveNoteSteps(bus, kAt, {4, kChord}, 3));
    CHECK(places(bus) == Places {{7, 60, -30}, {7, 64, 0}, {7, 67, 70}});
    CHECK(pat(bus).lock(7, 5, LockSlot::Volume) != nullptr);
    CHECK(pat(bus).lock(7, 5, LockSlot::NoteVel2) != nullptr);
    CHECK(pat(bus).cells[5][4].empty());
    REQUIRE(domain::moveNoteSteps(bus, kAt, {7, kChord}, -3));
    CHECK(pat(bus) == before);

    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, kChord}, 40)); // the last note still starts before the next step
    CHECK(places(bus) == Places {{4, 60, 10}, {4, 64, 40}, {4, 67, 110}});
    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, kChord}, 20)); // not any more: all of it goes on
    CHECK(places(bus) == Places {{5, 60, -90}, {5, 64, -60}, {5, 67, 10}});
    CHECK(pat(bus).lock(5, 5, LockSlot::Volume) != nullptr);
    CHECK(pat(bus).cells[5][4].empty());
    REQUIRE(domain::moveNoteTicks(bus, kAt, {5, kChord}, -60));
    CHECK(places(bus) == Places {{4, 60, -30}, {4, 64, 0}, {4, 67, 70}});
    CHECK(pat(bus) == before);
    CHECK_FALSE(bus.canUndo()); // each knob's turns are one edit, and it ended where it began

    // Every distance and back: the notes keep theirs, whatever step holds them.
    for (int by = -300; by <= 300; by += 7)
    {
        CAPTURE(by);
        REQUIRE(((by == 0) || domain::moveNoteTicks(bus, kAt, {4, kChord}, by)));
        const auto now = places(bus);
        REQUIRE(now.size() == 3);
        CHECK((now[0][0] == now[1][0] && now[0][0] == now[2][0]));
        CHECK(now[0][0] * 120 + now[0][2] == 450 + by);
        CHECK(now[1][2] - now[0][2] == 30);
        CHECK(now[2][2] - now[0][2] == 100);
        pat(bus) = before;
    }

    // It joins no other chord, not even one that plays alike, and goes over no other step.
    put(bus, 5, 50);
    lock(bus, 5, LockSlot::Volume, 80.0);
    const auto held = pat(bus);
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {4, kChord}, 1));
    CHECK_FALSE(domain::moveNoteTicks(bus, kAt, {4, kChord}, 120));
    CHECK(pat(bus) == held);
    REQUIRE(domain::moveNoteSteps(bus, kAt, {4, 1}, 1)); // one note of it may, as before
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {9, kChord}, 1)); // no note there
    REQUIRE(domain::moveNoteSteps(bus, kAt, {4, kChord}, 100)); // as far as the pattern goes
    CHECK(places(bus).back()[0] == 15);
    CHECK_FALSE(domain::moveNoteTicks(bus, kAt, {15, kChord}, 60)); // its last note is at the loop's end
}

TEST_CASE("roll: a chord on the loop's first step starts no part before it, one struck at once may", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).length = 16;
    constexpr int kChord = domain::kWholeChord;
    put(bus, 0, 60);
    lock(bus, 0, LockSlot::Note2, 4.0);
    REQUIRE(domain::moveNoteTicks(bus, kAt, {0, kChord}, -10));
    CHECK(places(bus) == Places {{0, 60, -10}, {0, 64, -10}});
    REQUIRE(domain::moveNoteTicks(bus, kAt, {0, kChord}, 10));
    lock(bus, 0, LockSlot::NoteDelay2, 0.25);
    CHECK_FALSE(domain::moveNoteTicks(bus, kAt, {0, kChord}, -10)); // PLAY would skip the second note too
    REQUIRE(domain::moveNoteTicks(bus, kAt, {0, kChord}, 10));
    CHECK(places(bus) == Places {{0, 60, 10}, {0, 64, 40}});
    REQUIRE(domain::moveNoteTicks(bus, kAt, {0, kChord}, -10));
    REQUIRE(domain::moveNoteSteps(bus, kAt, {0, kChord}, 1));
    REQUIRE(domain::moveNoteTicks(bus, kAt, {1, kChord}, -10));
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {1, kChord}, -1)); // early, from another step
}

TEST_CASE("roll: NOTE, LENGTH, VELOCITY and delete take a whole chord", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    trk(bus).midi.length = 1.0;
    constexpr int kChord = domain::kWholeChord;
    put(bus, 3, 100);
    pat(bus).cells[5][3].velocity = 100;
    lock(bus, 3, LockSlot::Note2, 12.0);
    lock(bus, 3, LockSlot::Note3, 24.0);
    lock(bus, 3, LockSlot::MidiVelocity, 100.0);
    lock(bus, 3, LockSlot::MidiLength, 2.0);
    lock(bus, 3, LockSlot::NoteLen2, 0.5);
    lock(bus, 3, LockSlot::NoteLen3, 0.1); // a tap
    lock(bus, 3, LockSlot::NoteVel3, 0.5);
    const auto before = pat(bus);
    using Notes = std::vector<Heard>;
    REQUIRE(heard(bus) == Notes {{3, 100, 0, 100, 240}, {3, 112, 0, 100, 60}, {3, 124, 0, 50, 12}});

    REQUIRE(domain::moveNotePitch(bus, kAt, {3, kChord}, 9)); // the highest has room for three
    CHECK(places(bus) == Places {{3, 103, 0}, {3, 115, 0}, {3, 127, 0}});
    CHECK_FALSE(domain::moveNotePitch(bus, kAt, {3, kChord}, 1));
    REQUIRE(domain::moveNotePitch(bus, kAt, {3, kChord}, -3));
    CHECK(pat(bus) == before);
    CHECK_FALSE(bus.canUndo());
    CHECK_FALSE(domain::moveNotePitch(bus, kAt, {4, kChord}, 1)); // no note there

    REQUIRE(domain::setNoteLength(bus, kAt, 3, kChord, 3.0));
    CHECK(heard(bus) == Notes {{3, 100, 0, 100, 360}, {3, 112, 0, 100, 180}, {3, 124, 0, 50, 132}});
    REQUIRE(bus.undo());
    REQUIRE(domain::setNoteLength(bus, kAt, 3, kChord, 1.0)); // none under a quarter step but the tap
    CHECK(heard(bus) == Notes {{3, 100, 0, 100, 120}, {3, 112, 0, 100, 30}, {3, 124, 0, 50, 12}});
    REQUIRE(domain::setNoteVelocity(bus, kAt, 3, kChord, 60));
    CHECK(heard(bus) == Notes {{3, 100, 0, 60, 120}, {3, 112, 0, 60, 30}, {3, 124, 0, 30, 12}});

    REQUIRE(domain::removeStepNote(bus, kAt, 3, kChord));
    CHECK(heard(bus).empty());
    CHECK(pat(bus).cells[5][3].empty());
    CHECK(pat(bus).locks.empty());
    CHECK_FALSE(domain::removeStepNote(bus, kAt, 3, kChord));
    REQUIRE(bus.undo());
    CHECK(heard(bus).size() == 3);
}

TEST_CASE("roll: a note moved by hand stays where it was put; ORIGINAL leaves it", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    put(bus, 2, 60, 9);
    put(bus, 6, 62, 9);
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), 120, 0).moved == 2);
    REQUIRE(domain::moveNoteTicks(bus, kAt, {2, 0}, 40));
    CHECK(domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0).moved == 1);
    CHECK(places(bus) == Places {{2, 60, 40}, {6, 62, 23}});
}

TEST_CASE("roll: NOTE moves one note of a chord, its root too, and steps over the others", "[domain][roll]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    trk(bus).type = model::TrackType::Midi;
    put(bus, 4, 60);
    lock(bus, 4, LockSlot::Note2, 4.0);
    lock(bus, 4, LockSlot::Note3, 7.0);
    const auto before = pat(bus);
    const auto pitches = [&] {
        std::vector<int> out;
        for (const auto& h : heard(bus))
            out.push_back(h.pitch);
        return out;
    };
    REQUIRE(domain::moveNotePitch(bus, kAt, {4, 0}, 2));
    CHECK(pitches() == std::vector {62, 64, 67}); // the others keep their pitches
    REQUIRE(domain::moveNotePitch(bus, kAt, {4, 0}, 1));
    REQUIRE(domain::moveNotePitch(bus, kAt, {4, 0}, 1)); // over the 64
    CHECK(pitches() == std::vector {64, 65, 67});
    REQUIRE(domain::moveNotePitch(bus, kAt, {4, 0}, -1)); // it is still the same note: over it again
    CHECK(pitches() == std::vector {63, 64, 67});
    CHECK(bus.history().undoDepth() == 1); // one turn
    REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
    CHECK_FALSE(domain::moveNotePitch(bus, kAt, {4, 6}, 1)); // no note
    CHECK_FALSE(domain::moveNotePitch(bus, kAt, {4, 0}, 0));

    put(bus, 9, 119);
    CHECK_FALSE(domain::moveNotePitch(bus, kAt, {9, 0}, 1)); // NOTE's highest key
    lock(bus, 9, LockSlot::Note2, 8.0);                      // 127
    CHECK_FALSE(domain::moveNotePitch(bus, kAt, {9, 1}, 1));
    REQUIRE(domain::moveNotePitch(bus, kAt, {9, 1}, -100));
    REQUIRE(domain::moveNotePitch(bus, kAt, {9, 0}, 5)); // with a lower note to be NOTE there is room above
    CHECK(pitches() == std::vector {60, 64, 67, 27, 124});
}

TEST_CASE("roll: TRANSPOSE moves every note by one interval, as far as all of them go", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    trk(bus).midi.notes[0] = 48; // the NOTE of a step without one of its own
    pat(bus).length = 16;
    pat(bus).cells[5][0].trig = model::Trig::Full;
    put(bus, 4, 100, 13);
    lock(bus, 4, LockSlot::Note2, 20.0);
    lock(bus, 4, LockSlot::Note3, -90.0);
    put(bus, 20, 70); // past the pattern's end: not among the notes that play
    const auto before = pat(bus);
    REQUIRE(domain::transposeNotes(bus, kAt, 5));
    CHECK(places(bus) == Places {{0, 53, 0}, {4, 15, 33}, {4, 105, 33}, {4, 125, 33}, {20, 70, 0}});
    REQUIRE(domain::transposeNotes(bus, kAt, 12)); // 127 stops them all
    CHECK(places(bus) == Places {{0, 55, 0}, {4, 17, 33}, {4, 107, 33}, {4, 127, 33}, {20, 70, 0}});
    CHECK_FALSE(domain::transposeNotes(bus, kAt, 1));
    REQUIRE(domain::transposeNotes(bus, kAt, -60)); // … and 0
    CHECK(places(bus) == Places {{0, 38, 0}, {4, 0, 33}, {4, 90, 33}, {4, 110, 33}, {20, 70, 0}});
    CHECK_FALSE(domain::transposeNotes(bus, kAt, 0));
    while (bus.history().undoDepth() > 0)
        REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
}

TEST_CASE("roll: a track's OFF SET and a one-voice synth", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::As1;
    trk(bus).midi.synthPreset = model::kAs1SynthPreset;
    trk(bus).seq.offset = 12; // every step without an OFF SET of its own plays 30 ticks late
    put(bus, 2, 60);
    put(bus, 3, 62);
    CHECK(places(bus) == Places {{2, 60, 30}, {3, 62, 30}});
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {2, 0}, 1)); // one note a step
    REQUIRE(domain::moveNoteTicks(bus, kAt, {2, 0}, -30));   // on the line, against the track's OFF SET
    CHECK(places(bus) == Places {{2, 60, 0}, {3, 62, 30}});
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), 120, 0).moved == 1);
    CHECK(places(bus) == Places {{2, 60, 0}, {3, 62, 0}});
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0).moved == 1);
    CHECK(places(bus) == Places {{2, 60, 0}, {3, 62, 30}});
}

TEST_CASE("roll: QUANTIZE takes a note at the loop's end to its start, whatever the swing", "[domain][roll]")
{
    const int swing = GENERATE(-50, 0, 50);
    CAPTURE(swing);
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).loops.start[5] = 4;
    pat(bus).loops.length[5] = 3; // the line after its last step is an odd one
    put(bus, 6, 60, 40);
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), 120, swing).moved == 1);
    CHECK(places(bus) == Places {{4, 60, 0}});
    REQUIRE(domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0).moved == 1);
    CHECK(places(bus) == Places {{6, 60, 100}});
}

TEST_CASE("roll: an AS-1 step with STRUM is an arpeggio: its notes move on their own, and none is lost",
          "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::As1;
    trk(bus).midi.synthPreset = model::kAs1SynthPreset;
    put(bus, 4, 60);
    lock(bus, 4, LockSlot::Note2, 4.0);
    lock(bus, 4, LockSlot::Note3, 7.0);
    lock(bus, 4, LockSlot::Strum, 30.0);
    REQUIRE(places(bus) == Places {{4, 60, 0}, {4, 64, 0}, {4, 67, 0}});
    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, 1}, 30));
    CHECK(places(bus) == Places {{4, 60, 0}, {4, 64, 30}, {4, 67, 0}});
    REQUIRE(domain::moveNoteSteps(bus, kAt, {4, 1}, 1)); // out of the arpeggio …
    CHECK(places(bus) == Places {{4, 60, 0}, {4, 67, 0}, {5, 64, 30}});
    REQUIRE(domain::moveNoteSteps(bus, kAt, {5, 0}, -1)); // … and back
    CHECK(places(bus) == Places {{4, 60, 0}, {4, 64, 30}, {4, 67, 0}});
}

TEST_CASE("roll: no note of a chord goes before the loop's top, where PLAY would skip all of it", "[domain][roll]")
{
    const int top = GENERATE(0, 4); // the track's loop
    CAPTURE(top);
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).length = 16;
    pat(bus).loops.start[5] = static_cast<std::uint8_t>(top);
    pat(bus).loops.length[5] = 8;
    put(bus, top, 60);
    lock(bus, top, LockSlot::Note2, 4.0);
    put(bus, top + 1, 62);
    lock(bus, top + 1, LockSlot::Note2, 3.0);
    put(bus, top + 3, 72, -4);
    const auto before = pat(bus);
    CHECK_FALSE(domain::moveNoteTicks(bus, kAt, {top, 0}, -1));
    CHECK_FALSE(domain::moveNoteTicks(bus, kAt, {top, 1}, -1));
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {top + 3, 0}, -3)); // early, into the chord
    CHECK(pat(bus) == before);
    REQUIRE(domain::moveNoteTicks(bus, kAt, {top + 1, 0}, -1)); // any other step's may
    CHECK(places(bus) == Places {{top, 60, 0}, {top, 64, 0}, {top + 1, 62, -1}, {top + 1, 65, 0}, {top + 3, 72, -10}});
    // A chord that starts there already, as one can be recorded, moves on as it likes.
    pat(bus) = before;
    pat(bus).cells[5][static_cast<std::size_t>(top)].offset = -12;
    REQUIRE(domain::moveNoteTicks(bus, kAt, {top, 1}, 10));
    REQUIRE(domain::moveNoteTicks(bus, kAt, {top, 1}, -20));
    CHECK(places(bus)[0] == std::array {top, 60, -30});
    CHECK(places(bus)[1] == std::array {top, 64, -40});
}

TEST_CASE("roll: ORIGINAL and QUANTIZE bring no early note into a chord on the loop's first step", "[domain][roll]")
{
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin);
    CAPTURE(static_cast<int>(type));
    edit::CommandBus bus;
    trk(bus).type = type;
    pat(bus).length = 16;
    const auto played = [&](int step, LockSlot slot, double sixteenths, int on = 0) { // from the step `on` further
        model::StepLock l {static_cast<std::uint8_t>(step), 5, slot, 0.0};
        l.takeAt = static_cast<std::int16_t>(std::lround(sixteenths * domain::kStartGrain));
        l.takeStep = static_cast<std::int16_t>(on);
        pat(bus).setLock(l);
    };
    put(bus, 0, 60); // PAD QUANTIZE took both to the line
    lock(bus, 0, LockSlot::Note2, 4.0);
    played(0, LockSlot::NoteDelay1, -0.25);
    played(0, LockSlot::NoteDelay2, 0.1);
    auto done = domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0);
    CHECK(done.moved == 1);
    CHECK(done.kept == 1);
    CHECK(places(bus) == Places {{0, 60, 0}, {0, 64, 12}}); // PLAY would skip both for the early one

    // From another step: the notes that go there do not mix either.
    pat(bus) = {};
    pat(bus).length = 16;
    put(bus, 2, 60);
    played(2, LockSlot::NoteDelay1, -0.25, -2);
    put(bus, 0, 64);
    done = domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0);
    CHECK(done.moved == 0);
    CHECK(done.kept == 1);
    CHECK(places(bus) == Places {{0, 64, 0}, {2, 60, 0}});

    // … nor with one that is early there already.
    pat(bus) = {};
    pat(bus).length = 16;
    put(bus, 0, 64, -10);
    put(bus, 1, 60);
    played(1, LockSlot::NoteDelay1, 0.1, -1);
    done = domain::quantizeNotes(bus, kAt, allSteps(), domain::kOriginalTiming, 0);
    CHECK(done.moved == 0);
    CHECK(done.kept == 1);
    CHECK(places(bus) == Places {{0, 64, -25}, {1, 60, 0}});
}

TEST_CASE("roll: the last note that can be a step's NOTE does not leave higher ones behind", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).length = 16;
    put(bus, 4, 110);
    lock(bus, 4, LockSlot::Note2, 5.0);  // 115
    lock(bus, 4, LockSlot::Note3, 15.0); // 125: over NOTE's highest key
    lock(bus, 4, LockSlot::NoteDelay1, 0.9);
    lock(bus, 4, LockSlot::NoteDelay2, 0.9);
    const auto before = pat(bus);
    SECTION("QUANTIZE would take both of the others away")
    {
        const auto done = domain::quantizeNotes(bus, kAt, allSteps(), 120, 0);
        CHECK(done.moved == 1);
        CHECK(done.kept == 1);
        CHECK(places(bus) == Places {{4, 110, 108}, {4, 125, 0}, {5, 115, 0}});
    }
    SECTION("SHIFT")
    {
        REQUIRE(domain::moveNoteSteps(bus, kAt, {4, 1}, 1));
        CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {4, 0}, 2));
        CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {4, 2}, 2)); // nor can the high one be a step of its own
        CHECK(places(bus) == Places {{4, 110, 108}, {4, 125, 0}, {5, 115, 108}});
        REQUIRE(domain::moveNoteSteps(bus, kAt, {5, 0}, -1));
        REQUIRE(domain::moveNoteSteps(bus, kAt, {4, 0}, 2)); // 115 can stay for it now
        CHECK(places(bus) == Places {{4, 115, 108}, {4, 125, 0}, {6, 110, 108}});
    }
    REQUIRE(bus.undo());
    while (bus.canUndo())
        REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
}

TEST_CASE("roll: a synth of one voice takes another note only into a strummed step", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::As1;
    trk(bus).midi.synthPreset = model::kAs1SynthPreset;
    put(bus, 4, 60);
    lock(bus, 4, LockSlot::Note2, 4.0);
    lock(bus, 4, LockSlot::Strum, 30.0);
    put(bus, 5, 67);
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {4, 1}, 1)); // step 6 plays one note
    REQUIRE(domain::moveNoteSteps(bus, kAt, {5, 0}, -1));
    CHECK(places(bus) == Places {{4, 60, 0}, {4, 64, 0}, {4, 67, 0}});
}

TEST_CASE("roll: one UNDO takes back one note's turn", "[domain][roll]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    trk(bus).type = model::TrackType::Midi;
    for (const int step : {4, 8})
    {
        put(bus, step, 60);
        lock(bus, step, LockSlot::Note2, 4.0);
    }
    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, 0}, 30));
    REQUIRE(domain::moveNoteTicks(bus, kAt, {4, 0}, 100)); // onto the next step: still the same turn
    REQUIRE(domain::moveNoteTicks(bus, kAt, {5, 0}, 5));
    CHECK(bus.history().undoDepth() == 1);
    REQUIRE(domain::moveNoteTicks(bus, kAt, {8, 0}, 30)); // the other step's note of the same pitch
    CHECK(bus.history().undoDepth() == 2);
    REQUIRE(domain::moveNotePitch(bus, kAt, {8, 0}, 1));
    REQUIRE(domain::moveNotePitch(bus, kAt, {8, 0}, 1));
    CHECK(bus.history().undoDepth() == 3);
    REQUIRE(domain::moveNotePitch(bus, kAt, {8, 1}, 1));
    CHECK(bus.history().undoDepth() == 4);
    CHECK(places(bus) == Places {{4, 64, 0}, {5, 60, 15}, {8, 62, 30}, {8, 65, 0}});
    REQUIRE(bus.undo());
    CHECK(places(bus) == Places {{4, 64, 0}, {5, 60, 15}, {8, 62, 30}, {8, 64, 0}});
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(places(bus) == Places {{4, 64, 0}, {5, 60, 15}, {8, 60, 0}, {8, 64, 0}});
}

TEST_CASE("roll: at RATE 1/4 a note keeps its place near the step's end while another starts early", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).loops.rate[5] = model::TrackRate::Quarter;
    put(bus, 1, 60);
    lock(bus, 1, LockSlot::Note2, 4.0);
    REQUIRE(domain::moveNoteTicks(bus, kAt, {1, 1}, 468));
    REQUIRE(domain::moveNoteTicks(bus, kAt, {1, 0}, -110));
    CHECK(places(bus) == Places {{1, 60, -110}, {1, 64, 468}});
}
