#include "domain/StepEdits.h"

#include "domain/ModelSlots.h"
#include "domain/NoteSteps.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "engine/seq/Generative.h"
#include "model/BarMode.h"
#include "model/Project.h"
#include "model/Track.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <vector>

namespace domain
{
namespace
{
constexpr int kBarSteps = base::kStepsPerBar;

const model::Pattern& patternOf(const model::Project& p, TrackPattern at) noexcept
{
    return p.scenes[static_cast<std::size_t>(at.scene & (base::kScenes - 1))]
        .patterns[static_cast<std::size_t>(at.pattern & (base::kPatterns - 1))];
}

bool inRange(int step, StepRange r) noexcept
{
    return step >= r.first && step < r.first + r.count;
}

void commit(edit::CommandBus& bus, TrackPattern at, model::Pattern next, std::string_view label, edit::Coalesce c,
            std::uint64_t subkey = 0)
{
    bus.execute(edit::makeSetValue(label, patternValue(at.scene, at.pattern), std::move(next), c, subkey));
}

constexpr std::array<model::LockSlot, 3> kChordLocks {model::LockSlot::Note2, model::LockSlot::Note3,
                                                      model::LockSlot::Note4};
} // namespace

StepRange shiftRange(int length, int bar) noexcept
{
    const int len = std::clamp(length, 1, base::kStepsPerPattern);
    if (bar < 0)
        return {0, len};
    const int first = std::min(bar, base::kBarsPerPattern - 1) * kBarSteps;
    return first >= len ? StepRange {first, 0} : StepRange {first, std::min(len - first, kBarSteps)};
}

base::StepMask barSteps(int bar, std::uint32_t mask) noexcept
{
    const int b = std::clamp(bar, 0, base::kBarsPerPattern - 1);
    return base::StepMask{mask & 0xFFFFu} << (b * kBarSteps);
}

int countTriggers(const model::Pattern& p, int track, base::StepMask steps) noexcept
{
    const auto& cells = p.cells[static_cast<std::size_t>(track & (base::kTracks - 1))];
    int n = 0;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
        if (steps[s] && ! cells[s].empty())
            ++n;
    return n;
}

void rotateTrack(model::Pattern& p, int track, StepRange r, int detents) noexcept
{
    if (r.count < 2)
        return;
    const int d = ((detents % r.count) + r.count) % r.count;
    if (d == 0)
        return;
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    auto& cells = p.cells[t];
    std::array<model::StepCell, base::kStepsPerPattern> column {};
    for (int i = 0; i < r.count; ++i)
        column[static_cast<std::size_t>(i)] = cells[static_cast<std::size_t>(r.first + i)];
    for (int i = 0; i < r.count; ++i)
        cells[static_cast<std::size_t>(r.first + (i + d) % r.count)] = column[static_cast<std::size_t>(i)];
    // The locks travel with their cells: re-key the track's locks inside the range, then restore the order.
    bool moved = false;
    for (auto& l : p.locks)
        if (l.track == t && inRange(l.step, r))
        {
            l.step = static_cast<std::uint8_t>(r.first + (l.step - r.first + d) % r.count);
            moved = true;
        }
    if (moved)
        std::sort(p.locks.begin(), p.locks.end(), model::StepLock::before);
}

int clearSteps(model::Pattern& p, int track, base::StepMask steps)
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    int n = 0;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
    {
        if (! steps[s])
            continue;
        auto& c = p.cells[t][s];
        n += c.empty() ? 0 : 1;
        c = model::StepCell {};
    }
    std::erase_if(p.locks, [&](const model::StepLock& l) { return l.track == t && l.step < base::kStepsPerPattern && steps[l.step]; });
    return n;
}

int zeroOffsets(model::Pattern& p, int track, base::StepMask steps)
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    int n = 0;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
    {
        if (! steps[s])
            continue;
        auto& c = p.cells[t][static_cast<std::size_t>(s)];
        const bool locked = p.clearLock(s, static_cast<int>(t), model::LockSlot::Offset);
        if (c.offset != 0 || locked)
            ++n;
        c.offset = 0;
    }
    return n;
}

