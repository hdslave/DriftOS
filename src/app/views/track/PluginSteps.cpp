#include "app/views/track/PluginSteps.h"

#include "app/views/track/TrackShared.h"
#include "base/RetriggerRates.h"
#include "domain/GenerateContext.h"
#include "domain/ModelSlots.h"
#include "domain/NoteSteps.h"
#include "domain/StepChord.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/MusicTime.h"
#include "model/Pattern.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace app::track
{
namespace
{
using Slot = model::LockSlot;
constexpr double kPerBeat = 1.0 / model::musictime::kQuartersPerStep; // the model counts in 1/16 notes
constexpr double kLoudest = 127.0, kPercent = 100.0;
constexpr double kEarliest = -static_cast<double>(model::musictime::kMaxOffset) / model::musictime::kOffsetsPerStep;
constexpr double kLatest = 8.0; // as late as a note can start in its step
constexpr int kMaxRepeats = 16; // lint-ok: RETRIGGER CNT 1–16

const model::Track& trackOf(const Shared& sh)
{
    return sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks[static_cast<std::size_t>(sh.track())];
}
const model::Pattern& patternOf(const Shared& sh)
{
    return sh.project().scenes[static_cast<std::size_t>(sh.scene())].patterns[static_cast<std::size_t>(sh.pattern())];
}

void lock(model::Pattern& p, int step, int track, Slot slot, double value)
{
    p.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, value});
}

// PITCH on a PLUGIN step moves its notes.
int pitchLock(const model::Pattern& p, int track, int step)
{
    const auto* own = p.lock(step, track, Slot::Pitch);
    return own != nullptr ? static_cast<int>(std::lround(own->value)) : 0;
}

// The step's notes as they sound before TRANSPOSE. None when it has no trigger, sets locks only or is silenced. One that
// PITCH moves off the keys does not sound.
domain::StepChord soundingChord(const model::Pattern& p, const model::Track& tr, int track, int step)
{
    if (! domain::strikes(p, track, step))
        return {};
    auto chord = domain::chordOf(p, tr, track, step, tr.seq.offset);
    if (const int shift = pitchLock(p, track, step); shift != 0)
    {
        const auto notes = std::span(chord.notes).first(static_cast<std::size_t>(chord.count));
        for (auto& n : notes)
            n.pitch += shift;
        const auto off = std::ranges::remove_if(notes, [](int key) { return key < 0 || key > 127; }, // lint-ok: MIDI keys
                                                &domain::ChordNote::pitch);
        chord.count -= static_cast<int>(off.size());
    }
    return chord;
}

bool matches(const sixteen_step_focus_t& focus, int key)
{
    return key >= 0 && key < 128 && ((focus.keys[key / 64] >> (key % 64)) & 1u) != 0;
}

double chanceOf(const model::Pattern& p, const model::Track& tr, int track, int step)
{
    const auto* own = p.lock(step, track, Slot::Probability);
    return own != nullptr ? own->value : tr.seq.probability;
}

int repeatsOf(const model::Pattern& p, const model::Track& tr, int track, int step)
{
    const auto* own = p.lock(step, track, Slot::RetriggerCount);
    const int cell = p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].retrig;
    return std::clamp(own != nullptr ? static_cast<int>(std::lround(own->value)) : cell != 0 ? cell : tr.seq.retriggerCount,
                      1, kMaxRepeats);
}

// The RETRIGGER SPD that spreads `count` strikes evenly over the step, as near as there is one.
int evenSpeed(int count)
{
    int best = 0;
    for (int i = 1; i < base::retrig::kCount; ++i)
        if (std::abs(1.0 / base::retrig::divisor(i) - 1.0 / count) < std::abs(1.0 / base::retrig::divisor(best) - 1.0 / count))
            best = i;
    return best;
}

void storeRepeats(model::Pattern& p, const model::Track& tr, int track, int step, int count)
{
    if (count == repeatsOf(p, tr, track, step))
        return; // its RETRIGGER SPD stays, too
    p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].retrig = 0;
    p.clearLock(step, track, Slot::RetriggerCount);
    p.clearLock(step, track, Slot::RetriggerSpeed);
    if (count != tr.seq.retriggerCount)
        lock(p, step, track, Slot::RetriggerCount, count);
    if (const int speed = evenSpeed(count); count > 1 && speed != tr.seq.retriggerSpeed)
        lock(p, step, track, Slot::RetriggerSpeed, speed);
}

