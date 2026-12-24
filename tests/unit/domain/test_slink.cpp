// domain::slink (EXPORT TO PIANO ROLL): what Slink's sequencer sounds comes out of the steps again, read back as the
// piano roll reads them — the clock after a reset plays step 2, swing, gates, slides both ways, ties, accents, bar
// resets — on straight, swung, faster and slower tracks; what the export replaces, keeps and refuses.
#include "domain/Slink.h"

#include "domain/StepChord.h"
#include "model/MusicTime.h"
#include "model/Pattern.h"
#include "model/StepCondition.h"
#include "model/Track.h"
#include "model/TrackLoop.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
using namespace domain::slink;
using Slot = model::LockSlot;
constexpr double kOver = 1.0 / 40; // a sliding note's hold past the next one

struct Heard
{
    double at = 0;
    int pitch = 0, velocity = 0;
    double length = 0;
    bool operator== (const Heard& o) const
    {
        return std::abs(at - o.at) < 0.005 && pitch == o.pitch && velocity == o.velocity &&
               std::abs(length - o.length) < 0.005;
    }
};
std::ostream& operator<< (std::ostream& os, const Heard& h)
{
    return os << h.at << ": " << h.pitch << " v" << h.velocity << " for " << h.length;
}

struct Rig
{
    model::Pattern pattern;
    model::Track track;
    int swing = 0;
    bool own = false;
    Report report;

    Rig() { track.type = model::TrackType::Plugin; }
    Report& print(const Score& score, const Options& options = {}, int length = 16)
    {
        report = domain::slink::print(pattern, track, 0, length, swing, own, score, options);
        return report;
    }
    std::vector<Heard> heard(int length = 16) const
    {
        const auto grid = model::trackloop::gridOf(length, pattern.loops.start[0], pattern.loops.length[0],
                                                   pattern.loops.rate[0], pattern.loops.reset);
        const double unit = grid.step / 0.25, late = grid.swings ? unit * swing / model::musictime::kSwingPerStep : 0;
        std::vector<Heard> out;
        for (int n = 0; n < grid.length; ++n)
        {
            const auto chord = domain::chordOf(pattern, track, 0, grid.start + n, track.seq.offset);
            for (int k = 0; k < chord.count; ++k)
            {
                const auto& note = chord.notes[static_cast<std::size_t>(k)];
                out.push_back({n * unit + (n % 2 != 0 ? late : 0) + note.at,
                               note.pitch + (own ? 0 : track.seq.transpose),
                               static_cast<int>(std::lround(note.velocity)), note.length});
            }
        }
        std::ranges::sort(out, {}, &Heard::at);
        return out;
    }
};

// Every step gated, one key each: 40, 41 … from step 1.
Score line(int count)
{
    Score s;
    s.count = count;
    for (int i = 0; i < count; ++i)
        s.steps[static_cast<std::size_t>(i)] = {40 + i, true, false, false};
    return s;
}
} // namespace

TEST_CASE("Slink export: a pitch's text is a key", "[slink]")
{
    CHECK(midiPitch("C-1") == 0);
    CHECK(midiPitch("C2") == 36);
    CHECK(midiPitch("F#3") == 54);
    CHECK(midiPitch("B4") == 71);
    CHECK(midiPitch("G9") == 127);
    for (const auto* bad : {"", " ", "G#9", "C4x", "C", "0", "H2", "C10", "C2+30"})
    {
        INFO(bad);
        CHECK(midiPitch(bad) == -1);
    }
}

TEST_CASE("Slink export: the first clock plays step 2; gates, accents and rests", "[slink]")
{
    Rig rig;
    auto score = line(4);
    score.steps[2].gate = false;
    score.steps[1].accent = true;
    REQUIRE(rig.print(score).error.empty());
    CHECK(rig.report.written == 12);
    CHECK_FALSE(rig.report.cut);
    const auto notes = rig.heard();
    REQUIRE(notes.size() == 12);
    CHECK(notes[0] == Heard {0, 41, 127, 0.5});
    CHECK(notes[1] == Heard {2, 43, 80, 0.5});
    CHECK(notes[2] == Heard {3, 40, 80, 0.5});
    CHECK(notes[3] == Heard {4, 41, 127, 0.5});

    // ACCENTS OFF, and a Slink that accents from a lower velocity.
    REQUIRE(rig.print(score, {.accents = false}).error.empty());
    CHECK(rig.heard()[0].velocity == 80);
    score.accentFrom = 60;
    REQUIRE(rig.print(score).error.empty());
    CHECK(rig.heard()[0].velocity == 127);
    CHECK(rig.heard()[1].velocity == 59);
}

