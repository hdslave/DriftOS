#include "domain/StepEdits.h"
#include "domain/RollTiming.h"

#include "domain/GenerateContext.h"
#include "domain/ModelSlots.h"
#include "domain/NoteSteps.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "engine/seq/Generative.h"
#include "engine/seq/KitWindow.h"
#include "engine/seq/Sequencer.h"
#include "model/BarMode.h"
#include "model/GenerateKit.h"
#include "model/StepCondition.h"
#include "model/Project.h"
#include "model/Scales.h"
#include "model/Track.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <span>
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <optional>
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

constexpr auto kChordLocks = std::span {model::kNoteSlots}.subspan(1);

void clearOwnValues(model::Pattern& p, int step, int track, std::size_t slot)
{
    p.clearLock(step, track, model::kNoteVelSlots[slot]);
    p.clearLock(step, track, model::kNoteLenSlots[slot]);
}

// A step's notes as they sound, by NOTE slot (0 = silent). A velocity keeps its fraction, so a chord keeps its balance
// through a long drag.
struct StepLevels
{
    std::array<double, base::kMidiNotesPerStep> velocity {}, length {};
};

// The step's own values, before a PLUGIN track's VELOCITY OFF.
int storedVelocity(const model::Pattern& p, const model::Track& trk, int track, int step) noexcept
{
    const auto& cell = p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)];
    return trk.type == model::TrackType::Plugin ? std::clamp(static_cast<int>(cell.velocity), 1, 127)
                                                : stepNoteVelocity(p, trk, track, step);
}
double storedLength(const model::Pattern& p, const model::Track& trk, int track, int step) noexcept
{
    const auto* lock = p.lock(step, track, model::LockSlot::MidiLength);
    return lock != nullptr ? lock->value : trk.midi.length;
}

StepLevels levelsOf(const model::Pattern& p, const model::Track& trk, int track, int step) noexcept
{
    std::array<StepNote, base::kMidiNotesPerStep> notes {};
    const int n = stepNotes(p, trk.midi, trk.type, track, step, notes);
    const double loudest = storedVelocity(p, trk, track, step), longest = storedLength(p, trk, track, step);
    StepLevels levels;
    for (int k = 0; k < n; ++k)
    {
        const auto slot = static_cast<std::size_t>(notes[static_cast<std::size_t>(k)].slot);
        const auto* share = p.lock(step, track, model::kNoteVelSlots[slot]);
        const auto* own = p.lock(step, track, model::kNoteLenSlots[slot]);
        levels.velocity[slot] = share != nullptr ? loudest * std::min(share->value, 1.0) : loudest;
        levels.length[slot] = own != nullptr ? std::min(own->value, longest) : longest;
    }
    return levels;
}

// The step's VELOCITY and LENGTH become its loudest and its longest note's; the other notes hold their own.
void storeLevels(model::Pattern& p, const model::Track& trk, int track, int step, const StepLevels& levels)
{
    const double loudest = std::ranges::max(levels.velocity), longest = std::ranges::max(levels.length);
    if (loudest <= 0.0 || longest <= 0.0)
        return; // nothing sounds
    const auto lock = [&](model::LockSlot slot, double value)
    { p.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, value}); };
    const int velocity = std::clamp(static_cast<int>(std::lround(loudest)), 1, 127);
    if (velocity != storedVelocity(p, trk, track, step))
    {
        p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].velocity =
            static_cast<std::uint8_t>(velocity);
        if (trk.type != model::TrackType::Plugin)
            lock(model::LockSlot::MidiVelocity, velocity);
    }
    if (longest != storedLength(p, trk, track, step))
        lock(model::LockSlot::MidiLength, longest);
    for (std::size_t i = 0; i < model::kNoteSlots.size(); ++i)
    {
        clearOwnValues(p, step, track, i);
        const double share = levels.velocity[i] / velocity;
        if (share > 0.0 && share < 1.0 - 1e-9)
            lock(model::kNoteVelSlots[i], share);
        if (levels.length[i] > 0.0 && levels.length[i] < longest)
            lock(model::kNoteLenSlots[i], levels.length[i]);
    }
}

// One undo step for one note's knob turn or drag. change(levels) sets what it plays; the others stay as they sound.
template <typename Change>
bool editLevels(edit::CommandBus& bus, TrackPattern at, int step, int slot, std::uint64_t kind, Change change)
{
    if (step < 0 || step >= base::kStepsPerPattern || slot >= static_cast<int>(base::kMidiNotesPerStep))
        return false;
    const int t = at.track & (base::kTracks - 1);
    const auto& trk = bus.project().scenes[static_cast<std::size_t>(at.scene & (base::kScenes - 1))]
                          .tracks[static_cast<std::size_t>(t)];
    const auto& now = patternOf(bus.project(), at);
    auto levels = levelsOf(now, trk, t, step);
    if (slot >= 0 && levels.velocity[static_cast<std::size_t>(slot)] <= 0.0)
        return false; // no note sounds there
    change(levels);
    model::Pattern next = now;
    storeLevels(next, trk, t, step, levels);
    if (next == now)
        return false;
    commit(bus, at, std::move(next), "ROLL", edit::Coalesce::Yes,
           kind << 24 | static_cast<std::uint64_t>(step) << 16 | static_cast<std::uint64_t>(slot + 1) << 8 |
               static_cast<std::uint64_t>(t));
    return true;
}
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
    for (auto& note : p.midiNotes)
        if (note.track == track && inRange(note.step(p.length), r))
        {
            const int from = note.step(p.length);
            const int to = r.first + (from - r.first + d) % r.count;
            note.start = std::max(0, note.start + (to - from) * 120);
            note.original = -1;
        }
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
    std::erase_if(p.midiNotes, [&](const auto& n) { return n.track == track && steps[n.step(p.length)]; });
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

