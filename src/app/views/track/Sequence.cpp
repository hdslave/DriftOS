// SEQUENCE (sequence/Commands.md): view "sequence" (the selected track's cells of the current pattern, the playing
// step, and on note tracks the piano roll's notes) and the commands seq.triggerType, seq.shift, seq.confirmClear,
// seq.quantize, seq.quantizeNotes, seq.randomizeSlices, the roll's seq.rollAdd, seq.rollMove, seq.rollDelete,
// seq.rollVelocity, seq.rollLength, and POLYMETER's seq.loop, seq.rate, seq.reset over domain/StepEdits.
#include "app/views/track/PluginNotes.h"
#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "domain/GenerateContext.h"
#include "domain/NoteSteps.h"
#include "domain/ModelSlots.h"
#include "edit/SetValue.h"
#include "domain/RollTiming.h"
#include <map>
#include <tuple>
#include "domain/Performer.h"
#include "domain/PluginState.h"
#include "domain/SliceEdits.h"
#include "domain/StepEdits.h"
#include "domain/StepLfo.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/notes/TrackSettings.h"
#include "engine/seq/Generative.h"
#include "engine/seq/Sequencer.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/sequence/GenerateView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/GenerateKit.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "model/StepCondition.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace app::track
{
namespace
{
using gui::StepKind;

gui::StepKind kindOf(model::Trig t) noexcept
{
    switch (t)
    {
    case model::Trig::Full:
        return StepKind::Full;
    case model::Trig::Half:
        return StepKind::Half;
    case model::Trig::Param:
        return StepKind::Param;
    case model::Trig::Off:
        break;
    }
    return StepKind::Empty;
}

std::string_view cellName(const engine::seq::GenSpec& spec)
{
    if (spec.kit.now.hits)
        return model::kit::names[spec.role];
    if (const auto* rhythm = model::genRhythm(spec.cell))
        return rhythm->name;
    return spec.cell == model::kGenCellRandom ? "RANDOM" : "EUCLID";
}

int cellHits(const engine::seq::GenSpec& spec, int steps, int delta, engine::seq::GenClock clock)
{
    if (spec.kit.now.hits)
        return std::popcount(engine::seq::kitBar(spec, clock).part);
    if (const auto* rhythm = model::genRhythm(spec.cell))
        return std::popcount(rhythm->hits);
    return std::clamp(spec.hits + delta, 0, steps);
}

struct SequencePart
{
    explicit SequencePart(Shared& s) : sh(s), pluginNotes(s) {}
    Shared& sh;
    std::uint64_t timingGeneration = 0;
    std::map<int, domain::RollTiming> timing;
    bool quantize(const gui::UiCommand& c)
    {
        auto& bus = sh.bus();
        if (timingGeneration != bus.generation())
        {
            timing.clear();
            timingGeneration = bus.generation();
        }
        const auto where = at(c.a);
        const auto& pat = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                              .patterns[static_cast<std::size_t>(where.pattern)];
        const int key = (where.scene * base::kPatterns + where.pattern) * base::kTracks + where.track;
        const int grid = (c.b & 255) | ((c.b >> 16) << 8);
        const int swing = ((c.b >> 8) & 255) - 50;
        const auto mask = c.c < 0 ? playedSteps(pat) : domain::barSteps(c.c >> 16, static_cast<unsigned>(c.c) & 65535u);
        int skipped = 0;
        const bool changed = domain::editRollTiming(bus, where, timing[key], sh.playedSteps(pat.length),
                                                    mask, grid, swing, skipped);
        if (auto* host = sh.ctx.host)
            host->showToast(skipped ? "Occupied steps kept" : grid == 0 ? (changed ? "Original timing" : "No original timing")
                                                                       : (changed ? "Quantized notes" : "No change"));
        return changed;
    }
    PluginNotes pluginNotes;
    edit::Subscription edits; // GENERATE turned on or off, from anywhere
    gui::screens::SequenceView view;
    gui::screens::SequenceControls stepControls;
    gui::screens::GenerateControls genControls;
    gui::screens::GenerateView genView;
    gui::screens::GenerateKitView kitView;
    base::StepMask stepSpeeds; // explicit RETRIGGER SPEED locks
    base::StepMask stepCounts; // explicit counts from stored cells or RETRIGGER CNT locks
    std::vector<gui::RollNote> liveBuf;
    base::StepMask ownSteps;   // a chord's note has a velocity or length of its own
    std::vector<gui::RollNote> noteBuf; // the roll's notes of the selected track (view.notes spans it)
    std::array<gui::RollHold, engine::UiFeed::kMaxHeldNotes> holdBuf {}; // ... and its held ones (view.held)

    int sliceCount(int t, const model::Track& track) const noexcept
    {
        const auto* buffer = sh.buffer(t);
        return track.type == model::TrackType::Sample && buffer != nullptr
                   ? domain::slice::slicePoints(track.slices, buffer->frames).count
                   : 0;
    }

    void fillStepControls(gui::screens::SequenceControls& v, const model::Pattern& pat, const model::Track& track,
                          std::size_t ti) const
    {
        v.projectGeneration = sh.bus().generation();
        v.noteTrack = engine::notes::isNoteTrack(track.type);
        v.drumPadRoot = domain::plugins::isFoundry(track) ? domain::plugins::kFoundryPadRoot : -1;
        v.length = std::clamp(sh.playedSteps(pat.length), base::kMinPatternSteps, base::kStepsPerPattern);
        v.maxBars = sh.maxSteps() / base::kStepsPerBar;
        const auto loop = model::trackloop::effectiveLoop(v.length, pat.loops.start[ti], pat.loops.length[ti]);
        v.loopStart = loop.start;
        v.loopLength = loop.length;
        v.rate = static_cast<int>(pat.loops.rate[ti]);
        v.reset = static_cast<int>(pat.loops.reset);
        v.hasBursts = track.seq.gen.enabled && (track.seq.gen.roll > 0 || track.seq.gen.burst > 0) && ! pat.generatorFrozen(ti);
        const auto& cells = pat.cells[ti];
        for (std::size_t i = 0; i < cells.size(); ++i)
        {
            v.offsets[i] = cells[i].offset;
            v.counts[i] = cells[i].retrig;
        }
    }

    const gui::screens::SequenceControls* sequenceControls()
    {
        const auto& scene = sh.project().scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const auto ti = static_cast<std::size_t>(sh.track());
        fillStepControls(stepControls, pat, scene.tracks[ti], ti);
        return &stepControls;
    }

    const gui::screens::SequenceView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const auto& seq = track.seq;
        int slices = -1;
        fillStepControls(view, pat, track, static_cast<std::size_t>(t));
        view.programmed.reset();
        stepCounts.reset();
        stepSpeeds.reset();
        view.stepOffsets.reset();
        ownSteps.reset();
        view.generative = false;
        view.retriggerSwing = p.settings.retriggerSwing
                                  ? std::clamp(p.settings.swing, 0, model::musictime::kMaxSwing) /
                                        static_cast<double>(model::musictime::kSwingPerStep)
                                  : 0.0;
        const auto& cells = pat.cells[static_cast<std::size_t>(t)];
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            const auto& c = cells[static_cast<std::size_t>(s)];
            auto& v = view.cells[static_cast<std::size_t>(s)];
            v = {};
            v.kind = kindOf(c.trig);
            if (c.trig != model::Trig::Off)
                view.programmed.set(static_cast<std::size_t>(s));
            if (c.retrig != 0)
                stepCounts.set(static_cast<std::size_t>(s));
            if (c.offset != 0)
                view.stepOffsets.set(static_cast<std::size_t>(s));
            v.offset48 = c.offset != 0 ? c.offset : seq.offset;
            v.retrigCount = c.retrig > 0 ? c.retrig : seq.retriggerCount;
            v.retrigSpeed = seq.retriggerSpeed;
        }
        for (const auto& l : pat.locks) // sorted by step: one pass
        {
            if (l.track != t)
                continue;
            auto& v = view.cells[l.step & (base::kStepsPerPattern - 1)];
            v.locked = true;
            if (l.slot == model::LockSlot::Offset)
            {
                v.offset48 = static_cast<int>(std::lround(l.value));
                view.stepOffsets.set(static_cast<std::size_t>(l.step & (base::kStepsPerPattern - 1)));
            }
            else if (l.slot == model::LockSlot::RetriggerCount)
            {
                v.retrigCount = static_cast<int>(std::lround(l.value));
                stepCounts.set(static_cast<std::size_t>(l.step & (base::kStepsPerPattern - 1)));
            }
            else if (l.slot == model::LockSlot::RetriggerSpeed)
            {
                v.retrigSpeed = static_cast<int>(std::lround(l.value));
                v.rollShape = l.rollShape;
                stepSpeeds.set(static_cast<std::size_t>(l.step & (base::kStepsPerPattern - 1)));
            }
            else if (l.slot == model::LockSlot::Slice)
            {
                if (slices < 0)
                    slices = sliceCount(t, track);
                v.slice = domain::sequencedSlice(pat, l, slices);
            }
            else if (model::ownNoteSlot(l.slot))
                ownSteps.set(static_cast<std::size_t>(l.step & (base::kStepsPerPattern - 1)));
        }
        view.sliceCount = std::max(0, slices);
        view.playStep = sh.playStep(view.length, &view.playFraction);
        liveBuf.clear();
        if (sh.ctx.engine != nullptr)
        {
            const auto feed = sh.ctx.engine->feed();
            if (feed.playing && view.noteTrack && feed.scene == static_cast<std::uint8_t>(sh.scene()) &&
                feed.pattern == static_cast<std::uint8_t>(sh.pattern()))
            {
                const int span = std::max(1, view.length) * 120;
                const int cursor = (std::max(0, view.playStep - 1) * 120 +
                                    static_cast<int>(std::lround(view.playFraction * 120.f))) % span;
                for (const auto& press : feed.rollPresses)
                {
                    if (press.id == engine::notes::kNoNote || press.track != t)
                        continue;
                    const int pitch = std::clamp(static_cast<int>(track.midi.notes[0]) + press.semitones - seq.transpose, 0, 127);
                    const int age = static_cast<int>(std::clamp((feed.heardPpq - press.ppq) * 480.0, 0.0, static_cast<double>(span)));
                    const int start = (cursor - age + span) % span;
                    const auto append = [&](int pos, int duration) {
                        liveBuf.push_back({static_cast<std::uint8_t>(pitch), press.velocity, pos, duration, -1, -1});
                    };
                    const int len = std::max(8, age);
                    append(start, std::min(len, span - start));
                    if (start + len > span)
                        append(0, start + len - span);
                }
            }
        }
        view.liveNotes = liveBuf;
        fillFromFeed(pat, track, t);
        view.genFrozen = seq.gen.enabled && pat.generatorFrozen(static_cast<std::size_t>(t));
        if (! view.genFrozen)
            paintGenerative(seq);
        fillRollNotes(pat, track, t);
        return &view;
    }

    // ROLL: the note track's sounding notes (domain/NoteSteps.h), one RollNote per key. Steps past LENGTH play
    // nothing, so the roll spans the pattern's length; GENERATE paints the grid only, the roll shows the stored
    // triggers underneath it.
    void fillRollNotes(const model::Pattern& pat, const model::Track& track, int t)
    {
        noteBuf.clear();
        if (! view.noteTrack)
        {
            view.notes = {};
            return;
        }
        std::array<domain::StepNote, base::kMidiNotesPerStep> sounding {};
        for (int s = 0; s < view.length; ++s)
        {
            const auto before = noteBuf.size();
            if (track.type == model::TrackType::Midi)
                for (std::size_t i = 0; i < pat.midiNotes.size(); ++i)
                {
                    const auto& event = pat.midiNotes[i];
                    if (event.track == t && event.valid() && event.start < view.length * 120 && event.step(view.length) == s)
                        noteBuf.push_back({static_cast<std::uint8_t>(event.pitch), static_cast<std::uint8_t>(event.velocity),
                                           event.start, event.length, s, static_cast<int>(i) + base::kMidiNotesPerStep});
                }
            if (noteBuf.size() != before)
            {
                std::sort(noteBuf.begin() + static_cast<std::ptrdiff_t>(before), noteBuf.end(),
                          [](const auto& a, const auto& b) { return std::tie(a.start, a.note) < std::tie(b.start, b.note); });
                continue;
            }
            const int n = domain::stepNotes(pat, track.midi, track.type, t, s, sounding);
            if (n == 0)
                continue;
            const int off = view.cells[static_cast<std::size_t>(s)].offset48;
            const int start = s * 120 + (off * 120 + (off >= 0 ? 24 : -24)) / 48;
            const int stepVel = domain::stepNoteVelocity(pat, track, t, s);
            const int stepLen = domain::stepNoteLengthTicks(pat, track.midi, t, s);
            const bool own = ownSteps[static_cast<std::size_t>(s)];
            for (int k = 0; k < n; ++k)
            {
                const auto& sn = sounding[static_cast<std::size_t>(k)];
                const int vel = own ? domain::stepNoteVelocity(pat, track, t, s, sn.slot) : stepVel;
                const int len = own ? domain::stepNoteLengthTicks(pat, track.midi, t, s, sn.slot) : stepLen;
                noteBuf.push_back(gui::RollNote {static_cast<std::uint8_t>(sn.pitch), static_cast<std::uint8_t>(vel),
                                                 start, len, s, sn.slot});
            }
        }
        view.notes = noteBuf;
    }

    // The tempo GENERATE's FREE RATE plays at: the engine's, else the project's.
    double tempo() const
    {
        const double stored = sh.project().settings.tempo;
        if (sh.ctx.engine == nullptr)
            return stored;
        const auto bpm = static_cast<double>(sh.ctx.engine->feed().bpm);
        return bpm > 0.0 ? bpm : stored;
    }

    engine::seq::GenPosition position() const
    {
        if (sh.ctx.engine == nullptr)
            return {};
        const auto feed = sh.ctx.engine->feed();
        if (! feed.playing || feed.scene != sh.scene() || feed.pattern != sh.pattern())
            return {.seed = feed.genSeed, .starts = feed.genStarts};
        return {feed.heardPpq,        feed.runStartPpq, feed.phaseOriginPpq,
                feed.patternStartPpq, feed.genSeed,     feed.genStarts, feed.patternPass};
    }

    // The cell as it will sound: PLAY replaces the triggers, GATE opens the stored ones, ADD fills the gaps.
    void paintGenerative(const model::SequencerSettings& seq)
    {
        view.generative = seq.gen.enabled;
        if (! seq.gen.enabled)
            return;
        const domain::GenerateContext context(sh.project(), at(sh.track()), tempo(), sh.maxSteps());
        const auto& spec = context.selected();
        const auto pos = position();
        const int span = view.loopLength;
        const auto rate = model::trackloop::rateOf(view.rate);
        bool oddStart = false;
        const auto cycle = pos.cycle(view.length, {view.loopStart, span}, rate, model::trackloop::resetOf(view.reset),
                                     &oddStart);
        view.genCell = cellName(spec);
        view.genLength = engine::seq::cellSteps(spec, span);
        const auto now = engine::seq::masterStep(pos.heard, pos.runStart);
        const int delta = spec.woggle == 0 ? 0 : engine::seq::woggleAt(spec, view.genLength, now, pos.seed, pos.starts).hitDelta;
        view.genHits = cellHits(spec, view.genLength, delta, cycle);
        view.genPart = spec.part;
        view.genRoute = spec.route;
        view.genWoggle = spec.woggle;
        view.genGroove = spec.groove;
        view.genBurst = spec.roll != 0 ? spec.roll : spec.burst;
        engine::seq::RandomHalf half;
        for (int phase = 0; phase < view.loopLength; ++phase)
        {
            const int s = view.loopStart + phase;
            if (s < 0 || s >= base::kStepsPerPattern)
                continue;
            auto& cell = view.cells[static_cast<std::size_t>(s)];
            const bool stored = view.programmed[static_cast<std::size_t>(s)];
            const auto parts = (spec.roll || spec.reacts())
                                   ? context.rolls(pos, cycle.advance(phase), view.length, phase, oddStart)
                                   : engine::seq::RollContext{};
            const auto d = engine::seq::decide(spec, stored, phase, span, cycle.advance(phase), pos.seed, pos.starts,
                                               &half, parts);
            if (! d.play)
                cell.kind = StepKind::Empty;
            else if (d.bare || (d.hit && ! d.kept && spec.route != 1 && cell.kind == StepKind::Param))
            {
                cell.kind = StepKind::Full;
                if (d.burst >= 2 && ! stepCounts[static_cast<std::size_t>(s)])
                {
                    cell.retrigCount = d.burst;
                    if (d.rollSpeed >= 0 && ! stepSpeeds[static_cast<std::size_t>(s)])
                    {
                        cell.retrigSpeed = d.rollSpeed;
                        cell.rollShape = d.rollShape;
                    }
                }
            }
        }
    }

    engine::seq::GenSpec fillControls(gui::screens::GenerateControls& v, const model::Scene& scene,
                                      const model::Pattern& pat, std::size_t ti,
                                      const domain::GenerateContext& context) const
    {
        v.projectGeneration = sh.bus().generation();
        v.patternLength = std::clamp(sh.playedSteps(pat.length), base::kMinPatternSteps, base::kStepsPerPattern);
        namespace tl = model::trackloop;
        const auto loop = tl::effectiveLoop(v.patternLength, pat.loops.start[ti], pat.loops.length[ti]);
        v.loopStart = loop.start;
        v.loopLength = loop.length;

        const auto& spec = context.selected();
        v.kit = model::kit::checked(scene.tracks[ti].seq.gen.kitRole);
        v.kitCell = spec.kitCell;
        v.fixed = spec.fixed;
        v.activity = spec.activity;
        v.pocket = spec.pocket;
        v.maxCount = spec.maxCount;
        v.response = spec.response;
        v.listen = spec.listen;
        v.relation = spec.relation;
        v.phrase = spec.phrase;
        v.balance = spec.balance;
        v.pins = spec.pins;
        v.rests = spec.rests;
        v.hitDepth = spec.hitDepth;
        v.turnDepth = spec.turnDepth;
        v.velDepth = spec.velDepth;
        v.feel = spec.amount;
        v.phraseReact = spec.phraseReact;
        v.style = spec.style;
        v.beat = spec.beat;
        v.nextBeat = spec.nextBeat;
        v.morph = v.morphNow = spec.morph;
        v.travel = spec.travel;
        v.mine = spec.mine;
        v.keeps = spec.kit.own != 0;
        v.section = domain::kitSectionName(sh.project(), scene.tracks[ti]);
        static_assert(gui::screens::GenerateControls::kBeats == model::kGenBeats &&
                      gui::screens::GenerateControls::kSeeds == model::kGenKitSeeds);
        namespace style = engine::seq::style;
        if (spec.style != style::Original)
        {
            const auto shown = [&](int beat) -> gui::screens::GenerateControls::Beat
            {
                return {style::beatName(spec.style, beat), style::figure(spec.style, beat, model::kit::Kick).still(),
                        style::backbeat(spec.style, beat)};
            };
            for (int i = 0; i < model::kGenBeats; ++i)
                v.beats[static_cast<std::size_t>(i)] = shown(i);
            v.ends = {shown(spec.beat), shown(spec.nextBeat)};
        }
        for (std::size_t i = 0; i < context.tracks.size(); ++i)
        {
            const auto& g = context.tracks[i];
            const bool plays = g.kit.keeps || ! g.enabled || pat.generatorFrozen(i);
            v.partsAround += context.steps.any[i] != 0 && plays && ! (context.steps.loose >> i & 1u);
        }
        v.single = engine::seq::staysSingle(spec);
        v.turns = spec.turns();
        if (sh.ctx.engine)
        {
            const auto& feed = sh.ctx.engine->feed();
            const bool playing = feed.playing && feed.scene == sh.scene() && feed.pattern == sh.pattern();
            v.performancesEnded = feed.genPerformancesEnded;
            v.performance = playing ? feed.genPerformance : 0;
            v.barReady = playing && feed.genBarReady;
            if (playing)
                v.morphNow = engine::seq::morphAt(spec, engine::seq::GenClock::at(feed.heardPpq - feed.runStartPpq));
            v.currentBar =
                playing ? static_cast<int>(engine::seq::masterStep(feed.heardPpq, feed.runStartPpq) / 16 % 4) : 0;
        }
        v.roleName = spec.kit.now.hits ? model::kit::names[spec.role] : std::string_view{};
        v.linked = context.linked;
        const int span = std::max(1, v.loopLength);
        const int effLen = engine::seq::cellSteps(spec, span);
        v.enabled = spec.enabled;
        v.frozen = pat.generatorFrozen(ti);
        v.clip = scene.tracks[ti].isFrozen();
        v.hits = spec.hits;
        v.length = spec.length;
        v.effectiveLength = effLen;
        v.rotate = spec.rotate;
        v.part = spec.part;
        v.woggle = spec.woggle;
        v.groove = spec.groove;
        v.rate = spec.rate;
        v.smooth = spec.smooth;
        v.disturb = spec.disturb;
        v.burst = spec.roll != 0 ? spec.roll : spec.burst;
        v.legacyBurst = spec.burst > 0 && spec.roll == 0;
        v.route = spec.route;
        v.seed = spec.seed;
        v.cell = spec.cell;
        v.cellName = cellName(spec);
        v.toHits = (spec.dest & engine::seq::kGenToHits) != 0;
        v.toRotate = (spec.dest & engine::seq::kGenToRotate) != 0;
        v.toVel = (spec.dest & engine::seq::kGenToVel) != 0;
        v.input = spec.input;
        v.drift = spec.drift;
        v.clock = spec.clock;
        v.freeRate = spec.freeRate;

        v.liveHits = cellHits(spec, effLen, 0, {});
        return spec;
    }

    const gui::screens::GenerateControls* controls()
    {
        const auto& scene = sh.project().scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const domain::GenerateContext context(sh.project(), at(sh.track()), tempo(), sh.maxSteps(), false);
        genControls = {};
        fillControls(genControls, scene, pat, static_cast<std::size_t>(sh.track()), context);
        genControls.ownPattern = pluginNotes.playsItself();
        return &genControls;
    }

    const gui::screens::GenerateKitView* kit()
    {
        const auto& project = sh.project();
        const auto& scene = project.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        kitView = {};
        if (sh.ctx.engine)
        {
            const auto& feed = sh.ctx.engine->feed();
            if (feed.playing && feed.scene == sh.scene() && feed.pattern == sh.pattern() && feed.genBarReady)
            {
                kitView.notes = feed.genPlayed;
                kitView.rolls = feed.genRolls;
                kitView.played = true;
            }
        }
        const domain::GenerateContext context(project, at(sh.track()), tempo(), sh.maxSteps(), false);
        for (std::size_t i = 0; i < context.tracks.size(); ++i)
        {
            const auto& g = context.tracks[i];
            const auto& tr = scene.tracks[i];
            kitView.chance[i] = tr.seq.probability;
            kitView.muted[i] = tr.mute || pat.trackMutes[i] || (context.solo && ! (context.solo & (1u << i)));
            kitView.enabled[i] = g.enabled && ! pat.generatorFrozen(i);
            kitView.keeps[i] = g.kit.own != 0;
            const auto role = g.role ? g.role : model::kit::detect(project, tr);
            kitView.names[i] = role ? model::kit::names[role] : kitView.enabled[i] ? cellName(g) : "STEPS";
            if (kitView.played)
                continue;
            // While stopped show source steps, before probability or live interaction.
            for (int s = 0; s < std::min(16, static_cast<int>(pat.length)); ++s)
            {
                const auto& c = pat.cells[i][static_cast<std::size_t>(s)];
                const bool stored = ! c.empty() && c.trig != model::Trig::Param;
                const bool hit =
                    kitView.enabled[i] ? engine::seq::decide(g, stored, s, pat.length, s, 0, 0).play : stored;
                if (hit)
                    kitView.notes[i] |= static_cast<std::uint16_t>(1u << s);
            }
        }
        return &kitView;
    }

    const gui::screens::GenerateView* fillGenerate()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const auto ti = static_cast<std::size_t>(t);
        genView = {};
        const domain::GenerateContext context(p, at(t), tempo(), sh.maxSteps());
        const auto spec = fillControls(genView, scene, pat, ti, context);
        genView.ownPattern = pluginNotes.playsItself();
        genView.preStepLfo = genView.enabled && domain::stepLfoRoutes(pat, track, ti, genView.patternLength).active();
        namespace tl = model::trackloop;
        if (spec.reacts() && spec.route != 1)
        {
            unsigned peers = context.candidates & ~(1u << ti);
            genView.kitPeers = peers != 0;
            if (context.solo)
                peers &= context.solo;
            // A free-running five-step percussion loop, for example, meets
            // different beats each pass even when all probabilities are 100%.
            const auto cycleTicks = [&](std::size_t i) {
                const auto& loops = pat.loops;
                const auto grid = tl::gridOf(genView.patternLength, loops.start[i], loops.length[i],
                                             loops.rate[i], loops.reset);
                const auto ticks = engine::seq::GenClock::at(grid.step * grid.length).tick;
                if (! tl::ownGrid(genView.patternLength, {grid.start, grid.length}, loops.rate[i]))
                    return ticks;
                const auto reset = engine::seq::GenClock::at(grid.period).tick;
                return reset && reset % ticks ? reset : ticks;
            };
            const auto selectedTicks = cycleTicks(ti);
            unsigned unmutes = 0, variable = 0;
            for (const auto& lock : pat.locks)
            {
                if (lock.track >= base::kTracks || !(peers & (1u << lock.track)))
                    continue;
                if (lock.slot == model::LockSlot::Mute && lock.value < 0.5)
                    unmutes |= 1u << lock.track;
                if (lock.slot == model::LockSlot::Condition ||
                    (lock.slot == model::LockSlot::Probability && lock.value > 0 && lock.value < 100))
                    variable |= 1u << lock.track;
            }
            for (unsigned bits = peers; bits; bits &= bits - 1)
            {
                const auto i = static_cast<std::size_t>(std::countr_zero(bits));
                const auto& other = scene.tracks[i];
                const bool muted = other.mute && (other.muteMode == model::MuteMode::Steps || !(unmutes & (1u << i)));
                if (pat.trackMutes[i] || muted)
                    continue;
                const auto& g = context.tracks[i];
                if (domain::stepLfoRoutes(pat, other, i, genView.patternLength).active())
                    genView.preStepLfo = true;
                genView.kitVaries |= (variable & (1u << i)) || selectedTicks % cycleTicks(i) != 0 ||
                                     (other.seq.probability > 0 && other.seq.probability < 100) ||
                                     other.seq.condition != model::condition::kAlways ||
                                     (g.enabled && ! pat.generatorFrozen(i) &&
                                      (g.turns() || (! g.kit.now.hits && g.cell == model::kGenCellRandom) ||
                                       (! g.groove && g.woggle && g.dest)));
            }
        }
        const tl::Loop loop{genView.loopStart, genView.loopLength};
        const int span = std::max(1, loop.length);
        const int effLen = genView.effectiveLength;
        genView.playStep = sh.playStep(genView.patternLength);
        const bool playing = genView.playStep > 0;
        const auto pos = position();
        const auto now = engine::seq::masterStep(pos.heard, pos.runStart);
        const auto seed = pos.seed, starts = pos.starts;
        const auto rate = pat.loops.rate[ti];
        const auto reset = pat.loops.reset;
        const bool own = tl::ownGrid(genView.patternLength, loop, rate);
        bool oddStart = false;
        const auto cycle = pos.cycle(genView.patternLength, loop, rate, reset, &oddStart);
        if (playing && own)
        {
            const auto grid = tl::gridOf(genView.patternLength, loop.start, loop.length, rate, reset);
            genView.playStep = tl::stepAt(grid, reset, pos.heard, pos.phaseOrigin, pos.patternStart) + 1;
        }

        // Live chaos at current transport clock
        const auto live = engine::seq::woggleAt(spec, effLen, now, seed, starts);
        genView.liveStepped = live.stepped;
        genView.liveWoggled = live.woggled;
        genView.hitDelta = genView.fixedRhythm() ? 0 : live.hitDelta;
        genView.rotDelta = live.rotDelta;
        // DRIFT's voltage now, between steps too: what a step sounding at this moment is timed by.
        const double elapsed = (pos.heard - pos.runStart) / model::musictime::kQuartersPerStep;
        const auto heardAt = engine::seq::GenClock::at(pos.heard - pos.runStart);
        genView.liveDrift = engine::seq::driftAt(spec, heardAt, seed, starts);
        static_assert(gui::screens::GenerateView::kDriftUnits == engine::seq::kGenDriftUnits);
        genView.liveHits = cellHits(spec, effLen, live.hitDelta, cycle);
        genView.liveRotate = static_cast<int>(spec.rotate) + live.rotDelta;
        genView.liveVelocity = live.velocity;
        genView.liveBurst = live.burstRatchet;

        // Clocked Wogglebug scope trace: about 4 clock periods, as 16, 32 or 64 steps (FREE RATE's too)
        const double period = engine::seq::wogglePeriod(spec);
        const int winSteps = period * 4 <= 16.0 ? 16 : period * 4 <= 32.0 ? 32 : 64;
        genView.traceWindowSteps = winSteps;
        const long long winOrigin = playing ? base::floorDivNear(now, static_cast<std::int64_t>(winSteps)) * winSteps : 0;
        genView.tracePlayX =
            playing ? static_cast<float>(std::clamp((elapsed - static_cast<double>(winOrigin)) / winSteps, 0.0, 1.0))
                    : -1.0f;
        // Clock windows of 16, 32 or 64 steps divide the trace exactly. Draw the sample once,
        // repeating its values across the trace but marking the burst and clock edge only once.
        const int width = gui::screens::GenerateView::kTraceSamples / winSteps;
        for (int step = 0; step < winSteps; ++step)
        {
            const auto ch = engine::seq::woggleAt(spec, effLen, winOrigin + step, seed, starts);
            const auto at = static_cast<std::size_t>(step * width);
            std::fill_n(genView.traceStepped.begin() + at, width, static_cast<std::int16_t>(ch.stepped));
            std::fill_n(genView.traceWoggled.begin() + at, width, static_cast<std::int16_t>(ch.woggled));
            genView.traceBurst[at] = static_cast<std::uint8_t>(ch.burstRatchet);
            genView.traceTick[at] = ch.clockEdge ? 1 : 0;
        }
        // DRIFT's voltage across the same window, sampled between the steps as well
        if (spec.drift > 0)
            for (int i = 0; i < gui::screens::GenerateView::kTraceSamples; ++i)
            {
                const double at = static_cast<double>(winOrigin) +
                                  static_cast<double>(i) * winSteps / gui::screens::GenerateView::kTraceSamples;
                genView.traceDrift[static_cast<std::size_t>(i)] =
                    static_cast<std::int16_t>(engine::seq::driftWave(spec, at, seed, starts));
            }

        // Pattern stored triggers
        const auto& cells = pat.cells[ti];
        for (int s = 0; s < base::kStepsPerPattern; ++s)
            if (cells[static_cast<std::size_t>(s)].trig != model::Trig::Off)
                genView.stored.set(static_cast<std::size_t>(s));

        // Preview spec (always evaluate with enabled=true for wheel/scope preview so user sees what turning ON will do)
        auto previewSpec = spec;
        previewSpec.enabled = true;

        // Euclidean ring & 4 Zularic parts (up to 32 steps)
        const int wheelN = std::clamp(effLen, 1, gui::screens::GenerateView::kMaxWheelSteps);
        genView.wheelSteps = wheelN;
        if (genView.playStep > 0)
        {
            const int phase = genView.playStep - 1 - genView.loopStart;
            if (phase >= 0)
                genView.wheelPlayIndex = phase % wheelN;
        }
        // The wheel follows the current repetition, including fresh RANDOM draws and long cells.
        const int phaseNow = std::max(0, genView.playStep - 1 - loop.start);
        const int cellStart = phaseNow - phaseNow % effLen;
        const int wheelStart = cellStart + ((phaseNow - cellStart) / wheelN) * wheelN;
        genView.wheelSteps = std::min(wheelN, effLen - (wheelStart - cellStart));
        auto baseSpec = spec;
        baseSpec.woggle = 0;
        engine::seq::RandomHalf wheelHalf, baseHalf;
        for (int i = 0; i < genView.wheelSteps; ++i)
        {
            const int phase = wheelStart + i;
            const auto clock = cycle.advance(phase);
            // Where each part's hits land once WOGGLE has moved them.
            for (int part = 0; part < 4; ++part)
                if (engine::seq::landAt<true>(spec, part, phase, span, clock, seed, starts, &wheelHalf).hit)
                    genView.partMasks[static_cast<std::size_t>(part)] |= std::uint32_t{1} << i;
            if (engine::seq::cellHit(baseSpec, spec.hits, effLen, spec.rotate, spec.part, phase, clock, seed, starts,
                                     &baseHalf))
                genView.basePartMask |= std::uint32_t {1} << i;
        }

        // STORED and the write marks describe the edit. The lower row applies conditions and base
        // probability. Pad restarts and future locks make the live LFO state unpredictable here.
        const auto run = engine::seq::GenClock::at(pos.runStart);
        engine::seq::RandomHalf outputHalf;
        for (int phase = 0; phase < genView.loopLength; ++phase)
        {
            const int s = genView.loopStart + phase;
            if (s < 0 || s >= base::kStepsPerPattern)
                continue;
            const auto su = static_cast<std::size_t>(s);
            const bool st = genView.stored[su];
            const auto clock = cycle.advance(phase);
            const auto parts = (spec.roll || spec.reacts())
                                   ? context.rolls(pos, clock, genView.patternLength, phase, oddStart)
                                   : engine::seq::RollContext{};
            const auto d = engine::seq::decide(previewSpec, st, phase, span, clock, seed, starts, &outputHalf, parts);
            const bool param = cells[su].trig == model::Trig::Param;
            const bool voiced = d.bare || (d.hit && ! d.kept && spec.route != 1 && param);
            genView.param.set(su, param);
            genView.gated.set(su, st && ! d.play);
            genView.added.set(su, voiced);
            // Keep the edit marks even when the note is gated, conditional or loses its probability roll.
            const int index = phase - wheelStart;
            const bool onWheel = index >= 0 && index < genView.wheelSteps;
            const auto bit = onWheel ? std::uint32_t{1} << index : 0u;
            if (st)
                genView.wheelStored |= bit;
            if (d.kept && ! param) // the player's own hit is one of the part's
            {
                genView.partMasks[spec.part] |= bit;
                genView.basePartMask |= bit;
            }
            if (! genView.frozen && st && ! d.play)
                genView.wheelGated |= bit;
            // WRITE STEPS still previews the edit. OUT follows the printed notes until MIDI FX is re-enabled.
            const bool generated = voiced && ! genView.frozen;
            const bool audible = genView.frozen ? st && ! param : d.play && (! param || voiced);
            if (! audible)
                continue;

            int condition = track.seq.condition;
            int chance = track.seq.probability;
            bool canRoll = generated && ! d.option && cells[su].retrig == 0;
            int repeats = cells[su].retrig != 0       ? cells[su].retrig
                          : generated && d.burst >= 2 ? d.burst
                                                      : track.seq.retriggerCount;
            // Locks for one step and track are contiguous. Find them once, only for a possible note.
            if (! pat.locks.empty())
            {
                const model::StepLock key {static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(t)};
                auto it = std::lower_bound(pat.locks.begin(), pat.locks.end(), key, model::StepLock::before);
                for (; it != pat.locks.end() && it->step == s && it->track == t; ++it)
                {
                    if (it->slot == model::LockSlot::Condition)
                        condition = model::condition::fromLock(it->value);
                    else if (it->slot == model::LockSlot::Probability)
                        chance = static_cast<int>(std::lround(it->value));
                    else if (it->slot == model::LockSlot::RetriggerCount)
                    {
                        repeats = static_cast<int>(std::lround(it->value));
                        canRoll = false;
                    }
                }
            }
            if (condition != model::condition::kAlways || (chance > 0 && chance < 100))
                genView.variesByStep = true;
            if (condition != model::condition::kAlways)
            {
                const auto pass = pos.passAt(clock, genView.patternLength, pat.loops.conditionLength[ti]);
                if (! model::condition::plays(condition, pass))
                    continue;
            }
            const auto grid = own ? run.tick + clock.tick : engine::seq::GenClock{run.tick + clock.tick}.sixteenth();
            if (! engine::seq::Sequencer::chanceWins(seed, starts, grid, t, chance))
                continue;
            if (canRoll && (genView.legacyBurst || effLen == 1 || phase % effLen != 0 || d.burst >= 2))
            {
                genView.canRoll = true;
                if (d.burst >= 2)
                    ++genView.rollCount;
            }
            genView.output.set(su);
            genView.stepVel[su] =
                static_cast<std::uint8_t>(generated ? d.velocity : std::clamp<int>(cells[su].velocity, 1, 127));
            if (! genView.frozen)
                genView.stepTiming[su] = static_cast<std::int16_t>(d.drift);
            if (repeats > 1)
                genView.stepBurst[su] = static_cast<std::uint8_t>(std::min(repeats, 16));
            if (onWheel)
            {
                genView.wheelOut |= bit;
                genView.wheelVel[static_cast<std::size_t>(index)] = genView.stepVel[su];
                genView.wheelBurst[static_cast<std::size_t>(index)] = genView.stepBurst[su];
            }
        }
        return &genView;
    }

    // What only the engine knows while this pattern plays: the notes still held on a note track that records, and where
    // a track with a POLYMETER loop or RATE of its own is in it.
    void fillFromFeed(const model::Pattern& pat, const model::Track& track, int t)
    {
        namespace tl = model::trackloop;
        const auto i = static_cast<std::size_t>(t);
        const tl::Loop loop{view.loopStart, view.loopLength};
        const bool ownGrid = tl::ownGrid(view.length, loop, pat.loops.rate[i]);
        view.held = {};
        if (view.playStep <= 0 || sh.ctx.engine == nullptr || (! ownGrid && ! view.noteTrack))
            return;
        const auto feed = sh.ctx.engine->feed();
        if (view.noteTrack && feed.scene == sh.scene() && feed.pattern == sh.pattern())
        {
            std::size_t n = 0;
            for (std::size_t k = 0; k < feed.numHeldNotes; ++k)
                if (const auto& h = feed.heldNotes[k]; h.track == t)
                {
                    // A step without a NOTE2 lock plays the track's own chord, which its one pad sounded.
                    const bool one = h.pitched && pat.lock(h.step, t, model::LockSlot::Note2) != nullptr;
                    holdBuf[n++] = {h.step, static_cast<int>(std::lround(h.steps * 120.0f)),
                                    one ? domain::recordedPitch(track, h.semitones, h.ownTranspose) : -1};
                }
            view.held = {holdBuf.data(), n};
        }
        if (! ownGrid)
            return;
        const auto g = tl::gridOf(view.length, loop.start, loop.length, pat.loops.rate[i], pat.loops.reset);
        double fraction = 0;
        view.playStep = tl::stepAt(g, pat.loops.reset, feed.heardPpq, feed.phaseOriginPpq, feed.patternStartPpq,
                                   &fraction) + 1;
        view.playFraction = static_cast<float>(fraction);
    }

    domain::TrackPattern at(int track) const noexcept
    {
        return {sh.scene(), sh.pattern(), track & (base::kTracks - 1)};
    }

    bool randomizeSlices(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const auto& track = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                                .tracks[static_cast<std::size_t>(where.track)];
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        const auto steps = domain::barSteps(c.b, mask);
        const int n = domain::randomizeSlices(sh.bus(), where, steps, sliceCount(where.track, track));
        if (n == 0)
            return false;
        char text[48];
        std::snprintf(text, sizeof text, "Randomized %d slice%s", n, n == 1 ? "" : "s");
        sh.toast(text);
        return true;
    }

    base::StepMask playedSteps(const model::Pattern& pat) const
    {
        base::StepMask steps;
        const int n = std::clamp(sh.playedSteps(pat.length), 0, base::kStepsPerPattern);
        for (int s = 0; s < n; ++s)
            steps.set(static_cast<std::size_t>(s));
        return steps;
    }

    bool confirmClear(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        const auto& pat = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                              .patterns[static_cast<std::size_t>(where.pattern)];
        const bool allBars = c.b < 0; // SHIFT + CLEAR: every bar of the track's pattern
        const int bar = std::clamp(c.b, 0, base::kBarsPerPattern - 1);
        const auto steps = allBars ? playedSteps(pat) : domain::barSteps(bar, mask);
        const int n = domain::countTriggers(pat, where.track, steps);
        if (n == 0)
            return false;
        auto run = [this, where, steps] { domain::clearTriggers(sh.bus(), where, steps); };
        if (sh.ctx.host == nullptr) // no shell to ask (tests, the console): the question is answered CLEAR
        {
            run();
            return true;
        }
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "CLEAR TRIGGERS";
        char line[96];
        if (allBars)
            std::snprintf(line, sizeof line, "Clear %d trigger%s on track %d, all bars?", n, n == 1 ? "" : "s",
                          where.track + 1);
        else
            std::snprintf(line, sizeof line, "Clear %d trigger%s on track %d, bar %d?", n, n == 1 ? "" : "s",
                          where.track + 1, bar + 1);
        m.lines.emplace_back(line);
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0; // CANCEL is the default of a destructive question
        m.onResult = [run](int button) {
            if (button == 1)
                run();
        };
        sh.ctx.host->showMessage(std::move(m));
        return true;
    }
};
} // namespace

