// POLYMETER (ported from tristantinus's SP-16 APP, its own design; reimplemented on this sequencer): the tracks that
// step on a grid of their own (Sequencer.h "polymeter", model/TrackLoop.h). The pattern's own tracks are emitted by
// Sequencer::emit as before; this file plays the others in the same segment [a, b).
//
// Segments: RESET FREE has one, from the run's phase origin; N BARS one every N × 4 quarters from it; PATTERN one per
// pass of the pattern (from the pass start; the previous pass's tail and the next pass's head are segments −1 / +1).
// A segment never starts before the run's origin: nothing fires before the run, as for the pattern's tracks.
// FOLLOW ACTIONS: a track that plays another pattern's steps (Sequencer::setTrackSources) is played here too, on that
// pattern's grid for the track, from its take-over.
//
// Real-time: index arithmetic only.
#include "engine/seq/Sequencer.h"

#include "engine/seq/ScenePatternSwitcher.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>

namespace engine::seq
{
namespace
{
constexpr double kEps = 1e-9;
constexpr int kMaxOwnPoints = 16;   // lint-ok: grid points per segment per block (≥ the window at 1/32 and 999 BPM)
// Segments one block window can touch: it reaches `late` ≤ SWING 0.75 × a 1/4 grid step + one 1/16 = 1 quarter back
// and `early` ≤ two 1/16s = 0.5 quarter ahead, so a 1-step pattern's passes (0.25 quarter, RESET PATTERN) give
// (1 + 0.5 + a block) / 0.25 → 7 boundaries, 8 segments. DRIFT and GROOVE widen it by up to one track step
// (1 quarter at 1/4) each way: (3 + 0.5 + a block) / 0.25 → 15 boundaries, 16 segments.
constexpr int kMaxOwnSegments = 16; // lint-ok: see above
constexpr double kOffsetPpq = model::musictime::kQuartersPerStep / kOffsetsPerStep; // OFF SET unit: 1/48 of a 1/16
// STEP PROBABILITY's place unit: 1/24 of a 1/16, on which every RATE's points fall (the rolls do not follow OFF SET's).
constexpr double kChancePpq = model::musictime::kQuartersPerStep / 24.0;

long long ceilToLong(double x) noexcept { return static_cast<long long>(std::ceil(x)); }
long long floorToLong(double x) noexcept { return static_cast<long long>(std::floor(x)); }

// The first segment origin and the period of a track's segments in this run (period 0 = one segment).
struct Segments
{
    double base = 0.0, period = 0.0;
};
Segments segmentsOf(const model::trackloop::Grid& g, model::PhaseReset reset, double passStart, double runOrigin) noexcept
{
    if (reset == model::PhaseReset::Pattern)
        return {passStart, g.period};
    return {runOrigin, g.period};
}
Sequencer::CaptureCycle gridCycle(const model::trackloop::Grid& grid, const Segments& segments, double from) noexcept
{
    const double segment = segments.period > 0.0
                               ? segments.base + std::floor((from - segments.base) / segments.period + kEps) * segments.period
                               : segments.base;
    const double nominal = grid.step * grid.cycleSteps();
    const double beats = segments.period > 0.0 ? std::min(nominal, segments.period) : nominal;
    double next = segment + std::ceil((from - segment) / nominal - kEps) * nominal;
    // Skip a final partial cycle when the phase reset would restart the track before the take ends.
    if (segments.period > 0.0 && next + beats > segment + segments.period + kEps)
        next = segment + segments.period;
    return {next, beats};
}

} // namespace

void Sequencer::captureCycles(const BlockContext& ctx, const BlockBuffers::Timing& timing, unsigned tracks,
                              std::array<CaptureCycle, kTracks>& cycles) const noexcept
{
    const auto w = follow(ctx, timing);
    const auto* pattern = installed(w.scene, w.pattern);
    const double from = std::max(playbackBegin(ctx), timing.boundary.has ? timing.boundary.ppq : w.start);
    const double pass = (pattern && pattern->length > 0 ? pattern->length : kDefaultLength) * kStepPpq;
    const auto patternCycle = [&](double ppq) {
        return CaptureCycle {w.start + std::ceil((ppq - w.start) / pass - kEps) * pass, pass};
    };
    const auto straight = patternCycle(from);
    const bool follows = ctx.playing && pattern != nullptr && w.scene == srcScene_ && w.pattern == srcPattern_;
    const bool takesOver = follows && cutPending_ && cutAt_ < ctx.ppqEnd && (! fenced_ || cutAt_ < fence_);
    for (; tracks != 0; tracks &= tracks - 1)
    {
        const auto t = static_cast<std::size_t>(std::countr_zero(tracks));
        const auto current = follows ? src_[t] : 0;
        const auto next = takesOver ? srcNext_[t] : current;
        const auto cycle = [&](int source, double origin, double at) {
            if (source != 0 && pattern != nullptr)
                if (const auto* selected = installed(w.scene, source - 1))
                {
                    auto grid = selected->grids[t];
                    grid.period = model::trackloop::resetQuarters(pattern->reset, pattern->length);
                    return gridCycle(grid, segmentsOf(grid, pattern->reset, w.start, origin), std::max(at, origin));
                }
            if (ownGrid(pattern, static_cast<int>(t)))
            {
                const auto& grid = pattern->grids[t];
                return gridCycle(grid, segmentsOf(grid, pattern->reset, w.start, w.origin), at);
            }
            return at == from ? straight : patternCycle(at);
        };
        auto result = cycle(current, follows ? srcOrigin_[t] : w.origin, from);
        if (next != current && result.nextPpq >= cutAt_ - kEps)
            result = cycle(next, cutAt_, std::max(from, cutAt_));
        cycles[t] = result;
    }
}

void Sequencer::emitOwn(const Where& w, const PatternData& pd, unsigned sources, double a, double b, bool current,
                        notes::NoteRouter& router, int frameEnd) noexcept
{
    namespace tl = model::trackloop;
    const unsigned gen = genVoice_[static_cast<std::size_t>(w.scene)];
    for (unsigned tracks = (pd.ownGridMask & (pd.tracksWithSteps | pd.clipTracks | gen)) | sources; tracks != 0; tracks &= tracks - 1)
    {
        const int t = std::countr_zero(tracks);
        const auto ti = static_cast<std::size_t>(t);
        const unsigned track = 1u << t;
        auto& until = lull_.ownUntil[ti];
        if (lull_.goesOn && b - kEps <= until)
            continue;
        until = a;
        if ((sources & track) != 0)
        {
            // FOLLOW ACTIONS: the source pattern's steps and loop for this track, the playing pattern's RESET.
            // GENERATE can still sound when that pattern stores no trigger.
            const PatternData* sp = installed(w.scene, src_[ti] - 1);
            if (sp == nullptr || (((sp->tracksWithSteps | sp->clipTracks) & track) == 0 && (gen & track) == 0))
                continue;
            auto g = sp->grids[ti];
            g.period = tl::resetQuarters(pd.reset, pd.length);
            g.points = tl::pointsIn(g.period, g.step);
            const double from = srcOrigin_[ti];
            until = emitGrid(w, *sp, t, g, pd.reset == model::PhaseReset::Pattern ? w.start : from, g.period, from, a,
                             b, false, mfxOff(w.scene, src_[ti] - 1, t), router, frameEnd);
            continue;
        }
        const auto& g = pd.grids[ti];
        const auto seg = segmentsOf(g, pd.reset, w.start, w.origin);
        until = emitGrid(w, pd, t, g, seg.base, seg.period, w.origin, a, b, current, mfxOff(w.scene, w.pattern, t),
                         router, frameEnd);
    }
}

double Sequencer::emitGrid(const Where& w, const PatternData& pd, int t, const model::trackloop::Grid& g, double base,
                           double period, double firstAt, double a, double b, bool live, bool dry,
                           notes::NoteRouter& router, int frameEnd) noexcept
{
    const auto ti = static_cast<std::size_t>(t);
    const unsigned track = 1u << t;
    if (g.step <= 0.0 || g.length < 1)
        return a;
    const double lo = a - kEps, hi = b - kEps;
    const double scanHi = zeroLockScanEnd(b, kEps, (pd.zeroVelocityTracks & track) != 0);
    const double swingFraction = swing_ / kStepPpq; // 0–0.75 of a step
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const auto& gates = gate_[static_cast<std::size_t>(w.scene)];
    const double p0 = p0_, ppf = ppf_;
    // Only reserve a 1/16 step of lookaround when OFF SET can use it. A moving SHIFT keeps the full window
    // so the track can still catch points from before this block.
    const double shift = dry ? 0.0 : early_[ti]; // MIDI FX SHIFT (≤ 0): not for a pattern whose MIDI FX are OFF
    const bool moved = (segMoved_ & track) != 0;
    const double offset = offsets[ti] != 0 || ((pd.stepOffsetTracks | segMoved_) & track) != 0 ? kStepPpq : kEps;
    // Reserve room for GROOVE plus DRIFT, in the track's own steps, on top of OFF SET.
    // A track with a point seen ahead that has not sounded keeps a step either way: a knob that turns GROOVE or
    // DRIFT off can move that note back before this block, to be played late, not lost (Sequencer.h GenStep).
    const bool offGrid = performance_.gesture == 2 || (genOffGrid_[static_cast<std::size_t>(w.scene)] & track) != 0;
    const auto& spec = playingGenerators(w.scene)[ti];
    const bool generate = spec.decides() && (pd.frozenGenerators & track) == 0;
    // A clip still needs its edge on a silent step, including a rest in a reversed pattern.
    const bool clip = (clipTracks_ & track) != 0 &&
                      (&pd == installed(cur_.scene, cur_.pattern) || (srcMask_ & track) != 0);
    const double timingRoom =
        (genPending_ & track) != 0
            ? g.step
            : offGrid ? timingReach(spec) * g.step : 0.0;
    const double swingRoom = g.swings || moved ? swingFraction * g.step : 0.0;
    const double early = offset + timingRoom - shift, late = swingRoom + offset + timingRoom;
    double until = std::numeric_limits<double>::infinity();
    bool whole = lull_.holds && scanHi == hi; // every point the block could reach was looked at
    const auto comesIntoView = [&](double at) { until = std::min(until, at - early - kEps); };
    long long jLo = 0, jHi = 0;
    if (period > 0.0)
    {
        jLo = floorToLong((lo - late - base) / period);
        jHi = floorToLong((scanHi + early - base) / period);
        // Never a segment before the run's origin (or the take-over).
        const auto jMin = ceilToLong((firstAt - base) / period - 1e-6);
        jLo = std::max(jLo, jMin);
        whole = whole && jHi <= jLo + kMaxOwnSegments - 1;
        jHi = std::min(jHi, jLo + kMaxOwnSegments - 1);
        comesIntoView(base + static_cast<double>(std::max(jHi + 1, jLo)) * period);
    }
    for (auto j = jLo; j <= jHi; ++j)
    {
        const double origin = base + static_cast<double>(j) * period;
        const auto kLo = std::max(0LL, ceilToLong((lo - late - origin) / g.step - 1e-9));
        auto kHi = ceilToLong((scanHi + early - origin) / g.step); // exclusive
        if (g.points > 0)
            kHi = std::min(kHi, g.points);
        whole = whole && kHi <= kLo + kMaxOwnPoints;
        kHi = std::min(kHi, kLo + kMaxOwnPoints);
        if (g.points == 0 || kHi < g.points)
            comesIntoView(origin + static_cast<double>(std::max(kHi, 0LL)) * g.step);
        if (kLo >= kHi)
            continue;
        const int count = g.cycleSteps();
        int point = g.cyclePoint(kLo);
        for (auto k = kLo; k < kHi; ++k, point = point + 1 == count ? 0 : point + 1)
        {
            const int s = g.stepAtPoint(point);
            const bool stored = (pd.stepTracks[static_cast<std::size_t>(s)] & track) != 0;
            if (! stored && ! generate && ! clip)
                continue;
            const double gridAt = origin + static_cast<double>(k) * g.step;
            const double swung = gridAt + (g.swings && (k & 1) != 0 ? swingFraction * g.step : 0.0);
            StepCell c = pd.cells[static_cast<std::size_t>(s)][ti];
            const auto clock = generate ? GenClock::at(gridAt - w.runStart, g.step) : GenClock{};
            // GENERATE decides the point before the block places it (DRIFT and GROOVE time the note off its step,
            // in the track's own step) and keeps that decision until the point's time comes: Sequencer.h GenStep.
            GenStep* gs = generate ? &genStep(spec, stored, s - g.start, g.length, clock, t) : nullptr;
            if (gs != nullptr && gs->heard)
                continue;
            GenDecision rest;
            const auto& d = gs != nullptr ? heardDecision(*gs, spec, stored, t, rest) : kNoDecision;
            if (gs != nullptr)
                dressStep(c, spec, d);
            const int off = c.ownOffset() ? c.offset48 : offsets[ti];
            // without SHIFT; segFrom_, segMoved_: Sequencer.h decided_
            const double u = swung + off * kOffsetPpq + static_cast<double>(d.drift) * g.step / kGenDriftUnits;
            double at = u + shift;
            const bool future = at >= hi;
            if (gs != nullptr && future && gridAt < hi)
                markAhead(*gs, d, t, at);
            if (future)
                until = std::min(until, gridAt < hi ? at : std::min(at, gridAt));
            if (future && (! c.zeroVelocity() || at >= scanHi))
                continue;
            if (! moved)
            {
                // A GENERATE point that was still to come (as last seen, or its step is in this block) and that a knob has
                // since moved before this block plays now, late, rather than not at all.
                if (at < lo)
                {
                    if (gs == nullptr || ! (gs->due >= lo || (swung >= lo && ! ctxReset_)))
                        continue;
                    at = a;
                }
            }
            else if (u < segFrom_[ti] - kEps)
                continue;
            else
                at = std::max(at, a); // moved before the segment by a SHIFT made earlier: now
            if (gs != nullptr && ! future)
                markHeard(*gs, spec, d, t);
            // Advance STEP even on a rest. Never synthesize a trigger, which would also fire dormant native locks.
            base::ClipBlock::Edge* clipEdge = nullptr;
            if (! future && clip)
            {
                const auto clipFrame = std::max(firstFrame_, frameAt(at, p0_, ppf_));
                if (clipFrame < frameEnd)
                    clipEdge = clips_[static_cast<unsigned>(t)].add(s, clipFrame, ! stored);
            }
            const bool play = gs != nullptr ? d.play || d.option : stored && ! restsWritten(w.scene, pd, t, c.kind);
            const bool zeroVelocity = c.kind == notes::NoteKind::On && c.zeroVelocity();
            if ((! stored && ! play) || (future && ! zeroVelocity))
                continue;
            if (live)
            {
                if ((ownFirst_ & track) != 0 && k == 0 && std::fabs(origin - w.origin) < 1e-7)
                {
                    if (! future)
                        ownFirst_ = static_cast<std::uint16_t>(ownFirst_ & ~track); // PAD STARTS SEQ sounded it
                    continue;
                }
                auto& waiting = ownSuppress_[ti];
                int slot = -1;
                for (unsigned used = waiting.used; used != 0 && slot < 0; used &= used - 1)
                {
                    const int i = std::countr_zero(used);
                    const double recorded = waiting.at[static_cast<std::size_t>(i)];
                    if (std::fabs(gridAt - recorded) < 1e-7)
                        slot = i;
                }
                if (slot >= 0)
                {
                    if (! future)
                        waiting.used = static_cast<std::uint8_t>(waiting.used & ~(1u << slot)); // the live hit sounded it
                    continue;
                }
                if (stored && (erase_ >> t & 1u) != 0)
                {
                    if (! future)
                        push(EngineEvent::Kind::ErasedStep, t, s, 0, 0);
                    continue;
                }
            }
            if (! play)
                continue;
            const auto rests = restingNotes(w.scene, t, spec, gs != nullptr ? &d : nullptr,
                                            stored && c.kind != notes::NoteKind::LockOnly, clock, pd.lockOf(c));
            if (rests == notes::kEveryNote && (drumMachines_ != nullptr || gs == nullptr))
                continue;
            const int frame = std::max(firstFrame_, frameAt(at, p0, ppf));
            if (! future && frame >= frameEnd)
                continue; // the old pattern's events stop before the boundary frame
            const auto* locks = pd.lockOf(c);
            // STEP PROBABILITY: rolled on the grid point's place since the start, in 1/24 steps (every RATE's points
            // fall on whole ones), so each point of the track's own grid has its own roll.
            if (! conditionMet(w, t, locks, gridAt))
                continue;
            if (! stepWins(w.scene, t, pd, locks, gridAt, kChancePpq))
            {
                if (! future && ! d.option) // an unused reply slot is a rest
                    ++chanceSkipped_;
                continue; // this pass the step stays silent: no note, no locks, no Off
            }
            if (future)
            {
                queueZeroLockFade(w.scene, t, at, a, locks);
                continue;
            }
            if (gs != nullptr && (d.option || (d.hit && (spec.rolls() || spec.reacts()))) &&
                ! finishGenerated(w, pd, router, *gs, d, c, t, gridAt, swung != gridAt))
                continue;
            if (clipEdge)
                clipEdge->play = true;
            notes::NoteEvent e {};
            e.track = static_cast<std::uint8_t>(t);
            e.velocity = c.velocity;
            e.semitones = 0;
            e.kind = c.kind;
            e.source = notes::NoteSource::Sequencer;
            e.frame = static_cast<std::uint8_t>(frame);
            e.ducks = c.kind != notes::NoteKind::LockOnly;
            e.locks = locks;
            e.dry = dry;
            e.ratchet = c.retrigCount;
            e.ratchetSpeed = c.retrigSpeed;
            e.rollShape = c.rollShape();
            e.restNotes = rests;
            float gate = c.kind == notes::NoteKind::LockOnly ? 0.0f : gateOf(gates[ti], e.locks);
            std::int32_t lastNote = 0; // frames after the trigger
            GenNotes sung;
            const auto type = router.settings(w.scene, t).type;
            if (spec.tonal())
                sung = notesFor(spec, d, e, type, g.length, clock, g.step,
                                g.direction == model::TrackDirection::Forward,
                                [&](int i)
                                {
                                    auto ahead = k + i;
                                    auto then = clock.advance(i);
                                    if (g.points > 0 && ahead >= g.points) // RESET can cut its last step short
                                    {
                                        ahead -= g.points;
                                        then = GenClock::at(origin + period - w.runStart, g.step);
                                        then = then.advance(static_cast<int>(ahead));
                                    }
                                    const int next = g.stepOf(ahead);
                                    return gridStep(pd, next, t, then, next - g.start, offsets[ti],
                                                    g.swings && (ahead & 1) != 0 ? swingFraction : 0.0);
                                });
            if (sung.count > 0)
            {
                gate = lentNotes_.lend(e, sung, sung.length, type);
                if (gate <= 0.0f)
                {
                    ++routerDropped_;
                    continue;
                }
            }
            else if (gatesSample(e, type, gate))
                e.gate = true;
            if (gate > 0.0f)
            {
                e.noteId = router.newNoteId();
                if (e.gate || notes::hasOwnStarts(e.locks))
                {
                    const auto last = router.lastNote(w.scene, e); // the notes that start after their step
                    lastNote = static_cast<std::int32_t>(static_cast<double>(last.steps) * kStepPpq / ppf_ + 1e-6);
                    gate += last.steps;
                    if (e.gate) // a SAMPLE chord, whose notes STRUM spreads
                    {
                        lastNote += last.frames;
                        gate += static_cast<float>(last.frames * ppf_ / kStepPpq);
                    }
                    e.gateFrames = framesForGate(gate);
                }
            }
            if (! router.push(e))
            {
                ++routerDropped_;
                continue;
            }
            ++pushed_;
            if (generators(w.scene) != 0 && ! zeroVelocity && router.stepAudible(t, e.locks))
                rememberHit(w, spec, at, e, s, gate, &sung);
            if (zeroVelocity)
                queueZeroLockFade(w.scene, t, at, a, locks);
            if (gate > 0.0f)
                schedule({blockStart_ + frame + framesForGate(gate), e.noteId, e.track, dry, true,
                          at + gatePpq(gate, 0.0), blockStart_ + frame + lastNote + 1},
                         router);
        }
    }
    return whole ? until : a;
}

int Sequencer::recordOwn(int track, int velocity, double hitPpq, const Where& w, const PatternData& pd, bool current,
                          std::uint8_t origin, RecordPitch pitch) noexcept
{
    const auto ti = static_cast<std::size_t>(track & kTrackMask);
    const auto& g = pd.grids[ti];
    if (g.step <= 0.0 || g.length < 1)
        return -1;
    const auto seg = segmentsOf(g, pd.reset, w.start, w.origin);
    double segOrigin = seg.base;
    if (hitPpq < w.origin)
    {
        // Before the run (the count-in's end, the sub-frame before a switch): only onto the run's first point.
        if (! w.first || w.origin - hitPpq > g.step * 0.5)
            return -1;
        segOrigin = w.origin;
    }
    else if (seg.period > 0.0)
        segOrigin = seg.base + static_cast<double>(floorToLong((hitPpq - seg.base) / seg.period + 1e-9)) * seg.period;
    auto k = std::max(0LL, floorToLong((hitPpq - segOrigin) / g.step + 0.5));
    const double nextOrigin = segOrigin + seg.period;
    // A reset can cut the last grid interval short. Compare its first point to the last point of this segment.
    const bool nearReset = g.points > 0 && k >= g.points - 1;
    if (nearReset && (k >= g.points || nextOrigin - hitPpq <= hitPpq - (segOrigin + static_cast<double>(k) * g.step)))
    {
        segOrigin = nextOrigin;
        k = 0;
    }
    const bool unquantized = quantize_ == model::QuantizeUnit::Off;
    const double swingDelay = g.swings ? swing_ / kStepPpq * g.step : 0.0;
    const auto swungAt = [&](double start, long long point) {
        return start + static_cast<double>(point) * g.step + ((point & 1) != 0 ? swingDelay : 0.0);
    };
    if (unquantized && swingDelay > 0.0)
    {
        // The offset can reach only one sixteenth note. Use the closest swung point, including a delayed point
        // from just before a reset, to give the recorded timing the most room.
        const double straightOrigin = segOrigin;
        const auto straightPoint = k;
        double best = std::fabs(hitPpq - swungAt(straightOrigin, straightPoint));
        const auto consider = [&](double start, long long point) {
            const double distance = std::fabs(hitPpq - swungAt(start, point));
            if (distance < best)
            {
                best = distance;
                segOrigin = start;
                k = point;
            }
        };
        if (straightPoint > 0)
            consider(straightOrigin, straightPoint - 1);
        if (g.points > 1 && straightOrigin - seg.period >= w.origin - kEps)
            consider(straightOrigin - seg.period, g.points - 1);
        if (g.points == 0 || straightPoint + 1 < g.points)
            consider(straightOrigin, straightPoint + 1);
        else
            consider(straightOrigin + seg.period, 0);
    }
    // At a slow RATE a hit can lie further before its point than an OFF SET reaches. A note track's note then belongs
    // to the point it follows, as a start of its own (model::kNoteDelaySlots).
    if (unquantized && gate_[static_cast<std::size_t>(w.scene)][ti] > 0.0f &&
        swungAt(segOrigin, k) - hitPpq > kMaxOffset * kOffsetPpq + kEps)
    {
        const bool wraps = k == 0; // the last point before a reset
        const double start = wraps ? segOrigin - seg.period : segOrigin;
        const long long point = wraps ? g.points - 1 : k - 1;
        if (point >= 0 && (! wraps || start >= w.origin - kEps) && swungAt(start, point) <= hitPpq)
        {
            segOrigin = start;
            k = point;
        }
    }
    const double gridAt = segOrigin + static_cast<double>(k) * g.step;
    const double swung = swungAt(segOrigin, k);
    // PAD QUANTIZE OFF keeps the timing as the step's offset (1/48 of a 1/16 step, ±47); any grid snaps to the point.
    int offset48 = 0;
    if (unquantized)
        offset48 = std::clamp(static_cast<int>(std::lround((hitPpq - swung) / kOffsetPpq)), -kMaxOffset, kMaxOffset);
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const int off = offset48 != 0 ? offset48 : offsets[ti];
    const double plays = swung + off * kOffsetPpq;
    // DRIFT and GROOVE can play it later than that (timingReach, in track steps): treat it as to come.
    const auto& gen = generative(w.scene, track);
    const double moves = (genOffGrid_[static_cast<std::size_t>(w.scene)] >> track & 1u) == 0 ? 0.0
                         : timingReach(gen) * g.step;
    if (current && plays + moves > hitPpq + kEps && plays + moves >= w.origin)
    {
        // The stored trigger plays later in this run: it must not sound twice. The point's slot when it waits already
        // (a flam, a pad and a key on one point: one trigger), else a free slot, else the earliest point (one whose
        // trigger was not installed in time and so never played).
        auto& waiting = ownSuppress_[ti];
        bool waits = false;
        for (int i = 0; i < kOwnWaiting && ! waits; ++i)
            waits = (waiting.used >> i & 1u) != 0 && std::fabs(gridAt - waiting.at[static_cast<std::size_t>(i)]) < 1e-7;
        int slot = 0;
        for (int i = 0; i < kOwnWaiting && ! waits; ++i)
        {
            const auto si = static_cast<std::size_t>(i);
            if ((waiting.used >> i & 1u) == 0)
            {
                slot = i;
                break;
            }
            if (waiting.at[si] < waiting.at[static_cast<std::size_t>(slot)])
                slot = i;
        }
        if (! waits)
        {
            suppressed_ = true;
            waiting.at[static_cast<std::size_t>(slot)] = gridAt;
            waiting.used = static_cast<std::uint8_t>(waiting.used | (1u << slot));
        }
    }
    const int step = g.stepOf(k);
    const double played = (hitPpq - swung) / kStepPpq;
    push(EngineEvent::Kind::RecordedHit, track, step, velocity, offset48, origin, pitch, w.scene, w.pattern,
         unquantized ? played : 0.0, played);
    return step;
}
} // namespace engine::seq