int snapNoteOffsets(model::Pattern& p, int track, base::StepMask steps, int grid, int swingPercent)
{
    constexpr int kPerStep = model::musictime::kOffsetsPerStep, kMax = model::musictime::kMaxOffset;
    grid = std::clamp(grid, 1, kPerStep);
    const int swing = static_cast<int>(std::lround(std::clamp(swingPercent, -50, 50) * grid / 200.0));
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    // Where step 0 lies and how far apart the steps are, in 1/48 of a 1/16, from the start of the track's loop.
    const auto loop = model::trackloop::effectiveLoop(p.length, p.loops.start[t], p.loops.length[t]);
    const int spacing = static_cast<int>(
        std::lround(model::trackloop::quartersPerStep(p.loops.rate[t]) / model::musictime::kQuartersPerStep * kPerStep));
    const auto lineAt = [&](int k) { return k * grid + ((k & 1) != 0 ? swing : 0); };
    int n = 0;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
    {
        auto& c = p.cells[t][static_cast<std::size_t>(s)];
        if (! steps[static_cast<std::size_t>(s)] || c.empty())
            continue;
        const auto* lock = p.lock(s, static_cast<int>(t), model::LockSlot::Offset);
        const int before =
            std::clamp(lock != nullptr ? static_cast<int>(std::lround(lock->value)) : int {c.offset}, -kMax, kMax);
        const int step = (s - loop.start) * spacing;
        // The nearest line, the later one of two as near. A step reaches less than a 1/16 either way: a line just
        // outside gives way to the one before it.
        const int from = step + before + grid / 2;
        const int k = from >= 0 ? from / grid : -((grid - 1 - from) / grid);
        int after = lineAt(k) - step;
        if (after > kMax)
            after = lineAt(k - 1) - step;
        else if (after < -kMax)
            after = lineAt(k + 1) - step;
        if (after == before)
            continue;
        if (lock != nullptr)
            p.clearLock(s, static_cast<int>(t), model::LockSlot::Offset);
        c.offset = static_cast<std::int8_t>(after);
        ++n;
    }
    return n;
}