TEST_CASE("Slink export: slides hold into the next note; up in TB-3PO they stay, and a tie is one note", "[slink]")
{
    Rig rig;
    auto score = line(4);
    score.steps[0] = {50, true, false, false};
    score.steps[1] = {48, true, false, true}; // slides down to an ungated step, which sounds all the same
    score.steps[2] = {45, false, true, true}; // slides up
    score.steps[3] = {52, true, false, false};
    REQUIRE(rig.print(score).error.empty());
    auto notes = rig.heard();
    REQUIRE(notes.size() == 16);
    CHECK(notes[0] == Heard {0, 48, 80, 1 + kOver});
    CHECK(notes[1] == Heard {1, 45, 127, 1 + kOver});
    CHECK(notes[2] == Heard {2, 52, 80, 0.5});
    CHECK(notes[3] == Heard {3, 50, 80, 0.5});

    score.upSlidesHold = true;
    REQUIRE(rig.print(score).error.empty());
    notes = rig.heard();
    REQUIRE(notes.size() == 12);
    CHECK(notes[0] == Heard {0, 48, 80, 1 + kOver});
    CHECK(notes[1] == Heard {1, 45, 127, 1.5}); // 52 stays at 45: one note, to the end of the second's gate
    CHECK(notes[2] == Heard {3, 50, 80, 0.5});

    // SLIDES OFF: every step strikes at its own pitch, for its gate.
    REQUIRE(rig.print(score, {.slides = false}).error.empty());
    notes = rig.heard();
    REQUIRE(notes.size() == 16);
    CHECK(notes[1] == Heard {1, 45, 127, 0.5});
    CHECK(notes[2] == Heard {2, 52, 80, 0.5});
}

TEST_CASE("Slink export: a tie longer than LENGTH goes is struck again and never falls silent", "[slink]")
{
    Rig rig;
    Score score;
    score.count = 2;
    score.steps[0] = score.steps[1] = {48, true, false, true};
    REQUIRE(rig.print(score, {}, 32).error.empty());
    CHECK(rig.heard(32) == std::vector<Heard> {{0, 48, 80, 32 + kOver}});
    REQUIRE(rig.print(score, {}, 64).error.empty());
    CHECK(rig.heard(64) == std::vector<Heard> {{0, 48, 80, 64}});
    REQUIRE(rig.print(score, {}, 128).error.empty());
    CHECK(rig.heard(128) == std::vector<Heard> {{0, 48, 80, 64}, {64, 48, 80, 64}});
}

TEST_CASE("Slink export: a slide out of a silent step starts at that step's pitch", "[slink]")
{
    Rig rig;
    rig.track.seq.transpose = GENERATE(0, 2);
    auto score = line(4);
    score.steps[0] = {40, false, false, false};
    score.steps[1] = {52, false, false, true}; // silent, and slides on
    score.steps[2] = {45, true, true, false};
    score.steps[3] = {41, false, false, false};
    constexpr double lead = 1.0 / 240;
    REQUIRE(rig.print(score, {.once = true}).error.empty());
    auto notes = rig.heard();
    CHECK(rig.report.written == 1); // Slink's notes are counted, not the slide's first pitch
    REQUIRE(notes.size() == 2);
    CHECK(notes[0] == Heard {1, 52, 127, kOver});
    CHECK(notes[1] == Heard {1 + lead, 45, 127, 0.5});
    CHECK(notes[1].at > notes[0].at);
    CHECK(notes[0].length > lead); // it still sounds when the note comes, so Slink glides

    // The first note's slide comes from the loop's last note, which is held into it: nothing goes before it.
    auto round = line(4);
    round.steps[0].slide = true;
    REQUIRE(rig.print(round).error.empty());
    CHECK(rig.heard().size() == 16);
    REQUIRE(rig.print(round, {.once = true}).error.empty());
    CHECK(rig.heard().size() == 5);

    // Up, in TB-3PO, the pitch stays: nothing to slide.
    score.steps[2].pitch = 60;
    score.upSlidesHold = true;
    REQUIRE(rig.print(score, {.once = true}).error.empty());
    notes = rig.heard();
    REQUIRE(notes.size() == 1);
    CHECK(notes[0] == Heard {1, 52, 127, 0.5});
    REQUIRE(rig.print(score, {.once = true, .slides = false}).error.empty());
    REQUIRE(rig.heard().size() == 1);
    CHECK(rig.heard()[0].pitch == 60);
}

