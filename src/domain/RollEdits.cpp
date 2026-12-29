#include "domain/RollEdits.h"

#include "domain/ModelSlots.h"
#include "domain/NoteSteps.h"
#include "domain/StepChord.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace domain
{
namespace
{
constexpr double kMaxEarly = static_cast<double>(model::musictime::kMaxOffset) / model::musictime::kOffsetsPerStep;
constexpr double kHair = 0.25 / kStartGrain; // well under the grain the starts are kept to
constexpr int kMaxNote = 119;                // NOTE's highest key

struct Where
{
    const model::Pattern& pattern;
    const model::Track& track;
    int t = 0;
    TrackPattern at;
};

Where whereOf(const model::Project& p, TrackPattern at) noexcept
{
    at = {at.scene & (base::kScenes - 1), at.pattern & (base::kPatterns - 1), at.track & (base::kTracks - 1)};
    const auto& scene = p.scenes[static_cast<std::size_t>(at.scene)];
    return {scene.patterns[static_cast<std::size_t>(at.pattern)], scene.tracks[static_cast<std::size_t>(at.track)],
            at.track, at};
}

enum class Knob : int { Time = 8, Pitch = 9, Transpose = 10 }; // after StepEdits' own turns
constexpr int kChordTurn = 128; // added to a pitch: the chord of that note

// `what` and `others`: the turns of one knob join while they stay the same.
void turned(edit::CommandBus& bus, const Where& w, model::Pattern next, std::string_view label, Knob knob, int what,
            std::uint32_t others = 0)
{
    bus.execute(edit::makeSetValue(label, patternValue(w.at.scene, w.at.pattern), std::move(next), edit::Coalesce::Yes,
                                   static_cast<std::uint64_t>(others) << 32 | static_cast<std::uint64_t>(knob) << 24 |
                                       static_cast<std::uint64_t>(what) << 8 | static_cast<std::uint64_t>(w.t)));
}

// The track's steps in time: 1/16 notes from its loop's first step. A note stays among the steps that play, or among
// those that do not.
struct Grid
{
    model::trackloop::Loop loop {};
    int length = 16;
    double spacing = 1.0; // 1/16 notes a step (RATE)

    Grid(const Where& w, int maxSteps) noexcept
        : loop(model::trackloop::effectiveLoop(model::playedSteps(w.pattern.length, maxSteps),
                                               w.pattern.loops.start[static_cast<std::size_t>(w.t)],
                                               w.pattern.loops.length[static_cast<std::size_t>(w.t)])),
          length(model::playedSteps(w.pattern.length, maxSteps)),
          spacing(model::trackloop::quartersPerStep(w.pattern.loops.rate[static_cast<std::size_t>(w.t)]) /
                  model::musictime::kQuartersPerStep)
    {
    }
    bool plays(int step) const noexcept { return step >= loop.start && step < loop.start + loop.length; }
    double lineOf(int step) const noexcept { return (step - loop.start) * spacing; }
    double span() const noexcept { return loop.length * spacing; }
    int wrapped(int step) const noexcept
    {
        const int phase = (step - loop.start) % loop.length;
        return loop.start + phase + (phase < 0 ? loop.length : 0);
    }
    // A start this far from a step's own line can stay in the step.
    bool reaches(double at) const noexcept
    {
        return at > -std::min(1.0, spacing) + kHair && at >= -kMaxEarly - kHair && at < spacing - kHair;
    }
    // Moves a note of `step` to `time`: in its own step where that reaches, else to the nearest one that does. False:
    // no step there.
    bool place(double time, int& step, double& at) const noexcept
    {
        const bool loops = plays(step);
        for (const double pass : {0.0, span(), -span()})
            if (const double here = time + pass - lineOf(step); (loops || pass == 0.0) && reaches(here))
            {
                at = here;
                return true;
            }
        int to = static_cast<int>(std::floor(time / spacing + 0.5)); // the later of two as near, before the loop too
        if (time - to * spacing < -kMaxEarly)
            --to;
        const double rest = time - to * spacing;
        to += loop.start;
        if (loops)
            to = wrapped(to);
        else if (to < 0 || to >= length || plays(to))
            return false;
        step = to;
        at = rest;
        return true;
    }
};

struct Moving
{
    ChordNote note {};
    int from = 0, to = 0;
    double at = 0.0; // where it starts on `to`
    std::optional<Take> take {};
    bool kept = false;

    bool changed() const noexcept
    {
        return to != from || at != note.at || take != note.take;
    }
    void stay() noexcept
    {
        to = from;
        at = note.at;
        take = note.take;
        kept = true;
    }
};

// What a step's notes share, and a note takes with it: the trigger and every lock that is not of its notes.
bool sameSound(const model::Pattern& p, int track, int a, int b)
{
    if (a == b)
        return true;
    const auto& cells = p.cells[static_cast<std::size_t>(track)];
    const auto &x = cells[static_cast<std::size_t>(a)], &y = cells[static_cast<std::size_t>(b)];
    if (x.trig != y.trig || x.retrig != y.retrig)
        return false;
    const auto shared = [&](const model::StepLock& l, int step) {
        return l.track == track && l.step == step && l.slot != model::LockSlot::Offset && ! stepNoteLock(l.slot);
    };
    const auto covers = [&](int one, int other) {
        return std::ranges::all_of(p.locks, [&](const model::StepLock& l) {
            if (! shared(l, one))
                return true;
            const auto* twin = p.lock(other, track, l.slot);
            return twin != nullptr && twin->value == l.value && twin->change == l.change &&
                   twin->rollShape == l.rollShape;
        });
    };
    return covers(a, b) && covers(b, a);
}

constexpr bool early(double at) noexcept { return at < -kHair; }

// Writes the notes where they go, all at once: a step whose notes all left is free for others. A note that cannot be
// where it should goes back to where it was, which can in turn be in the way of another. `top`: the loop's first step.
// PLAY starts there and skips a step that begins before it, so early notes and others do not come together on it. A
// step's only note may be early, a chord that starts all at once, and those of one that was early already.
model::Pattern rearranged(const Where& w, std::vector<Moving>& notes, int top)
{
    const auto& now = w.pattern;
    const auto& cells = now.cells[static_cast<std::size_t>(w.t)];
    const auto most = [&](int step) {
        return oneVoice(now, w.track.midi, w.track.type, w.t, step) ? std::size_t {1}
                                                                    : std::size_t {base::kMidiNotesPerStep};
    };
    base::StepMask voiced; // the steps whose notes are all in `notes`
    for (const auto& n : notes)
        voiced.set(static_cast<std::size_t>(n.from));
    const bool wasEarly =
        std::ranges::any_of(notes, [&](const Moving& n) { return n.from == top && early(n.note.at); });
    using Notes = std::vector<Moving*>;
    std::array<Notes, base::kStepsPerPattern> steps;
    for (bool settled = false; ! settled;)
    {
        settled = true;
        for (auto& s : steps)
            s.clear();
        for (const bool home : {true, false}) // a step's own notes come before the ones that arrive
            for (auto& n : notes)
            {
                if ((n.to == n.from) != home)
                    continue;
                auto& there = steps[static_cast<std::size_t>(n.to)];
                const bool room =
                    voiced[static_cast<std::size_t>(n.to)] || cells[static_cast<std::size_t>(n.to)].empty();
                const auto clashes = [&](const Moving* o) {
                    return o->note.pitch == n.note.pitch || (n.to == top && early(o->at) != early(n.at));
                };
                if (home ||
                    (room && there.size() < most((there.empty() ? &n : there.front())->from) &&
                     std::ranges::none_of(there, clashes) &&
                     (there.empty() ? n.note.pitch <= kMaxNote : sameSound(now, w.t, there.front()->from, n.from))))
                    there.push_back(&n);
                else
                {
                    n.stay();
                    settled = false;
                }
            }
        const auto& opening = steps[static_cast<std::size_t>(top)];
        const auto starts = [](const Moving* n) { return early(n->at); };
        if (! wasEarly && std::ranges::any_of(opening, starts) && ! std::ranges::all_of(opening, starts))
        {
            for (auto* n : opening)
                if (starts(n))
                    n->stay();
            settled = false;
        }
        const auto root = [](const Moving* n) { return n->note.pitch <= kMaxNote; }; // one that can be the step's NOTE
        for (const auto& there : steps)
            if (! there.empty() && std::ranges::none_of(there, root))
            {
                Moving* lowest = nullptr; // … the last of them does not leave the higher ones
                for (auto& n : notes)
                    if (n.from == there.front()->to && n.to != n.from && root(&n) &&
                        (lowest == nullptr || n.note.pitch < lowest->note.pitch))
                        lowest = &n;
                if (lowest != nullptr)
                {
                    lowest->stay();
                    settled = false;
                }
            }
    }
    model::Pattern next = now;
    base::StepMask changed;
    for (const auto& n : notes)
        if (n.to != n.from)
        {
            changed.set(static_cast<std::size_t>(n.from));
            changed.set(static_cast<std::size_t>(n.to));
        }
    clearSteps(next, w.t, changed);
    std::vector<model::StepLock> locks;
    for (int step = 0; step < base::kStepsPerPattern; ++step)
    {
        const auto& there = steps[static_cast<std::size_t>(step)];
        if (there.empty() ||
            (! changed[static_cast<std::size_t>(step)] && std::ranges::none_of(there, &Moving::changed)))
            continue;
        if (changed[static_cast<std::size_t>(step)])
        {
            const int from = there.front()->from;
            next.cells[static_cast<std::size_t>(w.t)][static_cast<std::size_t>(step)] =
                cells[static_cast<std::size_t>(from)];
            locks.clear();
            std::ranges::copy_if(now.locks, std::back_inserter(locks),
                                 [&](const model::StepLock& l) { return l.track == w.t && l.step == from; });
            for (auto& l : locks)
            {
                l.step = static_cast<std::uint8_t>(step);
                next.setLock(l);
            }
        }
        StepChord chord;
        for (const auto* n : there)
        {
            auto note = n->note;
            note.at = n->at;
            note.take = n->take;
            if (n->from != there.front()->from)
                note.slot = -1; // it takes a free one in this chord
            chord.add(note);
        }
        storeChord(next, w.track, w.t, step, chord, w.track.seq.offset);
    }
    return next;
}

// The notes that sound on the steps of `mask`, where they are.
std::vector<Moving> notesOn(const Where& w, const base::StepMask& mask)
{
    std::vector<Moving> out;
    for (int step = 0; step < base::kStepsPerPattern; ++step)
    {
        if (! mask[static_cast<std::size_t>(step)])
            continue;
        const auto chord = chordOf(w.pattern, w.track, w.t, step, w.track.seq.offset);
        for (const auto& n : std::span(chord.notes).first(static_cast<std::size_t>(chord.count)))
            out.push_back({n, step, step, n.at, n.take, false});
    }
    return out;
}

bool sameStart(double a, double b) noexcept { return std::abs(a - b) < kHair; }

base::StepMask first(int steps) noexcept
{
    base::StepMask mask;
    for (int s = 0; s < std::min(steps, base::kStepsPerPattern); ++s)
        mask.set(static_cast<std::size_t>(s));
    return mask;
}

using Chosen = std::vector<Moving*>; // the notes an edit moves, of one step
bool among(const Chosen& chosen, const Moving& n) noexcept { return std::ranges::find(chosen, &n) != chosen.end(); }

// The notes but the chosen ones, in any order. They stay while those move, so this names them wherever they are.
std::uint32_t othersOf(const std::vector<Moving>& notes, const Chosen& chosen) noexcept
{
    std::uint64_t sum = 0;
    for (const auto& n : notes)
        if (! among(chosen, n))
        {
            const auto at = static_cast<std::uint64_t>(std::lround(n.note.at * kStartGrain) + 4 * kStartGrain);
            const auto x =
                (at << 16 | static_cast<std::uint64_t>(n.from) << 8 | static_cast<std::uint64_t>(n.note.pitch)) *
                0x9E3779B97F4A7C15ULL; // lint-ok: a hash's odd constant
            sum += x ^ x >> 29;
        }
    return static_cast<std::uint32_t>(sum >> 32);
}

// Every note of the pattern with those at `place` changed: the others can be in their way.
bool moveChosen(edit::CommandBus& bus, TrackPattern where, RollPlace place, int maxSteps,
                bool (*move)(const Grid&, const Chosen&, int by), int by)
{
    if (by == 0 || place.step < 0 || place.step >= base::kStepsPerPattern)
        return false;
    const auto w = whereOf(bus.project(), where);
    auto notes = notesOn(w, first(base::kStepsPerPattern));
    Chosen chosen;
    for (auto& n : notes)
        if (n.from == place.step && (place.slot == kWholeChord || n.note.slot == place.slot))
            chosen.push_back(&n);
    const Grid grid(w, maxSteps);
    if (chosen.empty() || ! move(grid, chosen, by))
        return false;
    const int to = chosen.front()->to;
    const bool chord = chosen.size() > 1;
    if (chord && std::ranges::any_of(notes, [&](const Moving& n) { return n.to == to && ! among(chosen, n); }))
        return false;
    for (auto* n : chosen)
        n->take.reset(); // moved by hand: this is where it belongs now
    auto next = rearranged(w, notes, grid.loop.start);
    if (std::ranges::any_of(chosen, &Moving::kept) || next == w.pattern)
        return false;
    turned(bus, w, std::move(next), "ROLL", Knob::Time, chosen.front()->note.pitch + (chord ? kChordTurn : 0),
           othersOf(notes, chosen));
    return true;
}
} // namespace

QuantizeResult quantizeNotes(edit::CommandBus& bus, TrackPattern where, base::StepMask steps, int gridTicks,
                             int swingPercent, int maxSteps)
{
    const auto w = whereOf(bus.project(), where);
    const Grid grid(w, maxSteps);
    const double line = static_cast<double>(std::max(gridTicks, 1)) / kRollTicksPerStep;
    const double swing = std::clamp(swingPercent, -50, 50) * line / 200.0;
    // The whole pattern's notes take part: those off `steps` stay, and can be in the way or be joined.
    auto notes = notesOn(w, first(base::kStepsPerPattern));
    for (auto& n : notes)
    {
        if (! steps[static_cast<std::size_t>(n.from)] || (gridTicks == kOriginalTiming && ! n.note.take))
            continue;
        Take take = n.note.take.value_or(Take {0, n.note.at});
        const bool loops = grid.plays(n.from);
        int home = loops ? grid.wrapped(n.from + take.step) : n.from + take.step; // the step it was played on
        if (home < 0 || home >= base::kStepsPerPattern || grid.plays(home) != loops) // not in the pattern any more
        {
            home = n.from;
            take = {0, n.note.at};
        }
        if (gridTicks == kOriginalTiming)
        {
            n.to = home;
            n.at = take.at;
            if (! grid.reaches(take.at) && ! grid.place(grid.lineOf(home) + take.at, n.to, n.at)) // PAD QUANTIZE's
                n.stay();
            else
                n.take.reset();
            continue;
        }
        const double played = grid.lineOf(home) + take.at;
        const double k = std::floor(played / line + 0.5 + kHair);
        double target = k * line + (std::lround(k) % 2 != 0 ? swing : 0.0);
        if (loops && std::max(target, k * line) > grid.span() - kHair)
            target = 0.0; // the loop's end is its start, where no swing moves the line
        n.to = home;
        if (! grid.place(target, n.to, n.at))
        {
            n.stay();
            continue;
        }
        n.take = Take {home - n.to, take.at};
    }
    auto next = rearranged(w, notes, grid.loop.start);
    QuantizeResult result;
    for (const auto& n : notes)
    {
        result.moved += n.to != n.from || ! sameStart(n.at, n.note.at) ? 1 : 0;
        result.kept += n.kept ? 1 : 0;
    }
    if (result.moved > 0)
        bus.execute(edit::makeSetValue(gridTicks == kOriginalTiming ? "ORIGINAL TIMING" : "QUANTIZE",
                                       patternValue(w.at.scene, w.at.pattern), std::move(next), edit::Coalesce::No));
    return result;
}

bool moveNoteSteps(edit::CommandBus& bus, TrackPattern where, RollPlace note, int steps, int maxSteps)
{
    return moveChosen(
        bus, where, note, maxSteps,
        [](const Grid& grid, const Chosen& notes, int by) {
            const int from = notes.front()->from, to = std::clamp(from + by, 0, std::max(from, grid.length - 1));
            for (auto* n : notes)
                n->to = to;
            return to != from;
        },
        steps);
}

bool moveNoteTicks(edit::CommandBus& bus, TrackPattern where, RollPlace note, int ticks, int maxSteps)
{
    return moveChosen(
        bus, where, note, maxSteps,
        [](const Grid& grid, const Chosen& notes, int by) {
            const auto timeOf = [&](const Moving& n) {
                return grid.lineOf(n.from) + n.note.at + static_cast<double>(by) / kRollTicksPerStep;
            };
            const int from = notes.front()->from;
            for (const auto* n : notes)
                if (const double time = timeOf(*n);
                    grid.plays(from) && (time < -kMaxEarly - kHair || time > grid.span() - kHair))
                    return false; // the loop's ends
            if (notes.size() == 1)
                return grid.place(timeOf(*notes.front()), notes.front()->to, notes.front()->at);
            const auto reached = [&](int step)
            {
                return step >= 0 && step < base::kStepsPerPattern && grid.plays(step) == grid.plays(from) &&
                       (step == from || grid.plays(step) || step < grid.length) &&
                       std::ranges::all_of(
                           notes, [&](const Moving* n) { return grid.reaches(timeOf(*n) - grid.lineOf(step)); });
            };
            // It stays on its step while all its notes reach that, then goes to the one nearest to its first note.
            const double first =
                timeOf(**std::ranges::min_element(notes, {}, [&](const Moving* n) { return timeOf(*n); }));
            const int near = grid.loop.start + static_cast<int>(std::floor(first / grid.spacing + 0.5));
            for (const int step : {from, near, near + 1, near - 1})
                if (reached(step))
                {
                    for (auto* n : notes)
                    {
                        n->to = step;
                        n->at = timeOf(*n) - grid.lineOf(step);
                    }
                    return true;
                }
            return false;
        },
        ticks);
}

bool moveNotePitch(edit::CommandBus& bus, TrackPattern where, RollPlace note, int semitones)
{
    if (semitones == 0 || note.step < 0 || note.step >= base::kStepsPerPattern)
        return false;
    const auto w = whereOf(bus.project(), where);
    auto chord = chordOf(w.pattern, w.track, w.t, note.step, w.track.seq.offset);
    if (note.slot == kWholeChord)
    {
        int up = 127, down = 127;
        const auto notes = std::span(chord.notes).first(static_cast<std::size_t>(chord.count));
        for (const auto& n : notes)
        {
            up = std::min(up, (n.slot == 0 ? kMaxNote : 127) - n.pitch);
            down = std::min(down, n.pitch);
        }
        const int by = std::clamp(semitones, -down, std::max(up, 0));
        if (notes.empty() || by == 0)
            return false;
        for (auto& n : notes)
            n.pitch += by;
    }
    else if (auto* moved = chord.bySlot(note.slot))
    {
        const int from = moved->pitch, by = semitones > 0 ? 1 : -1;
        int pitch = std::clamp(from + semitones, 0, 127);
        while (pitch != from && pitch >= 0 && pitch <= 127 && chord.find(pitch) != nullptr)
            pitch += by; // another note of the chord is there: past it
        if (pitch == from || pitch < 0 || pitch > 127)
            return false;
        moved->pitch = pitch;
    }
    else
        return false;
    model::Pattern next = w.pattern;
    if (! storeChord(next, w.track, w.t, note.step, chord, w.track.seq.offset) || next == w.pattern)
        return false;
    turned(bus, w, std::move(next), "ROLL", Knob::Pitch,
           note.step * (static_cast<int>(base::kMidiNotesPerStep) + 1) + note.slot + 1);
    return true;
}

bool transposeNotes(edit::CommandBus& bus, TrackPattern where, int semitones, int maxSteps)
{
    const auto w = whereOf(bus.project(), where);
    const auto notes = notesOn(w, first(model::playedSteps(w.pattern.length, maxSteps)));
    const bool deck = w.track.type == model::TrackType::Deck;
    const int low = deck ? model::kFirstDeckCue : 0;
    const int high = deck ? model::kFirstDeckCue + base::kPads - 1 : 127;
    int up = 127, down = 127;
    const auto root = [&](int step) {
        const auto* own = w.pattern.lock(step, w.t, model::kNoteSlots[0]);
        return own != nullptr ? static_cast<int>(std::lround(own->value)) : w.track.midi.notes[0];
    };
    for (const auto& n : notes)
    {
        up = std::min({up, high - n.note.pitch, kMaxNote - root(n.from)});
        down = std::min({down, n.note.pitch - low, root(n.from)});
    }
    const int by = std::clamp(semitones, -std::max(down, 0), std::max(up, 0));
    if (notes.empty() || by == 0)
        return false;
    model::Pattern next = w.pattern;
    for (const auto& n : notes) // NOTE2–8 lie around NOTE: they go with it
        next.setLock({static_cast<std::uint8_t>(n.from), static_cast<std::uint8_t>(w.t), model::kNoteSlots[0],
                      static_cast<double>(root(n.from) + by), model::LockChange::Revert});
    turned(bus, w, std::move(next), "TRANSPOSE NOTES", Knob::Transpose, 0);
    return true;
}
} // namespace domain