namespace
{
// FREE SLIDE and DRIFT: give step `s` the timing its note plays at, the engine's OFF SET (the step's lock, else its own
// timing, else the track's) plus `slide` (1/48 of a 1/16, rounded), within ±47. A lock keeps the result; so does a zero that must
// stand in for a track OFF SET. True when the step changed.
bool bakeSlide(model::Pattern& p, int s, int track, int trackOffset, double slide)
{
    constexpr int kMaxOffset = model::musictime::kMaxOffset;
    auto& c = p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(s)];
    const auto* lock = p.lock(s, track, model::LockSlot::Offset);
    const int own = lock != nullptr ? static_cast<int>(std::lround(lock->value))
                    : c.offset != 0 ? c.offset
                                    : trackOffset;
    const int at = std::clamp(own + static_cast<int>(std::lround(slide)), -kMaxOffset, kMaxOffset);
    if (at == own)
        return false;
    if (lock != nullptr || (at == 0 && trackOffset != 0))
        p.setLock(model::StepLock {static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(track),
                                   model::LockSlot::Offset, static_cast<double>(at),
                                   lock != nullptr ? lock->change : model::LockChange::Revert});
    else
        c.offset = static_cast<std::int8_t>(at);
    return true;
}
} // namespace

int writeGenerative(edit::CommandBus& bus, TrackPattern at, const engine::seq::GenPosition& pos, int maxSteps)
{
    const int scene = at.scene & (base::kScenes - 1);
    const auto track = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    const auto& settings = bus.project().scenes[static_cast<std::size_t>(scene)].tracks[track].seq.gen;
    if (! settings.enabled)
        return 0;
    const auto spec = engine::seq::specFrom(settings, bus.project().settings.tempo);
    const auto& now = patternOf(bus.project(), at);
    const int length = model::playedSteps(now.length, maxSteps);
    const auto loop = model::trackloop::effectiveLoop(length, now.loops.start[track], now.loops.length[track]);
    const auto cycle = pos.cycle(length, loop, now.loops.rate[track], now.loops.reset);
    const int trackOffset = bus.project().scenes[static_cast<std::size_t>(scene)].tracks[track].seq.offset;
    // A FREE SLIDE counts 1/48 of the track's own step. A step's OFF SET counts 1/48 of a 1/16.
    const double slideScale =
        model::trackloop::ownGrid(length, loop, now.loops.rate[track])
            ? model::trackloop::gridOf(length, loop.start, loop.length, now.loops.rate[track], now.loops.reset).step /
                  model::musictime::kQuartersPerStep
            : 1.0;
    model::Pattern next = now;
    base::StepMask clear;
    int changed = 0;
    engine::seq::RandomHalf half;
    for (int phase = 0; phase < loop.length; ++phase)
    {
        const int s = loop.start + phase;
        if (s < 0 || s >= length)
            continue;
        auto& c = next.cells[track][static_cast<std::size_t>(s)];
        const bool stored = ! c.empty();
        const auto d =
            engine::seq::decide(spec, stored, phase, loop.length, cycle.advance(phase), pos.seed, pos.starts, &half);
        // FREE SLIDE and DRIFT both move the note: bake them together, to the nearest 1/48 the step can hold.
        const double moved =
            (d.offset + static_cast<double>(d.drift) / engine::seq::kGenDriftPerOffset) * slideScale;
        if (! d.play)
        {
            if (c.empty())
                continue;
            c = {};
            clear.set(static_cast<std::size_t>(s));
            ++changed;
        }
        else if (d.bare || (d.hit && spec.route != 1 && c.trig == model::Trig::Param))
        {
            // The cell's own hit, on an empty step or (PLAY, ADD) a PARAM step: a FULL trigger at the chaos's
            // velocity. A burst becomes a RETRIGGER CNT lock, as the engine plays it (a lock already there wins).
            c.trig = model::Trig::Full;
            c.velocity = static_cast<std::uint8_t>(std::clamp(d.velocity, 1, 127));
            if (d.burst >= 2 && c.retrig == 0 &&
                next.lock(s, static_cast<int>(track), model::LockSlot::RetriggerCount) == nullptr)
                next.setLock(model::StepLock {static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(track),
                                              model::LockSlot::RetriggerCount, static_cast<double>(d.burst),
                                              model::LockChange::Revert});
            ++changed;
            bakeSlide(next, s, static_cast<int>(track), trackOffset, moved);
        }
        else if (moved != 0.0 && bakeSlide(next, s, static_cast<int>(track), trackOffset, moved))
            ++changed;
    }
    if (clear.any())
        std::erase_if(next.locks, [&](const model::StepLock& l) {
            return l.track == track && l.step < base::kStepsPerPattern && clear[l.step];
        });
    if (next == now)
        return 0;
    // The written steps now hold DRIFT's moves, so DRIFT turns off in the same undo step: left on, it would move the
    // written notes a second time (and a second WRITE STEPS would add it again).
    const bool drifts = settings.drift != 0;
    const bool group = drifts && ! bus.inGroup();
    if (group)
        bus.beginGroup("GENERATE TO STEPS");
    commit(bus, at, std::move(next), "GENERATE TO STEPS", edit::Coalesce::No);
    if (drifts)
        bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::SeqGenDrift,
            base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {static_cast<int>(track)}), 0.0,
            edit::Coalesce::No));
    if (group)
        bus.endGroup();
    return changed;
}