TEST_CASE("Slink export: Slink's swing on straight and swung projects", "[slink]")
{
    Rig rig;
    rig.swing = GENERATE(0, 60);
    rig.track.seq.offset = GENERATE(0, 9);
    CAPTURE(rig.swing, rig.track.seq.offset);
    auto score = line(4);
    score.swing = 0.625;
    REQUIRE(rig.print(score).error.empty());
    auto notes = rig.heard();
    REQUIRE(notes.size() == 16);
    for (int k = 0; k < 16; ++k)
    {
        const bool odd = k % 2 != 0;
        CHECK(notes[static_cast<std::size_t>(k)] ==
              Heard {k + (odd ? 0.25 : 0.0), 40 + (k + 1) % 4, 80, odd ? 0.375 : 0.625});
    }
    REQUIRE(rig.print(score, {.swing = false}).error.empty());
    notes = rig.heard();
    REQUIRE(notes.size() == 16);
    CHECK(notes[3] == Heard {3, 40, 80, 0.5});
}

TEST_CASE("Slink export: bar resets, and a line that does not fit the loop", "[slink]")
{
    Rig rig;
    rig.pattern.length = 32;
    auto score = line(6);
    REQUIRE(rig.print(score, {}, 32).error.empty());
    CHECK(rig.report.cut); // 32 is not a multiple of 6
    CHECK(rig.heard(32)[16].pitch == 45);
    score.resetBars = 1;
    REQUIRE(rig.print(score, {}, 32).error.empty());
    CHECK_FALSE(rig.report.cut); // the reset brings it back to the top at every bar
    CHECK(rig.heard(32)[16].pitch == 41);
    score.resetBars = 4;
    REQUIRE(rig.print(score, {}, 32).error.empty());
    CHECK(rig.report.cut);

    // ONCE: one pass, the rest empty.
    REQUIRE(rig.print(score, {.once = true}, 32).error.empty());
    CHECK(rig.report.written == 6);
    CHECK_FALSE(rig.report.cut);
    CHECK(rig.heard(32).size() == 6);
}

TEST_CASE("Slink export: triplet, slow and fast clocks", "[slink]")
{
    Rig rig;
    auto score = line(3);
    score.division = 4; // 1/8T
    REQUIRE(rig.print(score).error.empty());
    auto notes = rig.heard();
    REQUIRE(notes.size() == 12);
    for (int k = 0; k < 12; ++k)
        CHECK(notes[static_cast<std::size_t>(k)] == Heard {k * 4.0 / 3, 40 + (k + 1) % 3, 80, 2.0 / 3});

    score.division = 3; // 1/8
    REQUIRE(rig.print(score).error.empty());
    CHECK(rig.heard()[1] == Heard {2, 42, 80, 1});

    // 1/32: two notes share a step, each with a start of its own.
    score.division = 7;
    REQUIRE(rig.print(score).error.empty());
    notes = rig.heard();
    REQUIRE(notes.size() == 32);
    for (int k = 0; k < 32; ++k)
        CHECK(notes[static_cast<std::size_t>(k)] == Heard {k * 0.5, 40 + (k + 1) % 3, 80, 0.25});

    // Two of the same key cannot: nothing is lost in silence, and a faster track takes them.
    for (auto& step : score.steps)
        step.pitch = 40;
    CHECK(rig.print(score).error == "NOTES TOO CLOSE - USE A FASTER TRACK RATE");
    rig.pattern.loops.rate[0] = model::TrackRate::ThirtySecond;
    REQUIRE(rig.print(score).error.empty());
    notes = rig.heard();
    REQUIRE(notes.size() == 16);
    CHECK(notes[15] == Heard {7.5, 40, 80, 0.25});
}

