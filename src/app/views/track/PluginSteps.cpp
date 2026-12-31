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

// The step's notes as they sound before TRANSPOSE. None when it has no trigger, sets locks only or is silenced.
domain::StepChord soundingChord(const model::Pattern& p, const model::Track& tr, int track, int step)
{
    if (! domain::strikes(p, track, step))
        return {};
    auto chord = domain::chordOf(p, tr, track, step, tr.seq.offset);
    const int shift = pitchLock(p, track, step);
    for (auto& n : std::span(chord.notes).first(static_cast<std::size_t>(chord.count)))
        n.pitch = std::clamp(n.pitch + shift, 0, 127); // lint-ok: the MIDI key range
    return chord;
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
    if (const auto* own = p.lock(step, track, Slot::Velocity); own != nullptr && own->value == 0)
        p.clearLock(step, track, Slot::Velocity); // it kept the step silent
    storeRepeats(p, tr, track, step, static_cast<int>(std::clamp<std::uint32_t>(wanted.repeats, 1, kMaxRepeats)));
    storeChance(p, tr, track, step, std::clamp(static_cast<double>(wanted.chance), 0.0, 1.0) * kPercent);
    return domain::storeChord(p, tr, track, step, *chord, tr.seq.offset);
}
} // namespace

bool PluginSteps::info(sixteen_steps_info_t& out)
{
    if (! here_())
        return false;
    const auto& tr = trackOf(sh_);
    const auto& pat = patternOf(sh_);
    const auto* state = sh_.ctx.state();
    Seen now;
    now.project = sh_.bus().generation();
    now.scene = sh_.scene();
    now.number = sh_.pattern();
    now.track = sh_.track();
    now.pattern = sh_.bus().sceneRevisions()[static_cast<std::size_t>(now.scene)].pattern(
        static_cast<std::size_t>(now.number));
    now.length = sh_.playedSteps(pat.length);
    now.first = state != nullptr ? state->bars.shown() * base::kStepsPerBar : 0;
    const auto grid = pat.loops.grid(now.length, static_cast<std::size_t>(now.track));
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
    const int s = static_cast<int>(step), t = sh_.track();
    const auto chord = soundingChord(pat, tr, t, s);
    out = {};
    out.count = static_cast<std::uint32_t>(chord.count);
    out.repeats = static_cast<std::uint32_t>(repeatsOf(pat, tr, t, s));
    out.chance = static_cast<float>(std::clamp(chanceOf(pat, tr, t, s) / kPercent, 0.0, 1.0));
    for (int i = 0; i < chord.count; ++i)
    {
        const auto& n = chord.notes[static_cast<std::size_t>(i)];
        out.notes[i] = {n.pitch, static_cast<float>(n.velocity / kLoudest), static_cast<float>(n.at / kPerBeat),
                        static_cast<float>(n.length / kPerBeat)};
    }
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
    auto next = pat;
    for (std::size_t i = 0; i < values.size(); ++i)
        if (! store(next, tr, sh_.track(), static_cast<int>(first + i), values[i]))
            return false;
    if (next == pat)
        return true;
    // Each track's plug-in counts its own edits. The SEQUENCE page's keys are small numbers.
    const std::uint64_t join = edit != 0 ? static_cast<std::uint64_t>(sh_.track() + 1) << 32 | edit : 0;
    return sh_.bus().execute(edit::makeSetValue("STEP", domain::patternValue(sh_.scene(), sh_.pattern()), std::move(next),
                                                join != 0 ? edit::Coalesce::Yes : edit::Coalesce::No, join));
}
} // namespace app::track