namespace
{
// GROOVE and DRIFT: give step `s` the timing its note plays at, the engine's OFF SET (the step's lock, else its own
// timing, else the track's) plus `by` (1/48 of a 1/16, rounded), within ±47. A lock keeps the result; so does a zero
// that must stand in for a track OFF SET. True when the step changed.
bool bakeTiming(model::Pattern& p, int s, int track, int trackOffset, double by)
{
    constexpr int kMaxOffset = model::musictime::kMaxOffset;
    auto& c = p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(s)];
    const auto* lock = p.lock(s, track, model::LockSlot::Offset);
    const int own = lock != nullptr ? static_cast<int>(std::lround(lock->value))
                    : c.offset != 0 ? c.offset
                                    : trackOffset;
    const int at = std::clamp(own + static_cast<int>(std::lround(by)), -kMaxOffset, kMaxOffset);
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

// The strokes written in a pattern, as the engine folds them (PatternBuilder), and the role of each track that has
// some.
static engine::seq::KitSteps writtenSteps(const model::Project& project, const model::Scene& scene,
                                          const model::Pattern& pat, int maxSteps,
                                          std::array<engine::seq::GenSpec, base::kTracks>& tracks)
{
    namespace tl = model::trackloop;
    engine::seq::KitSteps steps;
    const int length = model::playedSteps(pat.length, maxSteps);
    for (std::size_t i = 0; i < tracks.size(); ++i)
    {
        const auto grid =
            tl::gridOf(length, pat.loops.start[i], pat.loops.length[i], pat.loops.rate[i], pat.loops.reset);
        const int lane = static_cast<int>(i);
        steps.fold(lane, grid.length, grid.step == model::musictime::kQuartersPerStep,
                   [&](int phase)
                   {
                       const int s = grid.stepOf(phase);
                       const auto& cell = pat.cells[i][static_cast<std::size_t>(s)];
                       if (cell.empty() || cell.trig == model::Trig::Param)
                           return false;
                       const auto* velocity = pat.lock(s, lane, model::LockSlot::Velocity);
                       return velocity == nullptr || velocity->value != 0 || cell.trig == model::Trig::Half;
                   });
        if (pat.generatorFrozen(i))
            steps.printed = static_cast<std::uint16_t>(steps.printed | 1u << i);
        if (steps.any[i] && ! tracks[i].role)
            tracks[i].sampleRole = model::kit::detect(project, scene.tracks[i]);
    }
    return steps;
}

GenerateContext::GenerateContext(const model::Project& p, TrackPattern where, double bpm, int maxSteps,
                                 bool inspectSteps)
    : project(p), at(where)
{
    const auto& scene = project.scenes[static_cast<std::size_t>(at.scene)];
    const auto& pat = scene.patterns[static_cast<std::size_t>(at.pattern)];
    bool mine = false;
    for (std::size_t i = 0; i < tracks.size(); ++i)
    {
        const auto& tr = scene.tracks[i];
        auto& g = tracks[i];
        if (tr.solo || pat.trackSolos[i])
            solo |= 1u << i;
        g = engine::seq::specFrom(tr.seq.gen, bpm);
        if (g.role == model::kit::Auto)
            g.role = model::kit::detect(project, tr);
        if (tr.isFrozen())
            g.enabled = false;
        // GROOVE leans an unlinked voice by what its sample is, as the engine does.
        if (i == static_cast<std::size_t>(at.track) && g.feel && ! g.role)
            g.sampleRole = model::kit::detect(project, tr);
        linked += g.enabled && g.linked();
        responding = responding || (g.enabled && g.reacts());
        mine = mine || (g.enabled && g.mine && ! pat.generatorFrozen(i));
    }
    if (mine)
        steps = writtenSteps(project, scene, pat, maxSteps, tracks);
    engine::seq::arrangeKit(tracks, steps);
    const auto& selectedTrack = selected();
    if (! inspectSteps || (! selectedTrack.roll && ! selectedTrack.reacts()))
        return;
    for (std::size_t i = 0; i < tracks.size(); ++i)
    {
        auto& g = tracks[i];
        if (i != static_cast<std::size_t>(at.track) && ! g.enabled &&
            std::none_of(pat.cells[i].begin(), pat.cells[i].end(), [](const auto& cell) { return ! cell.empty(); }))
            continue;
        candidates |= 1u << i;
        // GROOVE gives each role its own rolls, so who takes one depends on what the others are.
        if ((responding || selectedTrack.reacts() || g.feel) && ! g.role)
            g.sampleRole = model::kit::detect(project, scene.tracks[i]);
    }
}

engine::seq::RollContext GenerateContext::rolls(const engine::seq::GenPosition& pos, engine::seq::GenClock clock,
                                                int length, int phase, bool oddStart) const noexcept
{
    namespace tl = model::trackloop;
    using model::LockSlot;
    const auto& scene = project.scenes[static_cast<std::size_t>(at.scene)];
    const auto& pat = scene.patterns[static_cast<std::size_t>(at.pattern)];
    const auto& loops = pat.loops;
    const auto t = static_cast<std::size_t>(at.track);
    const auto grid = [&](std::size_t i) {
        return tl::gridOf(length, loops.start[i], loops.length[i], loops.rate[i], loops.reset);
    };
    const auto main = grid(t);
    const auto run = engine::seq::GenClock::at(pos.runStart);
    const bool liveKit = responding || selected().reacts();
    const auto pass = engine::seq::GenClock::at(pos.patternStart - pos.runStart).tick;
    const auto origin = engine::seq::GenClock::at(pos.phaseOrigin - pos.runStart).tick;
    engine::seq::RollRow row;
    engine::seq::KitWindow window;
    if (! tl::ownGrid(length, {main.start, main.length}, loops.rate[t]))
        window.mainPhase = phase;
    for (unsigned bits = candidates; bits; bits &= bits - 1)
    {
        const auto i = static_cast<std::size_t>(std::countr_zero(bits));
        const auto& tr = scene.tracks[i];
        if ((solo && !(solo & (1u << i))) || pat.trackMutes[i] ||
            (tr.mute && tr.muteMode == model::MuteMode::Steps))
            continue;
        const auto other = grid(i);
        auto peer = tracks[i];
        if (i == t)
            peer.enabled = true; // GEN OFF previews the selected track
        else if (pat.generatorFrozen(i))
            peer.enabled = false;
        const bool own = tl::ownGrid(length, {other.start, other.length}, loops.rate[i]);
        const int lane = static_cast<int>(i);
        const auto read = [&](int s, engine::seq::GenClock point, engine::seq::KitStep& info) {
            const auto& cell = pat.cells[i][static_cast<std::size_t>(s)];
            info.param = cell.trig == model::Trig::Param;
            info.stored = ! cell.empty() && ! info.param;
            if (! info.stored && ! peer.enabled)
                return false;
            const auto lock = [&](LockSlot slot) { return pat.lock(s, lane, slot); };
            info.manual = cell.retrig != 0 || lock(LockSlot::RetriggerCount) != nullptr;
            const auto* mute = lock(LockSlot::Mute);
            if (mute ? mute->value >= 0.5 : tr.mute)
                return false;
            if (const auto* vel = lock(LockSlot::Velocity); vel && vel->value == 0 && cell.trig != model::Trig::Half)
                return false;
            const auto* cond = lock(LockSlot::Condition);
            const int rule = cond ? model::condition::fromLock(cond->value) : tr.seq.condition;
            if (! model::condition::plays(rule, pos.passAt(point, length, loops.conditionLength[i])))
                return false;
            const auto* probability = lock(LockSlot::Probability);
            const int chance = probability ? static_cast<int>(std::lround(probability->value)) : tr.seq.probability;
            const auto tick = run.tick + point.tick;
            return engine::seq::Sequencer::chanceWins(pos.seed, pos.starts,
                own ? tick : engine::seq::GenClock{tick}.sixteenth(), lane, chance);
        };
        if (liveKit)
            window.observe(lane, peer, other, own, clock,
                           ! own || loops.reset == model::PhaseReset::Pattern ? pass : origin,
                           pos.seed, pos.starts, read, &half_[i]);
        else if (other.length == main.length && other.step == main.step)
            row.observe(lane, peer, phase, main.length, clock, pos.seed, pos.starts,
                [&](int delta, bool& stored, bool& manual) {
                    engine::seq::KitStep info;
                    const bool plays = read(other.stepOf(phase + delta), clock.advance(delta), info);
                    stored = info.stored;
                    manual = info.manual;
                    return plays;
                }, &half_[i]);
    }
    if (liveKit)
        row = window.finish(tracks);
    const bool late = main.swings && (((phase & 1) != 0) != oddStart);
    return row.forTrack(at.track, late ? std::clamp(project.settings.swing, 0, model::musictime::kMaxSwing) : 0);
}

int writeGenerative(edit::CommandBus& bus, TrackPattern at, const engine::seq::GenPosition& pos, int maxSteps,
                    double liveBpm)
{
    const int scene = at.scene & (base::kScenes - 1);
    const auto track = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    const auto& settings = bus.project().scenes[static_cast<std::size_t>(scene)].tracks[track].seq.gen;
    if (! settings.enabled)
        return 0;
    // CLOCK FREE must use the same tempo as the preview, including a scene tempo or external clock.
    const GenerateContext context(bus.project(), at, liveBpm > 0.0 ? liveBpm : bus.project().settings.tempo, maxSteps);
    const auto& spec = context.selected();
    const auto& now = patternOf(bus.project(), at);
    const int length = model::playedSteps(now.length, maxSteps);
    const auto loop = model::trackloop::effectiveLoop(length, now.loops.start[track], now.loops.length[track]);
    bool oddStart = false;
    const auto cycle = pos.cycle(length, loop, now.loops.rate[track], now.loops.reset, &oddStart);
    const int trackOffset = bus.project().scenes[static_cast<std::size_t>(scene)].tracks[track].seq.offset;
    // DRIFT counts in the track's own step. A step's OFF SET counts 1/48 of a 1/16.
    const double stepScale =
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
        const auto parts = (spec.roll || spec.reacts())
                               ? context.rolls(pos, cycle.advance(phase), length, phase, oddStart)
                               : engine::seq::RollContext{};
        const auto d = engine::seq::decide(spec, stored, phase, loop.length, cycle.advance(phase), pos.seed, pos.starts,
                                           &half, parts);
        // Print GROOVE, WOGGLE's groove and DRIFT together, to the nearest 1/48 the step can hold.
        const double moved = static_cast<double>(d.drift) / engine::seq::kGenDriftPerOffset * stepScale;
        if (! d.play)
        {
            if (c.empty())
                continue;
            c = {};
            clear.set(static_cast<std::size_t>(s));
            ++changed;
        }
        else if (d.bare || (d.hit && ! d.kept && spec.route != 1 && c.trig == model::Trig::Param))
        {
            // The cell's own hit, on an empty step or (PLAY, ADD) a PARAM step: a FULL trigger at the chaos's
            // velocity. Print the generated count and speed together. Manual repeats and locks win.
            c.trig = model::Trig::Full;
            c.velocity = static_cast<std::uint8_t>(std::clamp(d.velocity, 1, 127));
            if (d.burst >= 2 && c.retrig == 0 &&
                next.lock(s, static_cast<int>(track), model::LockSlot::RetriggerCount) == nullptr)
            {
                next.setLock(model::StepLock {static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(track),
                                              model::LockSlot::RetriggerCount, static_cast<double>(d.burst),
                                              model::LockChange::Revert});
                if (d.rollSpeed >= 0 && next.lock(s, static_cast<int>(track), model::LockSlot::RetriggerSpeed) == nullptr)
                    next.setLock(model::StepLock {static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(track),
                                                  model::LockSlot::RetriggerSpeed, static_cast<double>(d.rollSpeed),
                                                  model::LockChange::Revert, d.rollShape});
            }
            ++changed;
            bakeTiming(next, s, static_cast<int>(track), trackOffset, moved);
        }
        else if (moved != 0.0 && bakeTiming(next, s, static_cast<int>(track), trackOffset, moved))
            ++changed;
    }
    if (clear.any())
        std::erase_if(next.locks, [&](const model::StepLock& l) {
            return l.track == track && l.step < base::kStepsPerPattern && clear[l.step];
        });
    if (next == now)
        return 0;
    // The written steps now hold the timing. Clear the printed depths in the same undo step so they cannot
    // move the notes again. PATCH still needs its WOGGLE depth to generate its rhythm. GROOVE stays: it plays the
    // figure that was written, and leaves the time and level of written steps alone.
    const bool drifts = settings.drift != 0;
    const bool groove = engine::seq::grooves(spec);
    const bool group = (drifts || groove) && ! bus.inGroup();
    if (group)
        bus.beginGroup("GENERATE TO STEPS");
    commit(bus, at, std::move(next), "GENERATE TO STEPS", edit::Coalesce::No);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {static_cast<int>(track)});
    if (drifts)
        bus.execute(std::make_unique<edit::SetParam>(params::ParamId::SeqGenDrift, scope, 0.0, edit::Coalesce::No));
    if (groove)
        bus.execute(std::make_unique<edit::SetParam>(params::ParamId::SeqGenWoggle, scope, 0.0, edit::Coalesce::No));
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