TEST_CASE("Slink export: REPLACE clears the loop's notes and keeps the rest; KEEP USED skips used steps", "[slink]")
{
    Rig rig;
    auto& p = rig.pattern;
    p.loops.start[0] = 4;
    p.loops.length[0] = 8;
    p.cells[1][4].trig = model::Trig::Full;
    for (const int s : {0, 4, 5, 7})
        p.cells[0][static_cast<std::size_t>(s)] = {model::Trig::Full, 33, 20, 3};
    p.setLock({4, 0, Slot::Volume, 74});
    p.setLock({4, 0, Slot::Pitch, 300});
    p.setLock({4, 0, Slot::Note3, 7});
    p.setLock({4, 0, Slot::NoteLen3, 0.5});
    p.setLock({4, 0, Slot::NoteDelay3, 0.5});
    p.setLock({7, 0, Slot::MidiLength, 4});
    const auto before = p;
    auto score = line(4);
    score.steps[0].gate = false; // the clocks at loop steps 4 and 8 rest

    REQUIRE(rig.print(score, {.merge = true}).error.empty());
    CHECK(rig.report.written == 4);
    CHECK(rig.report.skipped == 2); // steps 5 and 6 of the pattern; the third used one is a rest
    CHECK(rig.report.replaced == 0);
    CHECK(p.cells[0][4] == before.cells[0][4]);
    CHECK(p.lock(4, 0, Slot::Note3) != nullptr);

    p = before;
    REQUIRE(rig.print(score).error.empty());
    CHECK(rig.report.written == 6);
    CHECK(rig.report.replaced == 3);
    CHECK(p.cells[0][0] == before.cells[0][0]); // outside the loop
    CHECK(p.cells[1] == before.cells[1]);
    CHECK(p.cells[0][7].empty());
    CHECK(p.lock(7, 0, Slot::MidiLength) == nullptr);
    REQUIRE(p.lock(4, 0, Slot::Volume) != nullptr);
    CHECK(p.lock(4, 0, Slot::Volume)->value == 74);
    CHECK(p.lock(4, 0, Slot::Pitch) == nullptr);
    CHECK(p.lock(4, 0, Slot::NoteLen3) == nullptr);
    CHECK(p.cells[0][4].retrig == 0);
    const auto notes = rig.heard();
    REQUIRE(notes.size() == 6);
    CHECK(notes[0] == Heard {0, 41, 80, 0.5});
}

TEST_CASE("Slink export: the track's own settings do not change the line", "[slink]")
{
    Rig rig;
    rig.track.seq.transpose = 5;
    rig.track.midi.notes[1] = 7;
    rig.track.midi.length = 3;
    rig.track.midi.strum = 4;
    rig.track.seq.retriggerCount = 3;
    rig.track.seq.probability = 50;
    rig.track.seq.condition = model::condition::kFirst;
    rig.track.seq.gen.enabled = true;
    rig.own = GENERATE(false, true); // whether Slink adds TRANSPOSE itself
    auto score = line(16);
    REQUIRE(rig.print(score).error.empty());
    const auto notes = rig.heard();
    REQUIRE(notes.size() == 16);
    CHECK(notes[0] == Heard {0, 41, 80, 0.5});
    CHECK(rig.pattern.lock(0, 0, Slot::MidiNote)->value == (rig.own ? 41 : 36));
    CHECK(rig.pattern.lock(0, 0, Slot::Strum)->value == 0);
    CHECK(rig.pattern.lock(0, 0, Slot::RetriggerCount)->value == 1);
    CHECK(rig.pattern.lock(0, 0, Slot::Probability)->value == 100);
    CHECK(rig.pattern.lock(0, 0, Slot::Condition)->value == model::condition::kAlways);
    CHECK(rig.pattern.midiFxOff[0]);
    CHECK(rig.pattern.printedGenerator[0]);
}

TEST_CASE("Slink export: it says why it cannot", "[slink]")
{
    Rig rig;
    auto score = line(4);
    for (auto& step : score.steps)
        step.gate = false;
    CHECK(rig.print(score).error == "SLINK PLAYS NO NOTES HERE");
    score = line(4);
    score.steps[2].pitch = 121;
    CHECK(rig.print(score).error == "SLINK PLAYS OUTSIDE THE PIANO ROLL");
    score = line(4);
    for (auto& cell : rig.pattern.cells[0])
        cell.trig = model::Trig::Full;
    CHECK(rig.print(score, {.merge = true}).error == "NO FREE STEPS");
    score.count = 0;
    CHECK_FALSE(rig.print(score).error.empty());
}
