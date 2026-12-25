#include "domain/GenerateKitSteps.h"

#include "base/RetriggerRates.h"
#include "domain/StepChord.h"
#include "edit/CommandBus.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/Sequencer.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <vector>

namespace domain
{
namespace drums = engine::seq::drums;
using model::LockSlot;

// As DrumMachine::write() and setPattern() give them to the kit's player.
void GenerateContext::drums(int maxSteps)
{
    namespace tl = model::trackloop;
    const auto t = static_cast<std::size_t>(at.track);
    const auto& scene = project.scenes[static_cast<std::size_t>(at.scene)];
    const auto& pat = scene.patterns[static_cast<std::size_t>(at.pattern)];
    const auto& track = scene.tracks[t];
    const auto others = tracks;
    kit = engine::scene::drumKitOf(track);
    machine = selected();
    auto own = machine;
    own.enabled = true; // GEN OFF previews the kit
    for (int d = 0; d < drums::kDrums; ++d)
    {
        tracks[static_cast<std::size_t>(d)] = drums::voiceOf(own, kit, d);
        tracks[static_cast<std::size_t>(drums::kDrums + d)] = drums::playerOf(d);
    }
    const int length = model::playedSteps(pat.length, maxSteps);
    const auto gridOf = [&](std::size_t i)
    { return tl::gridOf(length, pat.loops.start[i], pat.loops.length[i], pat.loops.rate[i], pat.loops.reset); };
    const auto ownGrid = [&](std::size_t i)
    { return tl::ownGrid(length, {gridOf(i).start, gridOf(i).length}, pat.loops.rate[i]); };
    const bool gated = machine.route == 1, around = machine.playsWritten();
    if (! pat.generatorFrozen(t) && (gated || around))
    {
        constexpr auto kOther = static_cast<std::size_t>(drums::kDrums + model::kit::Perc - model::kit::Kick);
        for (int s = 0; s < length; ++s)
        {
            if (! strikes(pat, at.track, s))
                continue;
            const auto step = static_cast<std::size_t>(s);
            const auto chord = chordOf(pat, track, at.track, s, track.seq.offset);
            if (chord.count == 0)
                continue; // VELOCITY locked to OFF
            for (std::size_t d = 0; gated && d < static_cast<std::size_t>(drums::kDrums); ++d)
                strokes[d].set(step);
            for (int n = 0; around && n < chord.count; ++n)
            {
                const int d = kit.drumOf(chord.notes[static_cast<std::size_t>(n)].pitch);
                strokes[d < 0 ? kOther : static_cast<std::size_t>(kit.plays(d) ? d : drums::kDrums + d)].set(step);
            }
        }
        const auto grid = gridOf(t);
        for (int i = 0; i < base::kTracks; ++i)
            steps.fold(i, grid.length, grid.step == model::musictime::kQuartersPerStep, [&](int k)
                       { return strokes[static_cast<std::size_t>(i)].test(static_cast<std::size_t>(grid.stepOf(k))); });
    }
    auto specs = others;
    const auto written = writtenSteps(project, scene, pat, maxSteps, specs);
    for (std::size_t i = 0; i < others.size(); ++i)
    {
        const auto& g = others[i];
        const auto role = model::kit::checked(specs[i].role > model::kit::Auto ? specs[i].role : specs[i].sampleRole);
        const bool plays = ! g.enabled || pat.generatorFrozen(i) || (g.plays() && g.mine && g.route != 1);
        if (i == t || ! plays || role <= model::kit::Auto || (written.loose >> i & 1u) != 0)
            continue;
        const auto to = static_cast<std::size_t>(drums::kDrums + role - model::kit::Kick);
        steps.any[to] = static_cast<std::uint16_t>(steps.any[to] | written.any[i]);
        steps.every[to] = static_cast<std::uint16_t>(steps.every[to] | written.every[i]);
        for (int s = 0; s < length && ! ownGrid(t) && ! ownGrid(i); ++s)
            if (strikes(pat, static_cast<int>(i), s))
                strokes[to].set(static_cast<std::size_t>(s));
    }
    engine::seq::arrangeKit(tracks, steps);
    responding = false;
    linked = 0;
    for (std::size_t i = 0; i < tracks.size(); ++i)
    {
        linked += tracks[i].enabled;
        responding = responding || (tracks[i].enabled && tracks[i].reacts());
        if (tracks[i].enabled || strokes[i].any())
            candidates |= 1u << i;
    }
    pick(0);
}

bool GenerateContext::written(int step) const noexcept
{
    if (stored(step))
        return true;
    const auto& scene = project.scenes[static_cast<std::size_t>(at.scene)];
    const auto& pat = scene.patterns[static_cast<std::size_t>(at.pattern)];
    if (! kit.on || ! strikes(pat, at.track, step))
        return false;
    const auto& track = scene.tracks[static_cast<std::size_t>(at.track)];
    const auto chord = chordOf(pat, track, at.track, step, track.seq.offset);
    return std::ranges::any_of(std::span(chord.notes).first(static_cast<std::size_t>(chord.count)),
                               [&](const ChordNote& n) { return kit.drumOf(n.pitch) == voice; });
}

GenerateContext::DrumSteps GenerateContext::drumsAt(const engine::seq::GenPosition& pos, engine::seq::GenClock clock,
                                                    int length, int phase, bool oddStart) const noexcept
{
    const auto& loops =
        project.scenes[static_cast<std::size_t>(at.scene)].patterns[static_cast<std::size_t>(at.pattern)].loops;
    const auto t = static_cast<std::size_t>(at.track);
    const auto grid = model::trackloop::gridOf(length, loops.start[t], loops.length[t], loops.rate[t], loops.reset);
    const auto step = static_cast<std::size_t>(grid.stepOf(phase));
    const bool rolling = machine.roll != 0 || responding;
    const auto all = rolling ? row(pos, clock, length, phase) : engine::seq::RollRow{};
    const int late = swing(length, phase, oddStart);
    DrumSteps out{};
    for (int d = 0; kit.on && d < drums::kDrums; ++d)
    {
        const auto i = static_cast<std::size_t>(d);
        if (! kit.plays(d))
            continue;
        const auto& spec = tracks[i];
        const auto parts = spec.roll || spec.reacts() ? all.forTrack(d, late) : engine::seq::RollContext{};
        out[i] = engine::seq::decide(spec, strokes[i].test(step), phase, grid.length, clock, pos.seed, pos.starts,
                                     &drawn_[i], parts);
    }
    return out;
}

bool GenerateContext::writtenPlays(int step, const DrumSteps& now) const noexcept
{
    const auto& scene = project.scenes[static_cast<std::size_t>(at.scene)];
    const auto& pat = scene.patterns[static_cast<std::size_t>(at.pattern)];
    if (! machine.playsWritten() || ! strikes(pat, at.track, step))
        return false;
    const auto& track = scene.tracks[static_cast<std::size_t>(at.track)];
    const auto chord = chordOf(pat, track, at.track, step, track.seq.offset);
    return std::ranges::any_of(std::span(chord.notes).first(static_cast<std::size_t>(chord.count)),
                               [&](const ChordNote& n)
                               {
                                   const int d = kit.drumOf(n.pitch);
                                   return d < 0 || ! kit.plays(d) || now[static_cast<std::size_t>(d)].play;
                               });
}

bool toggleKitStep(edit::CommandBus& bus, TrackPattern at, int step, int drum, model::Trig entry)
{
    if (step < 0 || step >= base::kStepsPerPattern || drum < 0 || drum >= drums::kDrums)
        return false;
    const auto& scene = bus.project().scenes[static_cast<std::size_t>(at.scene)];
    const auto& pat = scene.patterns[static_cast<std::size_t>(at.pattern)];
    const auto& track = scene.tracks[static_cast<std::size_t>(at.track)];
    const auto kit = engine::scene::drumKitOf(track);
    const bool struck = strikes(pat, at.track, step);
    if (! kit.on || (entry == model::Trig::Param && ! struck))
        return toggleStep(bus, at, step, entry);
    if (struck)
    {
        if (track.seq.gen.route == model::GenRoute::Gate)
            return removeStepNote(bus, at, step, kWholeChord);
        const auto chord = chordOf(pat, track, at.track, step, track.seq.offset);
        for (const auto& n : std::span(chord.notes).first(static_cast<std::size_t>(chord.count)))
            if (kit.drumOf(n.pitch) == drum)
                return removeStepNote(bus, at, step, n.slot);
    }
    const int note = kit.written(drum);
    return note >= 0 && addStepNote(bus, at, step, note, entry);
}

namespace
{
constexpr double kPerStep = model::musictime::kMaxOffset + 1; // OFF SET's 1/48 of a 1/16

struct Roll
{
    int count = 0, speed = -1;
    std::uint8_t shape = 0;
    friend bool operator==(const Roll&, const Roll&) = default;
};
struct Step
{
    int index = -1;    // in the pattern; -1 = past its end
    double grid = 0;   // 1/16 notes after the loop's start, SWING included
    bool note = false; // written by the player
    StepChord chord;
    Roll roll;         // of every note alike: RETRIG can play it
    bool room = false; // may take another step's repeat
    int guests = 0;
};
struct Repeat // a stroke its own step can't hold: one more of a roll, or a hit on a step with conditions of its own
{
    std::size_t step;
    int drum;
    std::size_t hit;     // of the drum
    double at, velocity; // 1/16 notes after the loop's start
    bool first = false;  // the hit itself
};
using Locks = std::vector<model::StepLock>;
Locks locksOf(const model::Pattern& p, int track, int step)
{
    Locks out;
    std::ranges::copy_if(p.locks, std::back_inserter(out),
                         [&](const model::StepLock& l) { return l.track == track && l.step == step; });
    std::ranges::sort(out, {}, &model::StepLock::slot);
    return out;
}

// A note of a neighbouring step can start early or late enough to be the repeat, unless that step plays the same drum:
// it holds a pitch once. The next step first, then those before. The step that took it, or null.
Step* place(std::vector<Step>& steps, const Repeat& r, int note, double length)
{
    const auto takes = [&](Step& host)
    {
        const double at = r.at - host.grid;
        if (! host.room || at <= -model::musictime::kMaxOffset / kPerStep || at >= base::kMidiNotesPerStep ||
            ! host.chord.add({note, -1, at, r.velocity, length, {}}))
            return false;
        ++host.guests;
        return true;
    };
    std::size_t after = r.step + 1;
    while (after < steps.size() && steps[after].grid <= r.at)
        ++after;
    if (after < steps.size() && takes(steps[after]))
        return &steps[after];
    for (std::size_t i = after; i-- > 0 && r.at - steps[i].grid < base::kMidiNotesPerStep;)
        if (takes(steps[i]))
            return &steps[i];
    return nullptr;
}
} // namespace

int writeKit(model::Pattern& next, const GenerateContext& context, const engine::seq::GenPosition& pos,
             engine::seq::GenClock cycle, bool oddStart, double stepScale, int maxSteps)
{
    namespace rt = base::retrig;
    const int track = context.at.track;
    const auto t = static_cast<std::size_t>(track);
    const auto& settings = context.project.settings;
    const auto& tr = context.project.scenes[static_cast<std::size_t>(context.at.scene)].tracks[t];
    const model::Pattern now = next;
    const int length = model::playedSteps(now.length, maxSteps);
    const auto loop = model::trackloop::effectiveLoop(length, now.loops.start[t], now.loops.length[t]);
    const auto grid =
        model::trackloop::gridOf(length, now.loops.start[t], now.loops.length[t], now.loops.rate[t], now.loops.reset);
    const double swing = std::clamp(settings.swing, 0, model::musictime::kMaxSwing) /
                         static_cast<double>(model::musictime::kSwingPerStep);
    const bool around = context.machine.playsWritten();
    const auto moved = [stepScale](const engine::seq::GenDecision& d)
    { return static_cast<double>(d.drift) / engine::seq::kGenDriftPerOffset * stepScale / kPerStep; };

    std::vector<Step> steps(static_cast<std::size_t>(std::max(0, loop.length)));
    std::vector<Repeat> repeats;
    std::array<std::vector<double>, drums::kDrums> starts; // of each drum, in order
    for (int phase = 0; phase < loop.length; ++phase)
    {
        const auto i = static_cast<std::size_t>(phase);
        auto& step = steps[i];
        const int s = loop.start + phase;
        step.grid = (phase + (grid.swings && ((phase & 1) != 0) != oddStart ? swing : 0.0)) * stepScale;
        if (s < 0 || s >= length)
            continue;
        step.index = s;
        step.note = strikes(now, track, s);
        const auto clock = cycle.advance(phase);
        const auto written = step.note ? chordOf(now, tr, track, s, tr.seq.offset) : StepChord{};
        auto& chord = step.chord;
        chord = around ? written : StepChord{};
        if (chord.count > 0)
        {
            const auto d = engine::seq::decide(context.machine, true, phase, loop.length, clock, pos.seed, pos.starts);
            for (auto& n : chord.notes)
                n.at += moved(d);
        }
        const auto& cell = now.cells[t][static_cast<std::size_t>(s)];
        // RETRIG, CONDITION, PROBABILITY and MUTE are a whole step's. Those of a step that stays are its notes' alone.
        const bool stays = ! cell.empty() && (! step.note || around);
        const bool bound =
            stays && (cell.retrig != 0 ||
                      std::ranges::any_of(std::array{LockSlot::RetriggerCount, LockSlot::Condition,
                                                     LockSlot::Probability, LockSlot::Mute},
                                          [&](LockSlot slot) { return now.lock(s, track, slot) != nullptr; }));
        step.room = ! bound && (! stays || cell.trig != model::Trig::Param);
        const double start = playedOffset(now, track, s, tr.seq.offset) / kPerStep;
        double loudest = 0;
        for (int n = 0; n < written.count; ++n)
            loudest = std::max(loudest, written.notes[static_cast<std::size_t>(n)].velocity);
        bool alike = chord.count == 0;
        const auto rolled = repeats.size();
        const auto kit = context.drumsAt(pos, clock, length, phase, oddStart);
        for (int drum = 0; drum < drums::kDrums; ++drum)
        {
            const auto k = static_cast<std::size_t>(drum);
            if (! context.kit.plays(drum))
                continue;
            const bool stored = context.strokes[k].test(static_cast<std::size_t>(s));
            const auto& d = kit[k];
            if (around && stored)
            {
                for (int n = chord.count; ! d.play && n-- > 0;)
                    if (const int pitch = chord.notes[static_cast<std::size_t>(n)].pitch;
                        context.kit.drumOf(pitch) == drum)
                        chord.remove(pitch);
                if (d.play)
                    starts[k].push_back(step.grid + start + moved(d));
                continue;
            }
            const int note = context.kit.written(drum);
            if (! d.play || note < 0)
                continue;
            Roll roll;
            if (d.burst >= 2)
                roll = {d.burst, d.rollSpeed, d.rollShape};
            const double velocity = stored ? loudest : std::clamp(d.velocity, 1, 127);
            starts[k].push_back(step.grid + start + moved(d));
            if (bound || chord.count == base::kMidiNotesPerStep)
            {
                repeats.push_back({i, drum, starts[k].size() - 1, starts[k].back(), velocity, true});
                alike = false;
            }
            else
            {
                alike = alike && (chord.count == 0 || roll == step.roll);
                step.roll = roll;
                chord.add({note, -1, start + moved(d), velocity, tr.midi.length, {}});
            }
            const int speed = roll.speed >= 0 ? roll.speed : tr.seq.retriggerSpeed;
            const double pairs = settings.retriggerSwing ? rt::swingForRate(speed, swing) : 0.0;
            const bool shaped = rt::strokes(roll.shape) == roll.count;
            for (int n = 1; n < roll.count; ++n)
            {
                const auto stroke = rt::stroke(shaped ? int{roll.shape} : int{rt::Straight}, n);
                const double at = shaped ? stroke.time / 100.0 : n + rt::swingDelay(n, pairs); // lint-ok: per cent
                repeats.push_back({i, drum, starts[k].size() - 1, starts[k].back() + at / rt::divisor(speed),
                                   std::clamp(velocity * stroke.velocity / 100.0, 1.0, 127.0)}); // lint-ok: per cent
            }
        }
        // RETRIG repeats a whole step: only a roll that has the step to itself can be written as one. On a MIDI track
        // it plays each repeat at the step's VELOCITY, so a roll that swells or fades is better off as notes.
        if (! alike)
            step.roll = {};
        else if (tr.type == model::TrackType::Plugin || step.roll.shape == rt::Straight)
            repeats.resize(rolled);
        step.room = step.room && (step.roll.count < 2 || repeats.size() > rolled);
    }
    // Only now is every step's own chord known: a repeat never takes a hit's place. The drum's next hit ends its roll.
    for (std::size_t i = 0; i < repeats.size();)
    {
        auto& step = steps[repeats[i].step];
        std::vector<Step*> hosts;
        bool all = true;
        for (const auto* const own = &step; i < repeats.size() && &steps[repeats[i].step] == own; ++i)
        {
            const auto& r = repeats[i];
            const auto& hits = starts[static_cast<std::size_t>(r.drum)];
            const double end = r.hit + 1 < hits.size() ? hits[r.hit + 1] : loop.length * stepScale;
            if (r.at >= end - 1.0 / kPerStep)
                continue;
            const int note = context.kit.written(r.drum);
            auto* host = place(steps, r, note, tr.midi.length);
            if (host == nullptr && r.first) // no neighbour has room: under this step's conditions after all
                step.chord.add({note, -1, r.at - step.grid, r.velocity, tr.midi.length, {}});
            all = all && host != nullptr;
            if (host != nullptr)
                hosts.push_back(host);
        }
        if (all || step.roll.count < 2 || step.guests > 0)
        {
            step.roll = {};
            continue;
        }
        for (auto* host : hosts) // some have no place: RETRIG plays them all
        {
            --host->chord.count;
            --host->guests;
        }
        step.room = false;
    }

    int changed = 0;
    for (const auto& step : steps)
    {
        const int s = step.index;
        if (s < 0)
            continue;
        auto& c = next.cells[t][static_cast<std::size_t>(s)];
        if (step.note && (! around || step.chord.count == 0))
        {
            c = {};
            std::erase_if(next.locks, [&](const model::StepLock& l) { return l.track == track && l.step == s; });
        }
        if (step.chord.count > 0)
        {
            if (c.empty() || c.trig == model::Trig::Param)
                c.trig = model::Trig::Full;
            storeChord(next, tr, track, s, step.chord, tr.seq.offset);
            if (step.roll.count >= 2 && c.retrig == 0 && next.lock(s, track, LockSlot::RetriggerCount) == nullptr)
            {
                const auto lock = [&](LockSlot slot, double value, std::uint8_t shape)
                {
                    next.setLock(model::StepLock{static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(track), slot,
                                                 value, model::LockChange::Revert, shape});
                };
                lock(LockSlot::RetriggerCount, step.roll.count, 0);
                if (step.roll.speed >= 0 && next.lock(s, track, LockSlot::RetriggerSpeed) == nullptr)
                    lock(LockSlot::RetriggerSpeed, step.roll.speed, step.roll.shape);
            }
        }
        changed += c != now.cells[t][static_cast<std::size_t>(s)] || locksOf(next, track, s) != locksOf(now, track, s);
    }
    return changed;
}
} // namespace domain