bool editRollTiming(edit::CommandBus& bus, TrackPattern at, RollTiming& timing, int span,
                    base::StepMask steps, int gridTicks, int swingPercent, int& skipped)
{
    auto next = patternOf(bus.project(), at);
    if (!timing.edit(next, at.track, span, steps, gridTicks, swingPercent, skipped))
        return false;
    commit(bus, at, std::move(next), gridTicks ? "QUANTIZE" : "ORIGINAL", edit::Coalesce::No);
    return true;
}

int quantizeNoteStarts(edit::CommandBus& bus, TrackPattern at, base::StepMask steps, int grid, int swingPercent)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const int n = snapNoteOffsets(next, at.track, steps, grid, swingPercent);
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

int setStepSlice(edit::CommandBus& bus, TrackPattern at, base::StepMask steps, int slice)
{
    const auto t = static_cast<std::uint8_t>(at.track & (base::kTracks - 1));
    edit::StepAt where {base::SceneIndex {at.scene & (base::kScenes - 1)},
                        base::PatternIndex {at.pattern & (base::kPatterns - 1)}, base::TrackIndex {t}, 0};
    const auto& scene = bus.project().scenes[static_cast<std::size_t>(where.scene.value())];
    if (slice < 0 || slice >= base::kSlices || scene.tracks[t].type != model::TrackType::Sample)
        return 0;
    const auto& now = patternOf(bus.project(), at);
    auto command = std::make_unique<edit::CommandGroup>("STEP");
    int n = 0;
    for (int step = 0; step < std::min(now.length, base::kStepsPerPattern); ++step)
    {
        if (! steps[static_cast<std::size_t>(step)])
            continue;
        where.step = step;
        auto cell = now.cells[t][static_cast<std::size_t>(step)];
        const auto* old = now.lock(step, t, model::LockSlot::Slice);
        if (cell.empty())
        {
            cell = {};
            old = nullptr;
            for (const auto& l : now.locks) // left on an unlit step by an older pattern
                if (l.step == step && l.track == t && l.slot != model::LockSlot::Slice)
                    command->add(std::make_unique<edit::SetStepLock>(where, l.slot, std::nullopt, edit::Coalesce::No));
        }
        else if (cell.trig == model::Trig::Full && old != nullptr && old->value == slice)
            continue;
        if (cell.trig != model::Trig::Full)
        {
            cell.trig = model::Trig::Full;
            command->add(std::make_unique<edit::SetStepCell>(where, cell, edit::Coalesce::No));
        }
        const edit::SetStepLock::Lock lock {static_cast<double>(slice),
                                            old != nullptr ? old->change : model::LockChange::Revert};
        command->add(std::make_unique<edit::SetStepLock>(where, model::LockSlot::Slice, lock, edit::Coalesce::No));
        ++n;
    }
    return n > 0 && bus.execute(std::move(command)) ? n : 0;
}