void storeChance(model::Pattern& p, const model::Track& tr, int track, int step, double percent)
{
    if (std::abs(percent - chanceOf(p, tr, track, step)) < 0.01)
        return;
    percent = std::round(percent);
    if (percent == tr.seq.probability)
        p.clearLock(step, track, Slot::Probability);
    else
        lock(p, step, track, Slot::Probability, percent);
}

// The step as its plug-in reads it.
sixteen_step_t shownStep(const model::Pattern& p, const model::Track& tr, int track, int step)
{
    const auto chord = soundingChord(p, tr, track, step);
    sixteen_step_t out {};
    out.count = static_cast<std::uint32_t>(chord.count);
    out.repeats = static_cast<std::uint32_t>(repeatsOf(p, tr, track, step));
    out.chance = static_cast<float>(std::clamp(chanceOf(p, tr, track, step) / kPercent, 0.0, 1.0));
    for (int i = 0; i < chord.count; ++i)
    {
        const auto& n = chord.notes[static_cast<std::size_t>(i)];
        out.notes[i] = {n.pitch, static_cast<float>(n.velocity / kLoudest), static_cast<float>(n.at / kPerBeat),
                        static_cast<float>(n.length / kPerBeat)};
    }
    return out;
}

bool same(const sixteen_step_t& a, const sixteen_step_t& b)
{
    return a.count == b.count && a.repeats == b.repeats && a.chance == b.chance &&
           std::ranges::equal(std::span(a.notes).first(a.count), std::span(b.notes).first(b.count),
                              [](const sixteen_step_note_t& x, const sixteen_step_note_t& y) {
                                  return x.key == y.key && x.velocity == y.velocity && x.start == y.start &&
                                         x.length == y.length;
                              });
}

// The wanted notes as a chord. One that the step has already keeps its place, and what it does not change stays exact.
std::optional<domain::StepChord> chordFrom(const sixteen_step_t& wanted, const domain::StepChord& now, bool opensLoop)
{
    const auto near = [](double a, double b) { return std::abs(a - b) < 0.002; };
    const double shortest = model::kShortestNote, longest = params::spec(params::ParamId::MidiLength).maxValue;
    domain::StepChord chord;
    for (const auto& n : std::span(wanted.notes).first(wanted.count))
    {
        if (n.key < 0 || n.key > 127 || ! std::isfinite(n.velocity) || ! std::isfinite(n.start) || // lint-ok: MIDI keys
            ! std::isfinite(n.length) || n.velocity <= 0.0f || n.length <= 0.0f)
            return std::nullopt;
        domain::ChordNote note;
        note.pitch = n.key;
        note.slot = -1;
        // PLAY skips a chord that begins before its loop.
        note.at = std::clamp(static_cast<double>(n.start) * kPerBeat, opensLoop ? 0.0 : kEarliest, kLatest);
        note.velocity = std::clamp(static_cast<double>(n.velocity) * kLoudest, 1.0, kLoudest);
        note.length = std::clamp(static_cast<double>(n.length) * kPerBeat, shortest, longest);
        if (const auto* was = now.find(n.key))
        {
            note.slot = was->slot;
            note.velocity = near(was->velocity, note.velocity) ? was->velocity : note.velocity;
            note.length = near(was->length, note.length) ? was->length : note.length;
            if (near(was->at, note.at) || near(was->at, static_cast<double>(n.start) * kPerBeat))
            {
                note.at = was->at;
                note.take = was->take;
            }
        }
        if (! chord.add(note))
            return std::nullopt; // a key twice
    }
    return chord;
}

bool store(model::Pattern& p, const model::Track& tr, int track, int step, const sixteen_step_t& wanted)
{
    if (wanted.count > SIXTEEN_STEP_NOTES || ! std::isfinite(wanted.chance))
        return false;
    if (same(wanted, shownStep(p, tr, track, step)))
        return true; // it stays exactly as it is, also what a plug-in cannot see of it
    const auto now = soundingChord(p, tr, track, step);
    if (wanted.count == 0)
    {
        if (now.count > 0)
            domain::clearSteps(p, track, base::stepBit(step));
        return true;
    }
    const auto chord = chordFrom(wanted, now, domain::opensLoop(p, track, step));
    if (! chord)
        return false;
    auto& cell = p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)];
    if (cell.empty())
        domain::clearSteps(p, track, base::stepBit(step)); // locks left on an unlit step
    if (cell.empty() || cell.trig == model::Trig::Param)
        cell.trig = model::Trig::Full;
    p.clearLock(step, track, Slot::Pitch); // it is in the notes now
    if (const auto* own = p.lock(step, track, Slot::Velocity); own != nullptr && own->value == 0 &&
                                                             cell.trig != model::Trig::Half)
        p.clearLock(step, track, Slot::Velocity); // it kept the step silent
    storeRepeats(p, tr, track, step, static_cast<int>(std::clamp<std::uint32_t>(wanted.repeats, 1, kMaxRepeats)));
    storeChance(p, tr, track, step, std::clamp(static_cast<double>(wanted.chance), 0.0, 1.0) * kPercent);
    return domain::storeChord(p, tr, track, step, *chord, tr.seq.offset);
}
} // namespace

