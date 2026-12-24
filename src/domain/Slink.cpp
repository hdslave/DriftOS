#include "domain/Slink.h"

#include "domain/NoteSteps.h"
#include "domain/StepChord.h"
#include "model/MusicTime.h"
#include "model/Pattern.h"
#include "model/StepCondition.h"
#include "model/Track.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <vector>

namespace domain::slink
{
namespace
{
using Slot = model::LockSlot;
constexpr double kHair = 1e-6;       // 1/16 notes
constexpr double kOverlap = 1.0 / 40; // a sliding note's hold past the next one's start: more than both roundings
constexpr double kLeadIn = 1.0 / kStartGrain; // a slide's first pitch sounds for this long, then the note glides
constexpr double kStepsPerBar = model::musictime::kStepsPerBar;
constexpr int kAccented = 127, kPlain = 80;
constexpr int kMaxKey = 119; // what NOTE holds
constexpr double kLongest = 64; // … and LENGTH
// A clock in 1/16 notes, by Clock Div.
constexpr std::array<double, kDivisions> kPeriods {8, 4, 8.0 / 3, 2, 4.0 / 3, 1, 2.0 / 3, 0.5, 1.0 / 3, 0.25};

struct Note
{
    double at = 0, length = 0; // 1/16 notes from the loop's start
    int pitch = 0;
    bool accent = false;
    int from = -1; // it slides in from this pitch, which did not sound (−1: no)
};

bool divides(double part, double whole) noexcept
{
    const double n = whole / part;
    return std::abs(n - std::round(n)) < kHair;
}

std::vector<Note> notesOf(const Score& score, const Options& opt, double span)
{
    const double period = kPeriods[static_cast<std::size_t>(score.division)];
    const double late = opt.swing ? 2 * score.swing - 1 : 0;
    const auto clockAt = [&](int k) { return (k + (k % 2 != 0 ? late : 0)) * period; };
    const auto line = [&](int k) { return std::floor(clockAt(k) / (kStepsPerBar * score.resetBars) + kHair); };
    std::vector<Note> notes;
    int before = 0;
    bool open = false; // the last note is held into this clock
    for (int k = 0; clockAt(k) < span - kHair && (! opt.once || k < score.count); ++k)
    {
        if (score.resetBars > 0 && line(k) != line(k - 1))
            before = 0;
        const auto& from = score.steps[static_cast<std::size_t>(before)];
        before = (before + 1) % score.count;
        const auto& step = score.steps[static_cast<std::size_t>(before)];
        const bool joined = open;
        open = false;
        if (! step.gate && ! from.slide)
            continue;
        const bool slidTo = opt.slides && from.slide;
        const int pitch = slidTo && score.upSlidesHold ? std::min(step.pitch, from.pitch) : step.pitch;
        const double at = clockAt(k), clock = clockAt(k + 1) - at;
        open = opt.slides && step.slide;
        const double length = open ? clock + kOverlap : clock * score.gate;
        const bool tied = joined && notes.back().pitch == pitch;
        if (const double held = tied ? at + length - notes.back().at : 0; tied && held <= kLongest + kOverlap + kHair)
            notes.back().length = std::min(held, kLongest);
        else
        {
            if (tied) // a longer tie is struck again rather than cut short
                notes.back().length = at - notes.back().at;
            notes.push_back({at, length, pitch, step.accent,
                             slidTo && ! joined && from.pitch != pitch ? from.pitch : -1});
        }
    }
    if (open && ! opt.once && ! notes.empty() && notes.front().at == 0)
        notes.front().from = -1; // the loop's last note is held into it
    return notes;
}

// The line, from the loop's second pass on, would not be where the loop starts it again.
bool comesOutEven(const Score& score, const Options& opt, double span)
{
    const double period = kPeriods[static_cast<std::size_t>(score.division)];
    const double phrase = score.count * period, reset = kStepsPerBar * score.resetBars;
    if (opt.once)
        return phrase <= span + kHair;
    if (opt.swing && score.swing != 0.5 && ! divides(2 * period, span))
        return false;
    if (reset > 0 && divides(reset, span))
        return true;
    return divides(phrase, span) && (reset == 0 || divides(phrase, reset));
}

void clearNotes(model::Pattern& p, int step, int track)
{
    for (int i = 0; i < model::kLockSlotCount; ++i)
        if (const auto slot = static_cast<Slot>(i); stepNoteLock(slot) || slot == Slot::Pitch || slot == Slot::Offset)
            p.clearLock(step, track, slot);
}
} // namespace

int midiPitch(std::string_view name) noexcept
{
    constexpr std::string_view keys = "C D EF G A B";
    const auto key = name.empty() || name.front() == ' ' ? keys.npos : keys.find(name.front());
    if (key == keys.npos)
        return -1;
    name.remove_prefix(1);
    const bool sharp = name.starts_with('#');
    name.remove_prefix(sharp ? 1 : 0);
    int octave = 0;
    const auto* end = name.data() + name.size();
    const auto [stop, bad] = std::from_chars(name.data(), end, octave);
    if (bad != std::errc {} || stop != end || octave < -1 || octave > 9)
        return -1;
    const int pitch = (octave + 1) * 12 + static_cast<int>(key) + (sharp ? 1 : 0);
    return pitch <= 127 ? pitch : -1; // lint-ok: the MIDI key range
}

Report print(model::Pattern& p, const model::Track& tr, int track, int length, int projectSwing, bool ownTranspose,
             const Score& score, const Options& opt)
{
    Report r;
    if (track < 0 || track >= base::kTracks || score.count < 1 || score.count > kMaxSteps || score.division < 0 ||
        score.division >= kDivisions)
    {
        r.error = "CANNOT READ SLINK'S STEPS";
        return r;
    }
    const auto t = static_cast<std::size_t>(track);
    const auto grid =
        model::trackloop::gridOf(length, p.loops.start[t], p.loops.length[t], p.loops.rate[t], p.loops.reset);
    const double unit = grid.step / model::musictime::kQuartersPerStep;
    const double swung = grid.swings ? unit * projectSwing / model::musictime::kSwingPerStep : 0;
    const double span = grid.length * unit;
    const auto point = [&](int n) { return n * unit + (n % 2 != 0 ? swung : 0); };
    r.cut = ! comesOutEven(score, opt, span);

    auto& cells = p.cells[t];
    const auto cellOf = [&](int n) -> auto& { return cells[static_cast<std::size_t>(grid.start + n)]; };
    std::array<bool, base::kStepsPerPattern> used {};
    for (int n = 0; n < grid.length; ++n)
    {
        auto& cell = cellOf(n);
        const bool sounds = cell.trig == model::Trig::Full || cell.trig == model::Trig::Half;
        used[static_cast<std::size_t>(n)] = opt.merge && ! cell.empty();
        if (opt.merge)
            continue;
        r.replaced += sounds ? 1 : 0;
        if (sounds)
            cell = {};
        clearNotes(p, grid.start + n, track);
    }

    const int plain = std::clamp(score.accentFrom - 1, 1, kPlain);
    const int transpose = ownTranspose ? 0 : tr.seq.transpose;
    constexpr double earliest = -static_cast<double>(model::musictime::kMaxOffset) / model::musictime::kOffsetsPerStep;
    std::array<StepChord, base::kStepsPerPattern> chords {};
    for (const auto& note : notesOf(score, opt, span))
    {
        const int key = note.pitch - transpose;
        if (key < 0 || key > kMaxKey)
        {
            r.error = "SLINK PLAYS OUTSIDE THE PIANO ROLL";
            return r;
        }
        const int nearest = std::min(static_cast<int>(std::lround(note.at / unit)), grid.length - 1);
        if (used[static_cast<std::size_t>(nearest)])
        {
            ++r.skipped;
            continue;
        }
        const auto put = [&](int n, bool alone) {
            if (n < 0 || n >= grid.length || used[static_cast<std::size_t>(n)])
                return false;
            auto& chord = chords[static_cast<std::size_t>(n)];
            const double at = note.at - point(n);
            // The loop's first step cannot start before the loop, so the first pass would leave the note out.
            if ((alone && chord.count > 0) || at < (n == 0 ? -kHair : earliest) || at > unit)
                return false;
            const double velocity = opt.accents && note.accent ? kAccented : plain;
            const int from = note.from - transpose;
            const bool slides = note.from >= 0 && from >= 0 && from <= kMaxKey && chord.find(from) == nullptr &&
                                chord.count + 2 <= base::kMidiNotesPerStep;
            if (! chord.add({key, -1, at + (slides ? kLeadIn : 0), velocity,
                             std::max(note.length, model::kShortestNote)}))
                return false;
            if (slides)
                chord.add({from, -1, at, velocity, kOverlap});
            return true;
        };
        bool placed = false;
        for (const bool alone : {true, false})
            for (const int n : {nearest, nearest - 1, nearest + 1})
                placed = placed || put(n, alone);
        if (! placed)
        {
            r.error = "NOTES TOO CLOSE - USE A FASTER TRACK RATE";
            return r;
        }
        ++r.written;
    }
    if (r.written == 0)
    {
        r.error = r.skipped > 0 ? "NO FREE STEPS" : "SLINK PLAYS NO NOTES HERE";
        return r;
    }

    for (int n = 0; n < grid.length; ++n)
    {
        const auto& chord = chords[static_cast<std::size_t>(n)];
        if (chord.count == 0)
            continue;
        const int s = grid.start + n;
        clearNotes(p, s, track);
        if (const auto* v = p.lock(s, track, Slot::Velocity); v != nullptr && v->value == 0)
            p.clearLock(s, track, Slot::Velocity); // it would keep the step silent
        cellOf(n) = {.trig = model::Trig::Full};
        // The track's own values must not change the step again.
        const auto plainly = [&](Slot slot, bool differs, double value) {
            if (differs || p.lock(s, track, slot) != nullptr)
                p.setLock({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(track), slot, value});
        };
        plainly(Slot::Strum, tr.midi.strum != 0, 0);
        plainly(Slot::RetriggerCount, tr.seq.retriggerCount > 1, 1);
        plainly(Slot::Probability, tr.seq.probability < 100, 100); // lint-ok: percent
        plainly(Slot::Condition, tr.seq.condition != model::condition::kAlways, model::condition::kAlways);
        if (! storeChord(p, tr, track, s, chord, tr.seq.offset))
        {
            r.error = "SLINK PLAYS OUTSIDE THE PIANO ROLL";
            return r;
        }
    }
    // Slink's own line does not pass the track's MIDI FX or GENERATE, so the exported steps skip them on this pattern.
    if (! opt.merge && (tr.seq.gen.enabled ||
                        std::ranges::any_of(tr.midiFx, [](const auto& fx) { return fx.type != 0 && ! fx.bypass; })))
    {
        p.midiFxOff[t] = true;
        p.printedGenerator[t] = tr.seq.gen.enabled;
    }
    return r;
}
} // namespace domain::slink