int clearLocks(edit::CommandBus& bus, TrackPattern at, int slot, int step)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const auto t = static_cast<unsigned>(at.track & (base::kTracks - 1));
    const auto n = std::erase_if(next.locks, [&](const model::StepLock& l) {
        return l.track == t && ! stepNoteLock(l.slot) && static_cast<int>(l.slot) == slot && (step < 0 || l.step == step);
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
    const auto n = std::erase_if(next.locks, [&](const model::StepLock& l) {
        return l.track == t && ! stepNoteLock(l.slot);
    });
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
        if (l.track == t && l.step < length && ! stepNoteLock(l.slot))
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

bool replaceStepTrigger(edit::CommandBus& bus, TrackPattern at, int step, model::Trig trig)
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return false;
    const auto& now = patternOf(bus.project(), at);
    const auto t = static_cast<std::uint8_t>(at.track & (base::kTracks - 1));
    const edit::StepAt where {base::SceneIndex {at.scene & (base::kScenes - 1)},
                              base::PatternIndex {at.pattern & (base::kPatterns - 1)}, base::TrackIndex {t}, step};
    model::StepCell cell;
    cell.trig = trig;
    if (std::ranges::any_of(now.midiNotes, [&](const auto& note) {
            return note.track == t && note.step(now.length) == step;
        }))
    {
        auto next = now;
        clearSteps(next, t, base::stepBit(step));
        next.cells[t][static_cast<std::size_t>(step)] = cell;
        commit(bus, at, std::move(next), "STEP", edit::Coalesce::No);
        return true;
    }
    auto change = std::make_unique<edit::SetStepCell>(where, cell, edit::Coalesce::No);
    // Older patterns can have timing and locks left on an unlit step. Clear only this cell's locks,
    // on both erase and fresh entry. The usual unlocked tap needs just one small command.
    const model::StepLock first {static_cast<std::uint8_t>(step), t};
    auto it = std::lower_bound(now.locks.begin(), now.locks.end(), first, model::StepLock::before);
    const auto here = [&] { return it != now.locks.end() && it->step == step && it->track == t; };
    if (! here())
        return bus.execute(std::move(change));
    auto group = std::make_unique<edit::CommandGroup>("STEP");
    group->add(std::move(change));
    for (; here(); ++it)
        group->add(std::make_unique<edit::SetStepLock>(where, it->slot, std::nullopt, edit::Coalesce::No));
    return bus.execute(std::move(group));
}

std::optional<int> scalePadSemitones(const model::Track& track, int pad) noexcept
{
    namespace sc = model::scales;
    if (track.type == model::TrackType::Thru || track.isFrozen())
        return std::nullopt;
    if (track.type == model::TrackType::Sample)
        return sc::padSemitones(pad, sc::scaleMask(track.padScale.type), track.padScale.keyShift, track.padScale.windowOffset);
    const auto& scale = track.midiScale;
    int note = 0;
    if (scale.type == sc::kDrumMap)
    {
        note = scale.drumNotes[static_cast<std::size_t>(pad & (base::kPads - 1))];
        if (note >= sc::kDrumOff)
            return std::nullopt;
    }
    else
        note = sc::midiPadNote(pad, sc::scaleMask(scale.type), scale.rootNote, scale.position, scale.degreeOffset);
    return note - track.midi.notes[0];
}

int setStepPitches(edit::CommandBus& bus, TrackPattern at, base::StepMask steps, const PadPitches& pitches,
                   model::Trig entry, base::StepMask overdub)
{
    const auto t = static_cast<std::uint8_t>(at.track & (base::kTracks - 1));
    edit::StepAt where {base::SceneIndex {at.scene & (base::kScenes - 1)},
                        base::PatternIndex {at.pattern & (base::kPatterns - 1)}, base::TrackIndex {t}, 0};
    const auto& project = bus.project();
    const auto& track = project.scenes[static_cast<std::size_t>(where.scene.value())].tracks[t];
    if (pitches.count == 0 || track.type == model::TrackType::Thru || track.isFrozen())
        return 0;
    const auto scope = base::Scope::ofTrack(where.scene, where.track);
    const bool sample = track.type == model::TrackType::Sample;
    std::array<int, base::kPads> played {};
    std::size_t numPlayed = 0;
    for (std::size_t i = 0; ! sample && i < pitches.count; ++i)
        if (const auto key = stepKeyOf(track, pitches.semitones[i], pitches.ownTranspose))
            played[numPlayed++] = *key;
    if (! sample && numPlayed == 0)
        return 0; // no step can hold these notes
    const auto& now = patternOf(project, at);
    auto command = std::make_unique<edit::CommandGroup>("STEP");
    int changed = 0;
    for (int step = 0; step < std::min(now.length, base::kStepsPerPattern); ++step)
    {
        if (! steps[static_cast<std::size_t>(step)])
            continue;
        where.step = step;
        bool edited = false;
        const auto put = [&](std::unique_ptr<edit::Command> c) {
            if (c->isNoOp(project))
                return;
            command->add(std::move(c));
            edited = true;
        };
        NoteLocks locks;
        std::array<StepNote, base::kMidiNotesPerStep> notes {}; // slot: the note's place on the step now, −1 = a pad's
        std::size_t n = 0;
        if (sample)
            locks.locks[locks.count++] = {model::LockSlot::Pitch,
                                          stepPitchOf(project, scope, pitches.semitones[pitches.count - 1])};
        else
        {
            if (overdub[static_cast<std::size_t>(step)] && plugins::isFoundry(track))
                n = static_cast<std::size_t>(keptNotes(now, track, t, step, notes));
            for (std::size_t i = 0; i < numPlayed; ++i)
            {
                if (track.usesAs1())
                    n = 0; // the latest key is the one it plays
                const auto kept = std::span(notes).first(n);
                if (n < notes.size() && std::ranges::find(kept, played[i], &StepNote::pitch) == kept.end())
                    notes[n++] = {played[i], -1};
            }
            for (std::size_t i = 1; i < n; ++i) // lowest first, as the step's NOTE … NOTE8
                for (std::size_t k = i; k > 0 && notes[k].pitch < notes[k - 1].pitch; --k)
                    std::swap(notes[k], notes[k - 1]);
            std::array<int, base::kMidiNotesPerStep> keys {};
            std::ranges::transform(notes, keys.begin(), &StepNote::pitch);
            locks = stepNoteLocks(track, {keys.data(), n}, true);
        }
        auto cell = now.cells[t][static_cast<std::size_t>(step)];
        const bool fresh = cell.empty();
        if (fresh)
        {
            cell = {};
            for (const auto& l : now.locks) // left on an unlit step by an older pattern
                if (l.step == step && l.track == t &&
                    std::ranges::find(locks, l.slot, &NoteLock::slot) == locks.end())
                    put(std::make_unique<edit::SetStepLock>(where, l.slot, std::nullopt, edit::Coalesce::No));
        }
        if (fresh || cell.trig == model::Trig::Param)
            cell.trig = entry == model::Trig::Half ? model::Trig::Half : model::Trig::Full;
        if (cell != now.cells[t][static_cast<std::size_t>(step)])
            put(std::make_unique<edit::SetStepCell>(where, cell, edit::Coalesce::No));
        for (const auto& l : locks)
        {
            std::optional<edit::SetStepLock::Lock> lock;
            if (l.value)
            {
                const auto* old = fresh ? nullptr : now.lock(step, t, l.slot);
                lock = edit::SetStepLock::Lock {*l.value, old != nullptr ? old->change : model::LockChange::Revert};
            }
            put(std::make_unique<edit::SetStepLock>(where, l.slot, lock, edit::Coalesce::No));
        }
        if (track.type == model::TrackType::Plugin) // it adds to the notes: the pads' would sound elsewhere
            put(std::make_unique<edit::SetStepLock>(where, model::LockSlot::Pitch, std::nullopt, edit::Coalesce::No));
        // A drum that stays keeps its own velocity and length. The pads' notes play at the step's.
        for (const auto* own : {&model::kNoteVelSlots, &model::kNoteLenSlots})
            for (std::size_t i = 0; ! fresh && ! sample && i < own->size(); ++i)
            {
                std::optional<edit::SetStepLock::Lock> lock;
                if (i < n && notes[i].slot >= 0)
                    if (const auto* old = now.lock(step, t, (*own)[static_cast<std::size_t>(notes[i].slot)]))
                        lock = edit::SetStepLock::Lock {old->value, old->change};
                put(std::make_unique<edit::SetStepLock>(where, (*own)[i], lock, edit::Coalesce::No));
            }
        changed += edited ? 1 : 0;
    }
    return changed > 0 && bus.execute(std::move(command)) ? changed : 0;
}

bool toggleStep(edit::CommandBus& bus, TrackPattern at, int step, model::Trig entry, const PadPitches& pitches)
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return false;
    const auto t = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    const auto& cell = patternOf(bus.project(), at).cells[t][static_cast<std::size_t>(step)];
    if (entry == model::Trig::Off)
        entry = model::Trig::Full;
    const auto trig = cell.empty() ? entry : model::Trig::Off;
    if ((trig == model::Trig::Full || trig == model::Trig::Half) &&
        setStepPitches(bus, at, base::stepBit(step), pitches, trig) > 0)
        return true;
    return replaceStepTrigger(bus, at, step, trig) && trig != model::Trig::Off;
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
    for (auto& note : next.midiNotes)
        if (note.track == at.track && note.step(now.length) == from)
        {
            note.start = std::clamp(note.start + (to - from) * 120, 0, model::MidiNote::limit - 1);
            note.original = -1;
        }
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
        // The new note starts from the track's chord and velocity: a leftover NOTE2–8 lock would add keys the tap
        // never placed, an own velocity or length would be another note's, and a MidiVelocity lock of 0 would keep the
        // step silent.
        for (const auto slot : kChordLocks)
            next.clearLock(step, static_cast<int>(t), slot);
        for (std::size_t i = 0; i < model::kNoteSlots.size(); ++i)
            clearOwnValues(next, step, static_cast<int>(t), i);
        next.clearLock(step, static_cast<int>(t), model::LockSlot::Strum);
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
        clearOwnValues(next, step, static_cast<int>(t), static_cast<std::size_t>(slot)); // it starts as the step
    }
    commit(bus, at, std::move(next), "ROLL", edit::Coalesce::No);
    return true;
}