bool shiftSteps(edit::CommandBus& bus, TrackPattern at, int bar, int detents, int maxSteps)
{
    const auto& now = patternOf(bus.project(), at);
    const auto r = shiftRange(model::playedSteps(now.length, maxSteps), bar);
    if (r.count < 2 || detents % r.count == 0)
        return false;
    model::Pattern next = now;
    rotateTrack(next, at.track, r, detents);
    if (next == now) // an empty range of cells and locks: nothing to undo
        return false;
    commit(bus, at, std::move(next), "SHIFT", edit::Coalesce::Yes,
           (1ULL << 8) | static_cast<std::uint64_t>(at.track & (base::kTracks - 1)));
    return true;
}

int clearTriggers(edit::CommandBus& bus, TrackPattern at, base::StepMask steps)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const int n = clearSteps(next, at.track, steps);
    if (next == now)
        return 0;
    commit(bus, at, std::move(next), "CLEAR TRIGGERS", edit::Coalesce::No);
    return n;
}

int quantizeOffsets(edit::CommandBus& bus, TrackPattern at, base::StepMask steps)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const int n = zeroOffsets(next, at.track, steps);
    if (n == 0)
        return 0;
    commit(bus, at, std::move(next), "QUANTIZE", edit::Coalesce::No);
    return n;
}

int sequencedSlice(const model::Pattern& pattern, const model::StepLock& lock, int sliceCount) noexcept
{
    if (lock.slot != model::LockSlot::Slice || lock.step >= pattern.length || lock.step >= base::kStepsPerPattern ||
        lock.track >= base::kTracks || pattern.cells[lock.track][lock.step].trig != model::Trig::Full)
        return -1;
    // Match the sample instrument's rounding and leave missing slices silent.
    const float value = static_cast<float>(lock.value);
    return value >= 0.0f && value + 0.5f < static_cast<float>(sliceCount) ? static_cast<int>(value + 0.5f) : -1;
}