PluginSteps::Place PluginSteps::place() const
{
    return {sh_.bus().generation(), sh_.scene(), sh_.pattern(), sh_.track()};
}

PluginSteps::Lights PluginSteps::lights(const sixteen_step_focus_t& focus, bool ownTranspose)
{
    const auto& tr = trackOf(sh_);
    const auto& pat = patternOf(sh_);
    const auto* state = sh_.ctx.state();
    const int first = state != nullptr ? state->bars.shown() * base::kStepsPerBar : 0;
    const int end = std::min(first + base::kStepsPerBar, sh_.playedSteps(pat.length));
    // The playhead moves independently of these hits. changes() includes edits, undo and redo before
    // the next UI frame. A plug-in can change the keys of the same pad without editing the document.
    const Part part {focus.key, focus.colour, {focus.keys[0], focus.keys[1]}};
    const LampView view {place(), part, sh_.bus().changes(), first, end, ownTranspose ? 0 : tr.seq.transpose};
    if (view == lampView_)
        return lights_;
    if (part != lampView_.part || view.place != lampView_.place || view.transpose != lampView_.transpose)
        ++lights_.selection;
    lampView_ = view;
    std::uint16_t mask = 0;
    for (int step = first; step < end; ++step)
    {
        if (! domain::strikes(pat, sh_.track(), step))
            continue;
        std::array<domain::StepNote, base::kMidiNotesPerStep> notes {};
        const int count = domain::stepNotes(pat, tr.midi, tr.type, sh_.track(), step, notes);
        const int shift = pitchLock(pat, sh_.track(), step) + view.transpose;
        for (const auto& n : std::span(notes).first(static_cast<std::size_t>(count)))
        {
            const int key = n.pitch + shift;
            if (matches(focus, key))
            {
                mask |= static_cast<std::uint16_t>(1u << (step - first));
                break;
            }
        }
    }
    lights_.hits = mask;
    return lights_;
}

// Work in stored pitches so a step's PITCH lock and the other drums' timings stay intact. A drum can
// have several aliases on one step. Remove all its hits together, with a single undo.
bool PluginSteps::toggle(const sixteen_step_focus_t& focus, bool ownTranspose, int step, int entry)
{
    if (! here_())
        return false;
    const auto& pat = patternOf(sh_);
    const auto& tr = trackOf(sh_);
    const int track = sh_.track();
    if (step < 0 || step >= sh_.playedSteps(pat.length))
        return false;
    auto next = pat;
    auto& cell = next.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)];
    // An unlit step can retain timing and locks from an older pattern. Drop them before
    // choosing the new hit's stored pitch and start. A parameter-only step keeps its locks.
    if (cell.empty())
        domain::clearSteps(next, track, base::stepBit(step));
    const int shift = pitchLock(next, track, step) + (ownTranspose ? 0 : tr.seq.transpose);
    auto chord = domain::chordOf(next, tr, track, step, tr.seq.offset);
    if (chord.count && ! domain::strikes(next, track, step))
    {
        sh_.toast("STEP MUTED");
        return false; // a silent step can still hold other parts
    }
    auto notes = std::span(chord.notes).first(static_cast<std::size_t>(chord.count));
    const auto removed = std::ranges::remove_if(notes, [&](int k) { return matches(focus, k + shift); },
                                                 &domain::ChordNote::pitch);
    chord.count -= static_cast<int>(removed.size());
    if (removed.empty())
    {
        int pitch = static_cast<int>(focus.key) - shift;
        const auto maxNote = params::spec(params::ParamId::MidiNote).maxValue;
        if (pitch < 0 || pitch > maxNote)
        {
            // A repeated bank can still play the selected drum under a large transposition.
            pitch = 0;
            while (pitch <= maxNote && ! matches(focus, pitch + shift))
                ++pitch;
            if (pitch > maxNote)
            {
                sh_.toast("NOTE OUT OF RANGE");
                return false;
            }
        }
        double start = static_cast<double>(domain::playedOffset(next, track, step, tr.seq.offset)) /
                       model::musictime::kOffsetsPerStep;
        if (domain::opensLoop(next, track, step))
            start = std::max(0.0, start);
        if (! chord.add({pitch, -1, start, 100.0, tr.midi.length}))
        {
            sh_.toast("STEP FULL");
            return false;
        }
    }
    if (chord.count == 0)
        domain::clearSteps(next, track, base::stepBit(step));
    else
    {
        if (cell.empty() || cell.trig == model::Trig::Param)
        {
            cell.trig = entry == static_cast<int>(model::Trig::Half) ? model::Trig::Half : model::Trig::Full;
            if (const auto* v = next.lock(step, track, Slot::Velocity); v && v->value == 0)
                next.clearLock(step, track, Slot::Velocity);
        }
        if (! domain::storeChord(next, tr, track, step, chord, tr.seq.offset))
            return false;
    }
    const auto slot = domain::patternValue(sh_.scene(), sh_.pattern());
    return sh_.bus().execute(edit::makeSetValue("STEP", slot, std::move(next), edit::Coalesce::No));
}