bool addRollEvent(edit::CommandBus& bus, TrackPattern at, int step, int pitch, model::Trig entry)
{
    const auto& track = bus.project().scenes[static_cast<std::size_t>(at.scene)].tracks[static_cast<std::size_t>(at.track)];
    if (track.type != model::TrackType::Midi)
        return addStepNote(bus, at, step, pitch, entry);
    auto next = patternOf(bus.project(), at);
    if (step < 0 || step >= next.length || pitch < 0 || pitch > 127)
        return false;
    const auto same = [&](const auto& n) { return n.track == at.track && n.step(next.length) == step; };
    const int len = std::clamp(stepNoteLengthTicks(next, track.midi, at.track, step), 1, model::MidiNote::limit);
    const int played = stepNoteVelocity(next, track, at.track, step);
    const int vel = played > 0 ? played : track.midi.velocity > 0 ? track.midi.velocity : 100;
    promoteChord(next, track, at.track, step);
    if (std::ranges::any_of(next.midiNotes, [&](const auto& n) { return same(n) && n.pitch == pitch; }))
        return false;
    next.midiNotes.push_back({at.track, pitch, vel, step * 120, len});
    next.projectNotes(at.track, step);
    commit(bus, at, std::move(next), "ROLL", edit::Coalesce::No);
    return true;
}