void registerSequence(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SequencePart>(sh);
    if (sh.ctx.bus != nullptr)
        part->edits = sh.ctx.bus->subscribe(
            [self = std::weak_ptr<SequencePart>(part)](const edit::ChangeSet& c)
            {
                if (const auto p = self.lock())
                    p->pluginNotes.changed(c);
            });
    r.addCommand("seq.gen.playNotes", [part](const gui::UiCommand& c)
                 { return c.a >= 0 && c.a < base::kTracks && part->pluginNotes.playNotes(part->sh.scene(), c.a); });
    r.addView("sequence.controls", [part] { return static_cast<const void*>(part->sequenceControls()); });
    r.addView("sequence", [part] { return static_cast<const void*>(part->fill()); });
    r.addView("generate.controls", [part] { return static_cast<const void*>(part->controls()); });
    r.addView("generate", [part] { return static_cast<const void*>(part->fillGenerate()); });
    r.addView("generate.kit", [part] { return static_cast<const void*>(part->kit()); });
    r.addCommand("seq.gen.perform",
                 [part](const gui::UiCommand& c)
                 {
                     auto* engine = part->sh.ctx.engine;
                     if (! engine || c.a < 0 || c.a > 3)
                         return false;
                     const auto& feed = engine->feed();
                     if ((c.a >= 2 || c.b) &&
                         (! feed.playing || feed.scene != part->sh.scene() || feed.pattern != part->sh.pattern()))
                     {
                         part->sh.toast("Play this pattern first");
                         return false;
                     }
                     if (c.a == 3 && ! feed.genBarReady)
                     {
                         part->sh.toast("Play one full bar with GEN on");
                         return false;
                     }
                     return engine->bridge().control(engine::bridge::ControlId::GenPerformance, static_cast<float>(c.b),
                                                     false, c.a);
                 });
    r.addCommand(
        "seq.gen.edit",
        [part](const gui::UiCommand& c)
        {
            if (c.a < 0 || c.a >= base::kTracks)
                return false;
            const auto s = part->sh.scene();
            const auto scope = base::Scope::ofTrack(base::SceneIndex{s}, base::TrackIndex{c.a});
            const auto& g =
                part->sh.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(c.a)].seq.gen;
            using Id = params::ParamId;
            auto change = std::make_unique<edit::CommandGroup>("GENERATE");
            bool changes = false;
            const auto add = [&](Id id, int value)
            {
                changes = changes || params::get(part->sh.project(), id, scope) != static_cast<double>(value);
                change->add(std::make_unique<edit::SetParam>(id, scope, value, edit::Coalesce::No));
            };
            for (const auto& first : domain::firstGenerateEdits(part->sh.project(), scope))
                add(first.id, first.value);
            if (c.b == 0 && c.c >= 0 && c.c < model::kGenCells)
            {
                if (g.kitRole)
                    add(Id::SeqGenKitCell, 1);
                add(Id::SeqGenCell, c.c);
            }
            else if (c.b == 1 && c.c >= 0 && c.c <= 2)
            {
                add(Id::SeqGenGroove, c.c != 2);
                add(Id::SeqGenFixed, c.c == 0);
            }
            else if (c.b == 2 && c.c >= 0 && c.c < base::kStepsPerBar)
            {
                const int bit = 1 << c.c;
                add(Id::SeqGenPins, (g.pins | g.rests) & bit ? g.pins & ~bit : g.pins | bit);
                add(Id::SeqGenRests, g.pins & bit ? g.rests | bit : g.rests & ~bit);
            }
            else if (c.b == 3 && c.c >= 0 && c.c <= 255)
            {
                // The phrase plays in REACT and EVOLVE. FIXED repeats one bar, so a phrase moves it to REACT.
                add(Id::SeqGenPhrase, c.c);
                add(Id::SeqGenPhraseReact, 1);
                add(Id::SeqGenFixed, 0);
            }
            else
                return false;
            return ! changes || part->sh.bus().execute(std::move(change)); // the lit key leaves no undo step
        });
    r.addCommand("seq.toggleStep", [part](const gui::UiCommand& c) {
        const auto where = part->at(c.a);
        const auto& pat = part->sh.project()
                              .scenes[static_cast<std::size_t>(where.scene)]
                              .patterns[static_cast<std::size_t>(where.pattern)];
        const auto t = static_cast<std::size_t>(where.track);
        const auto loop =
            model::trackloop::effectiveLoop(part->sh.playedSteps(pat.length), pat.loops.start[t], pat.loops.length[t]);
        const int step = c.b;
        if (step < loop.start || step >= loop.start + loop.length)
            return false;
        const int entry = part->sh.ctx.host != nullptr ? std::clamp(part->sh.ctx.host->state().stepEntry, 0, 2) : 0;
        const auto trig = entry == 1 ? model::Trig::Half : (entry == 2 ? model::Trig::Param : model::Trig::Full);
        const auto* performer = part->sh.ctx.performer;
        domain::toggleStep(part->sh.bus(), where, step, trig,
                           performer != nullptr ? performer->entryPitches(where.scene, where.track) : domain::PadPitches {});
        return true;
    });
    r.addCommand("seq.triggerType", [part](const gui::UiCommand& c) {
        if (auto* host = part->sh.ctx.host)
            host->state().stepEntry = std::clamp(c.a, 0, 2);
        return true;
    });
    r.addCommand("seq.shift", [part](const gui::UiCommand& c) {
        domain::shiftSteps(part->sh.bus(), part->at(c.a), c.b < 0 ? -1 : std::clamp(c.b, 0, base::kBarsPerPattern - 1), c.c,
                           part->sh.maxSteps());
        return true;
    });
    r.addCommand("seq.transposeNotes", [part](const gui::UiCommand& c) {
        const auto at = part->at(c.a);
        const auto& scene = part->sh.project().scenes[static_cast<std::size_t>(at.scene)];
        const auto& pattern = scene.patterns[static_cast<std::size_t>(at.pattern)];
        const auto& track = scene.tracks[static_cast<std::size_t>(at.track)];
        auto group = std::make_unique<edit::CommandGroup>("TRANSPOSE NOTES");
        base::StepMask projected;
        if (!pattern.midiNotes.empty() && track.type == model::TrackType::Midi)
        {
            auto next = pattern;
            for (auto& note : next.midiNotes)
                if (note.track == at.track && note.valid() && note.start < part->sh.playedSteps(pattern.length) * 120)
                {
                    projected.set(note.step(pattern.length));
                    note.pitch = std::clamp(note.pitch + c.c, 0, 127);
                }
            if (projected.any())
                group->add(edit::makeSetValue("TRANSPOSE NOTES", domain::patternValue(at.scene, at.pattern),
                                              std::move(next), edit::Coalesce::No));
        }
        std::array<domain::StepNote, base::kMidiNotesPerStep> notes {};
        for (int step = 0; step < part->sh.playedSteps(pattern.length); ++step)
        {
            if (projected[step] || !domain::stepNotes(pattern, track.midi, track.type, at.track, step, notes))
                continue;
            const int pitch = std::clamp(notes[0].pitch + c.c, 0, 119);
            if (pitch == notes[0].pitch)
                continue;
            const edit::StepAt where {base::SceneIndex {at.scene}, base::PatternIndex {at.pattern},
                                      base::TrackIndex {at.track}, step};
            group->add(std::make_unique<edit::SetStepLock>(where, model::LockSlot::MidiNote,
                edit::SetStepLock::Lock {static_cast<double>(pitch)}, edit::Coalesce::No));
        }
        return group->size() != 0 && part->sh.bus().execute(std::move(group));
    });
    r.addCommand("seq.loop", [part](const gui::UiCommand& c) { // POLYMETER
        domain::setTrackLoop(part->sh.bus(), part->at(c.a), c.b, c.c, part->sh.maxSteps());
        return true;
    });
    r.addCommand("seq.rate", [part](const gui::UiCommand& c) {
        domain::setTrackRate(part->sh.bus(), part->at(c.a), model::trackloop::rateOf(c.b));
        return true;
    });
    r.addCommand("seq.reset", [part](const gui::UiCommand& c) {
        domain::setLoopReset(part->sh.bus(), part->at(0), model::trackloop::resetOf(c.b));
        return true;
    });
    r.addCommand("seq.confirmClear", [part](const gui::UiCommand& c) { return part->confirmClear(c); });
    r.addCommand("seq.randomizeSlices", [part](const gui::UiCommand& c) { return part->randomizeSlices(c); });
    r.addCommand("seq.quantize", [part](const gui::UiCommand& c) {
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        domain::quantizeOffsets(part->sh.bus(), part->at(c.a), domain::barSteps(std::clamp(c.b, 0, base::kBarsPerPattern - 1), mask));
        return true;
    });
    r.addCommand("seq.quantizeNotes", [part](const gui::UiCommand& c) { return part->quantize(c); });
    r.addCommand("seq.rollAdd", [part](const gui::UiCommand& c) {
        const int entry = part->sh.ctx.host != nullptr ? std::clamp(part->sh.ctx.host->state().stepEntry, 0, 2) : 0;
        const auto trig = entry == 1 ? model::Trig::Half : model::Trig::Full; // PARAM would voice nothing
        return domain::addRollEvent(part->sh.bus(), part->at(c.a), c.b, c.c, trig);
    });
    r.addCommand("seq.eventVelocity", [part](const gui::UiCommand& c) {
        return domain::editNoteEvent(part->sh.bus(), part->at(c.a), c.b, 4, c.c);
    });
    r.addCommand("seq.eventPitch", [part](const gui::UiCommand& c) {
        return domain::editNoteEvent(part->sh.bus(), part->at(c.a), c.b, 0, c.c);
    });
    r.addCommand("seq.eventLength", [part](const gui::UiCommand& c) {
        return domain::editNoteEvent(part->sh.bus(), part->at(c.a), c.b, 1, c.c);
    });
    r.addCommand("seq.eventStart", [part](const gui::UiCommand& c) {
        return domain::editNoteEvent(part->sh.bus(), part->at(c.a), c.b, 2, c.c);
    });
    r.addCommand("seq.rollMove", [part](const gui::UiCommand& c) {
        return domain::moveStep(part->sh.bus(), part->at(c.a), c.b, c.c);
    });
    r.addCommand("seq.rollDelete", [part](const gui::UiCommand& c) {
        return domain::removeStepNote(part->sh.bus(), part->at(c.a), c.b, c.c);
    });
    // b = step | ((chord slot + 1) << 8), 0 for the slot = the whole chord (rollVelocity).
    r.addCommand("seq.rollVelocity", [part](const gui::UiCommand& c) {
        return domain::setNoteVelocity(part->sh.bus(), part->at(c.a), c.b & 0xFF, (c.b >> 8) - 1, c.c);
    });
    r.addCommand("seq.rollLength", [part](const gui::UiCommand& c) { // c = quarter steps
        return domain::setNoteLength(part->sh.bus(), part->at(c.a), c.b & 0xFF, (c.b >> 8) - 1, c.c * 0.25);
    });
    // Only currently enabled sample generators join the kit. Manual choices survive a rescan.
    r.addCommand("seq.gen.linkKit", [part](const gui::UiCommand& c) {
        const auto& project = part->sh.project();
        const auto s = part->sh.scene();
        const auto& scene = project.scenes[static_cast<std::size_t>(s)];
        const bool link = c.b != 0;
        auto change = std::make_unique<edit::CommandGroup>(link ? "LINK KIT" : "UNLINK KIT");
        int count = 0;
        for (int i = 0; i < base::kTracks; ++i)
        {
            const auto& track = scene.tracks[static_cast<std::size_t>(i)];
            const auto& g = track.seq.gen;
            if (link ? (! g.enabled || g.kitRole != 0 || ! model::kit::detect(project, track)) : g.kitRole == 0)
                continue;
            const auto scope = base::Scope::ofTrack(base::SceneIndex{s}, base::TrackIndex{i});
            change->add(std::make_unique<edit::SetParam>(params::ParamId::SeqGenKit, scope, link ? 1.0 : 0.0,
                                                         edit::Coalesce::No));
            if (link && model::genRhythm(g.cell) && ! g.kitCell)
                change->add(
                    std::make_unique<edit::SetParam>(params::ParamId::SeqGenKitCell, scope, 1.0, edit::Coalesce::No));
            ++count;
        }
        if (count == 0)
        {
            part->sh.toast(link ? "No new roles. Turn GEN on or pick a role." : "No tracks linked");
            return false;
        }
        if (! part->sh.bus().execute(std::move(change)))
            return false;
        char text[48];
        std::snprintf(text, sizeof text, "%s %d track%s", link ? "Linked" : "Unlinked", count, count == 1 ? "" : "s");
        part->sh.toast(text);
        return true;
    });
    // MOTION's CLEAR: everything that moves or rolls the hits goes to zero as one undoable edit. The rhythm, the
    // destinations and their depths, the shared seed, the clock and all programmed steps stay.
    r.addCommand("seq.gen.clearMotion",
                 [part](const gui::UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kTracks)
                         return false;
                     const auto scope = base::Scope::ofTrack(base::SceneIndex{part->sh.scene()}, base::TrackIndex{c.a});
                     auto change = std::make_unique<edit::CommandGroup>("CLEAR MOTION");
                     for (const auto id : {params::ParamId::SeqGenWoggle, params::ParamId::SeqGenDrift,
                                           params::ParamId::SeqGenRoll, params::ParamId::SeqGenBurst})
                         change->add(std::make_unique<edit::SetParam>(id, scope, 0.0, edit::Coalesce::No));
                     return part->sh.bus().execute(std::move(change));
                 });
    r.addCommand("seq.gen.print", [part](const gui::UiCommand& c) {
        const auto where = part->at(c.a);
        const auto& gen = part->sh.project().scenes[static_cast<std::size_t>(where.scene)]
                              .tracks[static_cast<std::size_t>(where.track)].seq.gen;
        if (! gen.enabled)
        {
            part->sh.toast("Turn GENERATE on");
            return false;
        }
        const int n = domain::writeGenerative(part->sh.bus(), where, part->position(), part->sh.maxSteps(), part->tempo());
        if (n <= 0)
        {
            part->sh.toast("Steps already match");
            return false;
        }
        char text[48];
        std::snprintf(text, sizeof text, "Wrote %d step%s", n, n == 1 ? "" : "s");
        part->sh.toast(text);
        return true;
    });
}
} // namespace app::track