bool PluginSteps::info(sixteen_steps_info_t& out)
{
    if (! here_())
        return false;
    const auto& tr = trackOf(sh_);
    const auto& pat = patternOf(sh_);
    const auto* state = sh_.ctx.state();
    Seen now;
    now.place = place();
    now.pattern = sh_.bus().sceneRevisions()[static_cast<std::size_t>(now.place.scene)].pattern(
        static_cast<std::size_t>(now.place.number));
    now.length = sh_.playedSteps(pat.length);
    now.first = state != nullptr ? state->bars.shown() * base::kStepsPerBar : 0;
    const auto grid = pat.loops.grid(now.length, static_cast<std::size_t>(now.place.track));
    now.loopFirst = grid.start;
    now.loopLength = grid.length;
    now.beats = grid.step;
    std::ranges::copy(tr.midi.notes, now.notes.begin());
    now.noteLength = tr.midi.length;
    now.offset = tr.seq.offset;
    now.probability = tr.seq.probability;
    now.repeats = tr.seq.retriggerCount;
    if (serial_ == 0 || now != seen_)
    {
        seen_ = now;
        ++serial_;
    }
    out.serial = serial_;
    out.length = static_cast<std::uint32_t>(now.length);
    out.first = static_cast<std::uint32_t>(now.first);
    out.loop_first = static_cast<std::uint32_t>(now.loopFirst);
    out.loop_length = static_cast<std::uint32_t>(now.loopLength);
    out.playing = sh_.playStep(now.length) - 1;
    out.beats = now.beats;
    return true;
}

bool PluginSteps::read(std::uint32_t step, sixteen_step_t& out)
{
    if (! here_())
        return false;
    const auto& tr = trackOf(sh_);
    const auto& pat = patternOf(sh_);
    if (step >= static_cast<std::uint32_t>(sh_.playedSteps(pat.length)))
        return false;
    out = shownStep(pat, tr, sh_.track(), static_cast<int>(step));
    return true;
}

bool PluginSteps::write(std::uint32_t first, std::span<const sixteen_step_t> values, std::uint32_t edit)
{
    if (! here_())
        return false;
    const auto& tr = trackOf(sh_);
    const auto& pat = patternOf(sh_);
    const auto length = static_cast<std::size_t>(sh_.playedSteps(pat.length));
    if (first >= length || values.size() > length - first)
        return false;
    // The pattern can change under the finger. A drag ends there and does not go on in the next one.
    const auto at = place();
    if (edit != 0 && edit == edit_ && at != editAt_)
        return false;
    auto next = pat;
    for (std::size_t i = 0; i < values.size(); ++i)
        if (! store(next, tr, sh_.track(), static_cast<int>(first + i), values[i]))
            return false;
    edit_ = edit;
    editAt_ = at;
    if (next == pat)
        return true;
    const auto slot = domain::patternValue(sh_.scene(), sh_.pattern());
    if (edit == 0)
        return sh_.bus().execute(edit::makeSetValue("STEP", slot, std::move(next), edit::Coalesce::No));
    // The plug-in's number means nothing once its page was opened again.
    const auto gesture = static_cast<std::uint64_t>(opening_) << 32 | edit;
    return sh_.bus().execute(edit::makeGestureValue("STEP", slot, std::move(next), gesture));
}
} // namespace app::track