bool editNoteEvent(edit::CommandBus& bus, TrackPattern at, int slot, int field, int value)
{
    auto next = patternOf(bus.project(), at);
    const auto index = static_cast<std::size_t>(slot - base::kMidiNotesPerStep);
    if (index >= next.midiNotes.size() || next.midiNotes[index].track != at.track)
        return false;
    auto& note = next.midiNotes[index];
    const int oldStep = note.step(next.length);
    if (field == 0)
        note.pitch = std::clamp(value, 0, 127);
    else if (field == 1)
        note.length = std::clamp(value, 1, model::MidiNote::limit);
    else if (field == 2)
    {
        note.start = std::clamp(value, 0, next.length * 120 - 1);
        note.original = -1;
        next.projectNotes(at.track, note.step(next.length));
    }
    else if (field == 4)
        note.velocity = std::clamp(value, 1, 127);
    else if (field == 3)
        next.midiNotes.erase(next.midiNotes.begin() + static_cast<std::ptrdiff_t>(index));
    else
        return false;
    next.projectNotes(at.track, oldStep);
    commit(bus, at, std::move(next), "ROLL", edit::Coalesce::No);
    return true;
}

bool removeStepNote(edit::CommandBus& bus, TrackPattern at, int step, int slot)
{
    if (slot >= base::kMidiNotesPerStep)
        return editNoteEvent(bus, at, slot, 3, 0);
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
    {
        auto levels = levelsOf(now, trk, static_cast<int>(t), step);
        levels.velocity[static_cast<std::size_t>(slot)] = levels.length[static_cast<std::size_t>(slot)] = 0.0;
        next.setLock(model::StepLock {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(t),
                                      kChordLocks[static_cast<std::size_t>(slot - 1)], 0.0,
                                      model::LockChange::Revert});
        storeLevels(next, trk, static_cast<int>(t), step, levels);
    }
    if (next == now)
        return false;
    commit(bus, at, std::move(next), "ROLL", edit::Coalesce::No);
    return true;
}

bool setNoteVelocity(edit::CommandBus& bus, TrackPattern at, int step, int slot, int velocity)
{
    const auto& trk = bus.project().scenes[static_cast<std::size_t>(at.scene & (base::kScenes - 1))]
                          .tracks[static_cast<std::size_t>(at.track & (base::kTracks - 1))];
    if (trk.type == model::TrackType::Plugin && ! trk.ampEnv.velocitySensitive)
        return false; // every note plays at 127
    return editLevels(bus, at, step, slot, 6, [&](StepLevels& levels) {
        const double v = std::clamp(velocity, 1, 127);
        if (slot >= 0)
            levels.velocity[static_cast<std::size_t>(slot)] = v;
        else if (const double loudest = std::ranges::max(levels.velocity); loudest > 0.0)
            for (auto& level : levels.velocity)
                level *= v / loudest;
    });
}

bool setNoteLength(edit::CommandBus& bus, TrackPattern at, int step, int slot, double steps)
{
    if (slot < 0)
        return false;
    return editLevels(bus, at, step, slot, 7, [&](StepLevels& levels) {
        levels.length[static_cast<std::size_t>(slot)] = params::spec(params::ParamId::MidiLength).clamp(steps);
    });
}