int randomizeSlices(edit::CommandBus& bus, TrackPattern at, base::StepMask steps, int sliceCount)
{
    if (sliceCount < 2 || sliceCount > base::kSlices || steps.none())
        return 0;
    const auto& now = patternOf(bus.project(), at);
    edit::StepAt where {base::SceneIndex {at.scene & (base::kScenes - 1)},
                        base::PatternIndex {at.pattern & (base::kPatterns - 1)},
                        base::TrackIndex {at.track & (base::kTracks - 1)}, 0};
    auto command = std::make_unique<edit::CommandGroup>("RANDOMIZE SLICES");
    std::uniform_int_distribution<int> different(1, sliceCount - 1);
    for (const auto& lock : now.locks)
    {
        if (lock.track != where.track.value() || lock.step >= base::kStepsPerPattern || ! steps[lock.step])
            continue;
        const int slice = sequencedSlice(now, lock, sliceCount);
        if (slice < 0)
            continue;
        static thread_local std::mt19937 random {std::random_device {}()};
        where.step = lock.step;
        const auto replacement = static_cast<double>((slice + different(random)) % sliceCount);
        command->add(std::make_unique<edit::SetStepLock>(where, lock.slot,
                                                        edit::SetStepLock::Lock {replacement, lock.change},
                                                        edit::Coalesce::No));
    }
    // Publish lock changes together, so the engine refreshes the pattern without reinstalling the scene.
    const int n = static_cast<int>(command->size());
    return n > 0 && bus.execute(std::move(command)) ? n : 0;
}

int clearLocks(edit::CommandBus& bus, TrackPattern at, int slot, int step)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const auto t = static_cast<unsigned>(at.track & (base::kTracks - 1));
    const auto n = std::erase_if(next.locks, [&](const model::StepLock& l) {
        return l.track == t && static_cast<int>(l.slot) == slot && (step < 0 || l.step == step);
    });
    if (n == 0)
        return 0;
    commit(bus, at, std::move(next), "CLEAR MOTION", edit::Coalesce::No);
    return static_cast<int>(n);
}

int clearAllLocks(edit::CommandBus& bus, TrackPattern at)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const auto t = static_cast<unsigned>(at.track & (base::kTracks - 1));
    const auto n = std::erase_if(next.locks, [&](const model::StepLock& l) { return l.track == t; });
    if (n == 0)
        return 0;
    commit(bus, at, std::move(next), "CLEAR MOTION", edit::Coalesce::No);
    return static_cast<int>(n);
}

std::uint64_t lockedSlots(const model::Pattern& p, int track, base::StepMask* steps, std::uint64_t* high,
                          int maxSteps) noexcept
{
    constexpr int kWord = 64; // lint-ok: bits of one mask word, not a count
    static_assert(model::kLockSlotCount <= 2 * kWord, "two words of slot bits");
    const auto t = static_cast<unsigned>(track & (base::kTracks - 1));
    std::uint64_t slots = 0, upper = 0;
    base::StepMask at;
    const int length = model::playedSteps(p.length, maxSteps);
    for (const auto& l : p.locks)
        if (l.track == t && l.step < length)
        {
            const int s = static_cast<int>(l.slot);
            if (s < kWord)
                slots |= std::uint64_t {1} << s;
            else if (s < 2 * kWord)
                upper |= std::uint64_t {1} << (s - kWord);
            at[l.step] = true;
        }
    if (steps != nullptr)
        *steps = at;
    if (high != nullptr)
        *high = upper;
    return slots;
}

bool toggleStep(edit::CommandBus& bus, TrackPattern at, int step, model::Trig entry)
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return false;
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const auto t = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    auto& c = next.cells[t][static_cast<std::size_t>(step)];
    const bool set = c.empty();
    if (set)
    {
        c = model::StepCell {};
        c.trig = entry == model::Trig::Off ? model::Trig::Full : entry;
    }
    else
        clearSteps(next, at.track, base::stepBit(step));
    commit(bus, at, std::move(next), "STEP", edit::Coalesce::No);
    return set;
}

// ---- ROLL
bool moveStep(edit::CommandBus& bus, TrackPattern at, int from, int to)
{
    if (from < 0 || from >= base::kStepsPerPattern || to < 0 || to >= base::kStepsPerPattern || from == to)
        return false;
    const auto& now = patternOf(bus.project(), at);
    const auto t = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    if (now.cells[t][static_cast<std::size_t>(from)].empty() || ! now.cells[t][static_cast<std::size_t>(to)].empty())
        return false;
    model::Pattern next = now;
    next.cells[t][static_cast<std::size_t>(to)] = next.cells[t][static_cast<std::size_t>(from)];
    next.cells[t][static_cast<std::size_t>(from)] = model::StepCell {};
    // The target holds no trigger, but it can hold locks: they give way to the moved step's, so the note sounds as
    // it did and no (step, track, slot) is locked twice.
    std::erase_if(next.locks, [&](const model::StepLock& l) { return l.track == t && l.step == to; });
    for (auto& l : next.locks)
        if (l.track == t && l.step == from)
            l.step = static_cast<std::uint8_t>(to);
    std::sort(next.locks.begin(), next.locks.end(), model::StepLock::before);
    commit(bus, at, std::move(next), "ROLL", edit::Coalesce::Yes,
           (2ULL << 8) | static_cast<std::uint64_t>(at.track & (base::kTracks - 1)));
    return true;
}

bool addStepNote(edit::CommandBus& bus, TrackPattern at, int step, int pitch, model::Trig entry)
{
    if (step < 0 || step >= base::kStepsPerPattern || pitch < 0 || pitch > 127)
        return false;
    const auto& prj = bus.project();
    const auto& trk = prj.scenes[static_cast<std::size_t>(at.scene & (base::kScenes - 1))]
                          .tracks[static_cast<std::size_t>(at.track & (base::kTracks - 1))];
    const auto& now = patternOf(prj, at);
    const auto t = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    const auto& c = now.cells[t][static_cast<std::size_t>(step)];
    const bool sounding = c.trig == model::Trig::Full || c.trig == model::Trig::Half;
    std::array<StepNote, base::kMidiNotesPerStep> notes {};
    const int n = sounding ? stepNotes(now, trk.midi, trk.type, at.track, step, notes) : 0;
    for (int k = 0; k < n; ++k)
        if (notes[static_cast<std::size_t>(k)].pitch == pitch)
            return false; // already sounds there
    model::Pattern next = now;
    if (n == 0) // empty, PARAM or silenced: voice the step (its other locks voice with it)
    {
        auto& nc = next.cells[t][static_cast<std::size_t>(step)];
        if (! sounding)
        {
            nc = model::StepCell {};
            nc.trig = entry == model::Trig::Half ? model::Trig::Half : model::Trig::Full;
            nc.velocity = 100;
        }
        next.setLock(model::StepLock {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(t),
                                      model::LockSlot::MidiNote, static_cast<double>(pitch),
                                      model::LockChange::Revert});
        // The new note starts from the track's chord and velocity: a leftover NOTE2–4 lock would add keys the tap
        // never placed, and a MidiVelocity lock of 0 would keep the step silent.
        for (const auto slot : kChordLocks)
            next.clearLock(step, static_cast<int>(t), slot);
        if (const auto* vel = next.lock(step, static_cast<int>(t), model::LockSlot::MidiVelocity);
            vel != nullptr && std::lround(vel->value) == 0)
            next.clearLock(step, static_cast<int>(t), model::LockSlot::MidiVelocity);
    }
    else
    {
        const int max = trk.usesAs1() ? 1 : static_cast<int>(base::kMidiNotesPerStep);
        if (n >= max)
            return false;
        bool used[base::kMidiNotesPerStep] = {};
        for (int k = 0; k < n; ++k)
            used[static_cast<std::size_t>(notes[static_cast<std::size_t>(k)].slot)] = true;
        int slot = -1;
        for (int i = 1; i < static_cast<int>(base::kMidiNotesPerStep); ++i)
            if (! used[static_cast<std::size_t>(i)])
            {
                slot = i;
                break;
            }
        if (slot < 0)
            return false;
        const auto* mn = now.lock(step, static_cast<int>(t), model::LockSlot::MidiNote);
        const int root = mn != nullptr ? static_cast<int>(std::lround(mn->value)) : trk.midi.notes[0];
        const int offset = pitch - root;
        if (offset == 0) // a second root would read as OFF
            return false;
        next.setLock(model::StepLock {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(t),
                                      kChordLocks[static_cast<std::size_t>(slot - 1)], static_cast<double>(offset),
                                      model::LockChange::Revert});
    }
    commit(bus, at, std::move(next), "ROLL", edit::Coalesce::No);
    return true;
}