void moveNoteLengths(const model::Project& p, const edit::StepAt& at, double length,
                     std::vector<std::unique_ptr<edit::Command>>& edits)
{
    const auto& scene = p.scenes[static_cast<std::size_t>(at.scene.value())];
    const auto& pattern = scene.patterns[static_cast<std::size_t>(at.pattern.value())];
    const int track = at.track.value();
    const double from = storedLength(pattern, scene.tracks[static_cast<std::size_t>(track)], track, at.step);
    for (const auto slot : model::kNoteLenSlots)
        if (const auto* own = pattern.lock(at.step, track, slot))
        {
            const double moved =
                params::spec(params::ParamId::MidiLength).clamp(std::min(own->value, from) + length - from);
            // An edit for each of them, also one that changes nothing: the ticks of one turn then join into one step.
            edits.push_back(std::make_unique<edit::SetStepLock>(
                at, slot, moved < length ? std::optional {edit::SetStepLock::Lock {moved}} : std::nullopt));
        }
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

namespace
{
const model::GenerativeSettings& generatorOf(const model::Project& project, base::Scope track) noexcept
{
    return project.scenes[static_cast<std::size_t>(track.scene.value())]
        .tracks[static_cast<std::size_t>(track.track.value())]
        .seq.gen;
}
} // namespace

std::vector<GenerateEdit> firstGenerateEdits(const model::Project& project, base::Scope track)
{
    if (generatorOf(project, track) != model::GenerativeSettings{})
        return {};
    using Id = params::ParamId;
    for (const auto& other : project.scenes[static_cast<std::size_t>(track.scene.value())].tracks)
        if (const auto& g = other.seq.gen; g.enabled && g.feel > 0 && g.style != model::kGenStyleOriginal)
            return {{track, Id::SeqGenFeel, g.feel},         {track, Id::SeqGenStyle, g.style},
                    {track, Id::SeqGenRoll, g.roll},         {track, Id::SeqGenBeat, g.beat},
                    {track, Id::SeqGenNextBeat, g.nextBeat}, {track, Id::SeqGenMorph, g.morph},
                    {track, Id::SeqGenTravel, g.travel},     {track, Id::SeqGenMine, g.mine}};
    return {};
}

// A generator of the kit that is switched off follows its changes, so it comes back to the kit the others play.
static bool inKit(const model::GenerativeSettings& g) noexcept
{
    return g.enabled || g.style != model::kGenStyleOriginal;
}

// The kit's own GROOVE is up on some track already.
static bool kitGrooves(const model::Scene& scene) noexcept
{
    return std::any_of(scene.tracks.begin(), scene.tracks.end(),
                       [](const auto& t) { return t.seq.gen.enabled && t.seq.gen.feel > 0; });
}

// MY PARTS of the kit that grooves: its first track's, which is also what an untouched track takes over.
static bool kitKeepsSteps(const model::Scene& scene) noexcept
{
    const auto first = std::find_if(scene.tracks.begin(), scene.tracks.end(),
                                    [](const auto& t) { return t.seq.gen.enabled && t.seq.gen.feel > 0; });
    return first != scene.tracks.end() && first->seq.gen.mine;
}

// KICK, the backbeat, the cymbals and the hand drums. Anything else is a part of its own.
static int kitSection(const model::Project& project, const model::Track& track, int lane) noexcept
{
    using namespace model::kit;
    const auto wanted = checked(track.seq.gen.kitRole);
    switch (wanted > Auto ? wanted : detect(project, track))
    {
    case Kick:
        return 0;
    case Snare:
    case Clap:
        return 1;
    case Closed:
    case Open:
        return 2;
    case Shaker:
    case Perc:
    case Tom:
        return 3;
    default:
        return 4 + lane;
    }
}
std::string_view kitSectionName(const model::Project& project, const model::Track& track) noexcept
{
    constexpr std::string_view kNames[] = {"KICK", "SNARE + CLAP", "HATS", "PERCUSSION"};
    const int section = kitSection(project, track, 0);
    return section < static_cast<int>(std::size(kNames)) ? kNames[section] : "THIS TRACK";
}

bool isKitBeat(params::ParamId id) noexcept
{
    using Id = params::ParamId;
    return id == Id::SeqGenBeat || id == Id::SeqGenNextBeat || id == Id::SeqGenMorph || id == Id::SeqGenTravel ||
           id == Id::SeqGenMine;
}

KitBeatEdits kitBeatEdits(const model::Project& project, base::Scope track, params::ParamId id, int value, bool part)
{
    using Id = params::ParamId;
    const auto& scene = project.scenes[static_cast<std::size_t>(track.scene.value())];
    const auto section = [&](int lane)
    { return kitSection(project, scene.tracks[static_cast<std::size_t>(lane)], lane); };
    const bool grooves = kitGrooves(scene);
    KitBeatEdits edits;
    edits.first = firstGenerateEdits(project, track);
    const bool fresh = ! edits.first.empty();
    bool changes = false;
    for (int i = 0; i < base::kTracks; ++i)
    {
        const bool selected = i == track.track.value();
        const auto& g = scene.tracks[static_cast<std::size_t>(i)].seq.gen;
        if (! selected && (! inKit(g) || (part && section(i) != section(track.track.value()))))
            continue;
        const auto scope = base::Scope::ofTrack(track.scene, base::TrackIndex{i});
        // A beat is heard through GROOVE. Switching AUTO MORPH off asks for none.
        if (id != Id::SeqGenMine && (id != Id::SeqGenTravel || value != 0) && ! (selected && fresh) &&
            g.style != model::kGenStyleOriginal && g.feel == 0 && (selected || ! grooves))
            edits.first.push_back({scope, Id::SeqGenFeel, model::kGenFeelStart});
        // MORPH by hand takes over from AUTO MORPH, also on a track that has just joined a kit on its way.
        if (id == Id::SeqGenMorph && (g.travel || (selected && fresh)))
            edits.first.push_back({scope, Id::SeqGenTravel, 0});
        edits.kit.push_back({scope, id, value});
        changes = changes || params::get(project, id, scope) != static_cast<double>(value) ||
                  (id == Id::SeqGenMorph && g.travel != 0);
    }
    // A knob at its end stop, or the key that is lit already, brings nothing else along either.
    return changes ? edits : KitBeatEdits{};
}

std::vector<GenerateEdit> kitStyleEdits(const model::Project& project, base::Scope track, int style)
{
    using Id = params::ParamId;
    const auto& scene = project.scenes[static_cast<std::size_t>(track.scene.value())];
    const auto& tracks = scene.tracks;
    const bool grooves = kitGrooves(scene);
    const bool original = style == model::kGenStyleOriginal;
    auto edits = original ? std::vector<GenerateEdit>{} : firstGenerateEdits(project, track);
    const bool fresh = ! edits.empty();
    for (int i = 0; i < base::kTracks; ++i)
    {
        const bool selected = i == track.track.value();
        const auto& g = tracks[static_cast<std::size_t>(i)].seq.gen;
        if (! selected && ! inKit(g))
            continue;
        const bool started = selected && fresh; // its first edits set these already
        const auto scope = base::Scope::ofTrack(track.scene, base::TrackIndex{i});
        if (original)
        {
            // Back to how the track played before it had a kit. A knob somebody has turned since stays where it is.
            if (g.style != style && g.feel == model::kGenFeelStart)
            {
                edits.push_back({scope, Id::SeqGenFeel, 0});
                if (g.mine)
                    edits.push_back({scope, Id::SeqGenMine, 0});
            }
            if (g.style != style && g.roll == model::kGenRollStart)
                edits.push_back({scope, Id::SeqGenRoll, 0});
        }
        else if (! started && g.feel == 0 && (selected || ! grooves))
        {
            edits.push_back({scope, Id::SeqGenFeel, model::kGenFeelStart});
            if (g.roll == 0 && g.burst == 0)
                edits.push_back({scope, Id::SeqGenRoll, model::kGenRollStart});
            // A kit that starts to groove takes the steps already written on its tracks as their parts. A track that
            // joins one does as the kit does.
            if (const bool mine = ! grooves || kitKeepsSteps(scene); g.mine != mine)
                edits.push_back({scope, Id::SeqGenMine, mine});
        }
        if (started || g.style != style)
            edits.push_back({scope, Id::SeqGenStyle, style});
    }
    return edits;
}
} // namespace domain