bool removeStepNote(edit::CommandBus& bus, TrackPattern at, int step, int slot)
{
    if (step < 0 || step >= base::kStepsPerPattern || slot < 0 || slot >= static_cast<int>(base::kMidiNotesPerStep))
        return false;
    const auto& prj = bus.project();
    const auto& trk = prj.scenes[static_cast<std::size_t>(at.scene & (base::kScenes - 1))]
                          .tracks[static_cast<std::size_t>(at.track & (base::kTracks - 1))];
    const auto& now = patternOf(prj, at);
    std::array<StepNote, base::kMidiNotesPerStep> notes {};
    const int n = stepNotes(now, trk.midi, trk.type, at.track, step, notes);
    bool sounds = false;
    for (int k = 0; k < n; ++k)
        sounds |= notes[static_cast<std::size_t>(k)].slot == slot;
    if (! sounds)
        return false;
    if (slot == 0 && n > 1)
        return false; // the root of a sounding chord: clear the step instead
    const auto t = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    model::Pattern next = now;
    if (slot == 0)
        clearSteps(next, at.track, base::stepBit(step));
    else
        next.setLock(model::StepLock {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(t),
                                      kChordLocks[static_cast<std::size_t>(slot - 1)], 0.0,
                                      model::LockChange::Revert});
    if (next == now)
        return false;
    commit(bus, at, std::move(next), "ROLL", edit::Coalesce::No);
    return true;
}

// ---- POLYMETER
void storeLoop(model::Pattern& p, int track, int start, int length, int maxSteps) noexcept
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    const int first = std::clamp(start, 0, base::kStepsPerPattern - 1);
    const int len = std::clamp(length, 1, base::kStepsPerPattern - first);
    const bool whole = first == 0 && len == model::playedSteps(p.length, maxSteps);
    p.loops.start[t] = static_cast<std::uint8_t>(whole ? 0 : first);
    p.loops.length[t] = static_cast<std::uint8_t>(whole ? 0 : len);
}

bool setTrackLoop(edit::CommandBus& bus, TrackPattern at, int start, int length, int maxSteps)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    storeLoop(next, at.track, start, length, maxSteps);
    if (next == now)
        return false;
    commit(bus, at, std::move(next), "TRACK LENGTH", edit::Coalesce::Yes,
           (3ULL << 8) | static_cast<std::uint64_t>(at.track & (base::kTracks - 1)));
    return true;
}

bool setTrackRate(edit::CommandBus& bus, TrackPattern at, model::TrackRate rate)
{
    const auto& now = patternOf(bus.project(), at);
    const auto t = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    if (now.loops.rate[t] == rate)
        return false;
    model::Pattern next = now;
    next.loops.rate[t] = rate;
    commit(bus, at, std::move(next), "TRACK RATE", edit::Coalesce::Yes,
           (4ULL << 8) | static_cast<std::uint64_t>(at.track & (base::kTracks - 1)));
    return true;
}

bool setLoopReset(edit::CommandBus& bus, TrackPattern at, model::PhaseReset reset)
{
    const auto& now = patternOf(bus.project(), at);
    if (now.loops.reset == reset)
        return false;
    model::Pattern next = now;
    next.loops.reset = reset;
    commit(bus, at, std::move(next), "RESET", edit::Coalesce::Yes, 5ULL << 8);
    return true;
}
} // namespace domain
