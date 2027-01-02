// Step 6 of the engine block (plan §5.1; ported from v1 engine/sequencer/Sequencer): plays the current pattern of the
// current scene for every track into the NoteRouter, pairs every note it starts with its Off (plan §5.3), and records
// live hits.
//
//   timing     step s of a pattern sits at patternStartPpq + s × 0.25 (SEQ-002/003); odd steps (2nd, 4th, …) are
//              delayed by swing / 300 step (SEQ-004: project.swing 0–225 %, the unit's %); the step's offset — its own
//              (PatternData: OFF SET lock or cell micro timing), else the track's OFF SET — moves it by offset48 / 48
//              step (SEQ-005). collect() scans only the grid steps that can land in [p0, p1) (≤ 1 step early,
//              ≤ swing + 1 step late) and emits those whose final time is in [p0, p1): half-open, so every step fires
//              exactly once per pass, step 1 included on start (SEQ-014); a MIDI FX SHIFT moved earlier while the
//              track plays sounds the steps it moved before p0 at p0 (decided_ below). A negative offset on step 1
//              fires at the end of the previous pass; nothing fires before the pattern's first pass. Frame =
//              seq::frameAt(t).
//   passes     timing.patternStartPpq is the start of the pass that holds p0 (the switcher moves it at every wrap): the
//              sequencer counts the passes of a run (Where::pass) so "recorded this pass" and a late offset across the
//              wrap ("pass −1" of the block after it) stay exact; a new pattern, a start edge or a locate begins a run,
//              except a locate within the pass or by whole passes, which goes on with it.
//   switch     the boundary contract of engine/seq/ScenePatternSwitcher.h: with timing.boundary in the block the old
//              pattern (the previous block's, kept here) plays [p0, B) and frames [0, boundary.frame), the new one
//              (timing.*) [B, p1); stopped or counting in, the switch is immediate (no boundary).
//   events     FULL → NoteKind::On, HALF → Half, PARAM → LockOnly (SEQ-011), source Sequencer (TRIGGER MODE is
//              ignored for steps, SEQ-015), ducks for On / Half (SEQ-027), the cell's LockSet by pointer (owned by the
//              installed PatternData, alive ≥ 2 blocks after a swap).
//   gate       (new in v2) a track with a gate (setGateSteps: MIDI / AS-1 / PLUGIN tracks get LENGTH 0.25–64 steps, a
//              step's MidiLength lock overrides it; 0 = none, the sample tracks' default) gets every On / Half paired
//              with an Off of the same noteId, at the tempo of the step. Its frames are rounded down, as a step's are,
//              so a note that ends where the next begins ends no later than that one starts (on one frame its Off goes
//              first). A tempo that moves while it sounds (a knob, a followed clock) moves its end with the steps. On
//              stock MIDI / AS-1 tracks the gate's end stays on the straight grid as swing delays the onset. Pending
//              Offs wait in a fixed min-heap of absolute frames; a refused push is retried at the next block start; a
//              full heap sends its earliest Off at once, and keeps in spare room what a full router refuses, so that
//              no note loses its Off. STOP and pause release every note at frame 0. Any that did not fit use
//              spare router slots in the following blocks, even when playback starts again.
//   generate   (GENERATE, model/Generative.h, engine/seq/Generative.h) a track with it on takes its triggers from a
//              Euclidean cell instead of, or together with, the stored steps (PLAY / GATE / ADD). The cell and the
//              chaos that moves it are a pure function of the transport clock, so a render repeats. A stored step
//              still contributes its velocity, offset, locks and retrigger when the cell hits it. Empty steps the
//              cell adds are full notes. The track is scanned even when the pattern stores no trigger for it.
//   condition  The step's CONDITION lock overrides its track's default. Test the unswung pattern pass before
//              rolling probability, even for independent loops, displaced steps and the zero-velocity lookahead.
//   chance     (STEP PROBABILITY, after tristantinus's SP-16 APP) a step plays with its PROBABILITY lock's chance, else its
//              track's (setTrackProbability, 0–100 %, 100 = always): a step that loses its roll emits nothing — no
//              note, no locks, no Off, no ratchets. The roll is a hash of the seed, the transport starts since prepare(),
//              the step's absolute grid position and the track: no state, the same for any block size, a repeat of
//              the same start plays the same steps (an offline render is repeatable and its stems agree with its mix),
//              and every new start of the live transport rolls anew (setChanceSeed varies the first one per session).
//   recording  armed and playing: every live On pad / MIDI hit (the router's LiveHitSink, PAD-005, SEQ-041/048) — and
//              every touch strip REPEAT hit of the running pass (origin kOriginRepeat, RIB-008) — is placed at its
//              exact PPQ, quantised (engine/seq/Quantize.h, PAD QUANTIZE as a 1/48-step grid) and sent as
//              EngineEvent::RecordedHit {track, step, velocity, offset48; a pitched hit's semitones; a SLICE-mode
//              pad's slice}; the message thread writes it inside the pass's CommandGroup. A hit whose stored trigger
//              plays later in the pass sets a per-track "recorded this pass" bit, so that step does not sound a second
//              time. ERASE held (SEQ-046) removes the track's triggers as the playhead passes: EngineEvent::ErasedStep,
//              the step is not played. Pre-count blocks play nothing; a hit late in the count-in that quantises onto
//              step 1 is recorded there (SEQ-044, our choice). PAD STARTS SEQ (SEQ-047): the first hit while stopped
//              and armed is recorded on step 1 and asks the transport to start (takeStartRequest).
//   key length a MIDI IN key or a pad recorded on a note track (a gate: MIDI / AS-1 / PLUGIN) is remembered until its
//              Off (onLiveRelease): EngineEvent::RecordedLength {track, step, scene, pattern; origin kOriginMidi for
//              a key, kOriginLive for a pad; amount = the steps from where it was heard to where its release was}
//              (domain::Recorder keeps a pad's on a PLUGIN track only). Stop and REC off forget held keys (their
//              steps keep the track's LENGTH); a key recorded while stopped (PAD STARTS SEQ) counts from the start.
//   polymeter  (ported from tristantinus's SP-16 APP, its own design; SequencerOwnGrid.cpp) a track with its own loop,
//              rate or direction (PatternData::ownGridMask, model/TrackLoop.h) steps from the run's phase
//              origin (Where::origin: the first pass of the run; a start edge on the same pattern keeps it, so a pause
//              and CONTINUE keep the phase) or from each pass (RESET PATTERN). Grid::stepOf maps the clock point
//              to a stored step. Odd points swing by swing × the track's step (triplets straight). The step's
//              offset still moves it in 1/48 of a 1/16 step. Recording on such a track places a hit on its own grid
//              (PAD QUANTIZE OFF keeps the offset, any other value snaps to the track's step); PAD STARTS SEQ records
//              on the loop's first step. The pattern's own passes, switches and playhead are unchanged.
//   follow     (FOLLOW ACTIONS, engine/seq/FollowPlayer.h) setTrackSources: from a pass end on, a track plays another
//              pattern's steps of the scene (that pattern's loop, RATE and DIRECTION, the playing pattern's RESET;
//              FREE and N BARS count from the take-over), until another pattern plays or the transport stops. The block
//              is split at the take-over as at a switch. A live hit on such a track is recorded into the playing
//              pattern's own steps; ERASE leaves its source's steps alone. fenceAt: a follow STOP's pass end, nothing of
//              this block sounds from it on (the transport stops at the next block start).
//
// Real-time: index arithmetic only, no search, no allocation, lock sets by pointer.
#pragma once

#include "base/StepMask.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/EngineEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/GenPerformance.h"
#include "engine/seq/Generative.h"
#include "engine/seq/KitWindow.h"
#include "engine/seq/LentNotes.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/Quantize.h"

#include <array>
#include <cstdint>
#include <limits>
#include <span>

namespace engine::mod
{
class LfoStage;
}

namespace engine::seq
{
class DrumMachines;

struct RecordPitch // a pitched hit's semitones (EngineEvent::pitched / semitones), a SLICE pad's slice (slice)
{
    bool pitched = false;
    std::int8_t semitones = 0;
    std::int8_t slice = -1; // the slice a SLICE-mode pad played (EngineEvent::slice), −1 = none
    bool ownTranspose = false; // the track's plug-in adds TRANSPOSE to it (EngineEvent::ownTranspose)
};

// A key or pad being recorded that is still held (heldNotes()): the roll grows its note until the release.
struct HeldNote
{
    std::uint8_t track = 0, step = 0;
    std::int8_t semitones = 0; // which key (EngineEvent::semitones); an unpitched pad: the step's every note
    bool pitched = false;
    bool ownTranspose = false; // (EngineEvent::ownTranspose)
    double onPpq = 0.0;
};

class Sequencer final : public notes::LiveHitSink
{
public:
    static constexpr double kStepPpq = model::musictime::kQuartersPerStep;
    static constexpr int kMaxPendingOffs = kTracks * 16; // lint-ok: 16 overlapping notes per track
    static constexpr int kSpareOffs = notes::NoteRouter::kMaxEvents; // a full heap's notes of one block
    static constexpr float kMaxGateSteps = 64.0f;        // MIDI LENGTH 0.25–64 steps
    static constexpr int kMaxSwing = model::musictime::kMaxSwing; // project.swing %

    Sequencer() noexcept;
    Sequencer(const Sequencer&) = delete;
    Sequencer& operator= (const Sequencer&) = delete;

    // ---- message thread (set-up) ----
    void prepare(double sampleRate) noexcept;
    void setStepLfos(const mod::LfoStage* lfos) noexcept { stepLfos_ = lfos; }
    void setDrumMachines(DrumMachines* kits) noexcept { drumMachines_ = kits; }
    // DRUM MACHINE (DrumMachine.h): this sequencer plays the drums of one track of `main` on its own tracks. Each
    // block, before either collects: that track's settings on all of them. `join`: also the place in the run `main` is
    // at.
    void followTrack(const Sequencer& main, int track, int scene, bool join) noexcept;
    // It was not run while the transport stood still: the place `main` is at by now.
    void wakeWith(const Sequencer& main) noexcept;
    void endGestures() noexcept { performance_.reset(); }           // JAM's, as a track exchange ends them
    void setEventSink(EventSink* sink) noexcept { events_ = sink; } // EngineEvents out (null = none)

    // ---- audio thread ----
    // The object installed for (scene, pattern) (the engine's swap protocol retires the old one).
    // Track exchange (Engine::exchangeTracks): the scene's gate and offset of tracks a and b, and, when `live`, their
    // pending Offs, "recorded this pass" steps (ERASE stays with the lane the surface holds it on) and where their
    // steps were taken to under a moving SHIFT (decided_).
    void exchangeTracks(int scene, int a, int b, bool live) noexcept;
    void install(int scene, int pattern, const PatternData* p) noexcept
    {
        auto& slot =
            patterns_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)];
        if (p && hasPrev_ && cur_.scene == scene && cur_.pattern == pattern)
            for (unsigned lanes = p->frozenTracks; lanes; lanes &= lanes - 1)
            {
                const int t = __builtin_ctz(lanes);
                if (! slot || ! (slot->frozenTracks & (1u << t)) || slot->prints[t] != p->prints[t])
                    sampleArrived(scene, t);
            }
        slot = p;
        ++rowRevision_;
        installedAt_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)] =
            ++installs_;
    }
    // For the step at `clock`, once decided: a written note of the track plays, not dropped by MORPH, BREAK or a fill.
    bool keepsWritten(int scene, int track, GenClock clock) const noexcept;
    std::uint32_t generatorChanges() const noexcept { return kitRevision_; } // counts them, for a copy of the kit
    bool midiFxOff(int scene, int pattern, int track) const noexcept { return mfxOff(scene, pattern, track); }
    // Counts the installs, so a copy of a pattern knows its age: all of them, and the count at that pattern's last one.
    std::uint32_t installs() const noexcept { return installs_; }
    std::uint32_t installedAt(int scene, int pattern) const noexcept
    {
        return installedAt_[static_cast<std::size_t>(scene & kSceneMask)]
                           [static_cast<std::size_t>(pattern & kPatternMask)];
    }
    const PatternData* installed(int scene, int pattern) const noexcept
    {
        return patterns_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)];
    }
    void sampleArrived(int scene, int track) noexcept
    {
        arrivedScene_ = scene;
        arrivedTracks_ |= static_cast<std::uint16_t>(1u << track);
    }
    struct PrintStart
    {
        int track, frame, start, length, offset;
        float tempo;
        bool wrap;
    };
    std::span<const PrintStart> printStarts() const noexcept { return {printStarts_.data(), numPrintStarts_}; }
    // The block's first pattern top (frame −1: none): a pass of a pattern starting, where a frozen print starts
    // again, with or without steps, or a switch landing. UNFREEZE hands a track over to its plug-in there
    // (SourceBank::handOver). wrap: a pass of the same run (a print goes on from its loop's end), else a start or a
    // switch (it crossfades). midPass: a CONTINUE landing, the new pattern coming in mid-pass (no pass starts there).
    struct Top
    {
        int frame = -1;
        double ppq = 0.0;
        bool wrap = false, midPass = false;
    };
    Top top() const noexcept { return top_; }
    void setSwing(int percent) noexcept; // project.swing 0–225 %, the unit's: swing / 300 of a step (SEQ-004)
    void setTrackOffset(int scene, int track, int offset48) noexcept;
    void setGateSteps(int scene, int track, float steps) noexcept; // 0 = no Off (sample tracks); 0.25–64
    void setStockMidiGateTiming(int scene, bool enabled) noexcept
    {
        stockMidiGateTiming_[static_cast<std::size_t>(scene & kSceneMask)] = enabled;
    }
    // MIDI FX (engine/notes/mfx): the tracks whose MIDI FX a pattern turns OFF (their steps leave as NoteEvent::dry),
    // and a track's negative SHIFT (−4…0 steps; the steps of the other patterns play that much early, as a negative
    // OFF SET does: a step that would sound before PLAY waits for the next pass). Set every block by the MIDI FX stage.
    void setMidiFxOff(int scene, int pattern, std::uint16_t tracks) noexcept
    {
        midiFxOff_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)] = tracks;
    }
    std::uint32_t earlyShiftTracks() const noexcept { return earlyTracks_; }
    unsigned stretchedTracks() const noexcept { return stretched_; }
    void setStretch(int track, double ratio) noexcept
    {
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        if (stretch_[t] == ratio)
            return;
        stretch_[t] = ratio;
        if (ratio == 1.0)
            stretched_ &= ~(1u << t);
        else
            stretched_ |= 1u << t;
        lull_.holds = false;
        lull_.ownUntil[t] = 0.0;
        decidedValid_ = false;
    }
    void setEarlyShift(int track, double steps) noexcept
    {
        const double ppq = (steps < -4.0 ? -4.0 : (steps > 0.0 ? 0.0 : steps)) * kStepPpq;
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        early_[t] = ppq;
        const auto bit = 1u << t;
        earlyTracks_ = ppq < 0.0 ? earlyTracks_ | bit : earlyTracks_ & ~bit;
    }
    void setTrackCondition(int scene, int track, int value) noexcept;
    void setTrackProbability(int scene, int track, int percent) noexcept; // 0–100 (seq.probability)
    void setGenerative(int scene, int track, const GenSpec&) noexcept;
    const GenSpec& generative(int scene, int track) const noexcept
    {
        return gen_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    void perform(int key, int value) noexcept { performance_.control(key, value); }
    void catchBar(const Sequencer& main) noexcept { performance_.catchBar(main.performance_.held); }
    bool filled() const noexcept { return performance_.fill >= 0; } // FILL is on: in this bar or for the next
    bool caught() const noexcept { return performance_.held >= 0; } // CATCH BAR
    const GenPerformance::Bar* lastGenBar() const noexcept
    {
        const auto n = performance_.held >= 0 ? performance_.held : performance_.bar - 1;
        const auto& b = performance_.history[static_cast<std::size_t>(n & 1)];
        return n >= 0 && n == b.number && ! b.overflow ? &b : nullptr;
    }
    int performanceStatus() const noexcept
    {
        return performance_.held >= 0 ? 3 : performance_.filling ? 2 : performance_.fill >= 0 ? 1 : 0;
    }
    std::uint32_t performancesEnded() const noexcept { return performance_.ended; }
    std::uint64_t chanceSeed() const noexcept { return seed_; }
    std::uint64_t chanceStarts() const noexcept { return starts_; }
    void setChanceSeed(std::uint64_t seed) noexcept // message thread, before the transport runs
    {
        seed_ = seed;
        ++rowRevision_;
    }
    void setRecordArmed(bool armed) noexcept;
    void setRecordQuantize(model::QuantizeUnit q) noexcept { quantize_ = q; }
    void setPadStartsSequence(bool on) noexcept { padStarts_ = on; }
    void setErase(int track, bool held) noexcept; // SEQ-046

    // Emits the due Offs and every step event whose time ∈ [p0, p1), split at the switch boundary (old pattern
    // before, new after). `timing` = BlockBuffers::timing (from the switcher and the transport).
    void collect(const BlockContext&, const BlockBuffers::Timing& timing, notes::NoteRouter&) noexcept;
    // Audio-only lookahead. A fade never emits an early note or applies the step's other locks.
    struct ZeroLockFade
    {
        std::uint8_t scene, track, frame;
        const notes::LockSet* locks;
    };
    const base::ClipBlock& clips(int t) const noexcept { return clips_[static_cast<unsigned>(t)]; }
    unsigned clipUpdates() const noexcept { return clipTracks_ | previousClips_; }
    std::span<const ZeroLockFade> zeroLockFades() const noexcept { return {zeroFades_.data(), numZeroFades_}; }
    void onLiveHit(const notes::NoteEvent&, bool pitched) noexcept override; // record capture → EngineEvent
    void onLiveRelease(const notes::NoteEvent&) noexcept override;           // a recorded key's length
    // The ratchet stage reads a step's duration, schedules an Off for `noteId` at absolute frame `at`,
    // and moves the step's own Off earlier to its first repeat.
    std::int64_t gateFrames(const notes::NoteEvent& step) const noexcept;
    // dry: the Off of a step whose pattern turns its MIDI FX OFF passes the chain by, as its On did.
    void scheduleOff(int track, std::int32_t noteId, std::int64_t at, notes::NoteRouter& router, bool dry = false) noexcept;
    void clampOff(std::int32_t noteId, std::int64_t at) noexcept;
    bool takeStartRequest() noexcept // PAD STARTS SEQ: the engine posts Play to the transport
    {
        const bool r = startRequest_;
        startRequest_ = false;
        return r;
    }

    // ---- state (audio thread; tests after the block) ----
    int playStep() const noexcept { return playStep_; } // 0–127 of the current pattern at p0 (the playhead feed)
    // The recorded keys and pads of (scene, pattern) still held, one entry for each note of a step (its longest hold);
    // none unless REC is armed and the transport plays. Returns how many it wrote to `out`.
    int heldNotes(int scene, int pattern, std::span<HeldNote> out) const noexcept;
    bool armed() const noexcept { return armed_; }
    double swingFraction() const noexcept { return swing_ / kStepPpq; } // 0–0.75 step
    float swing() const noexcept { return static_cast<float>(swingFraction()); }
    model::QuantizeUnit recordQuantize() const noexcept { return quantize_; }
    int trackProbability(int scene, int track) const noexcept
    {
        return prob_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    std::uint64_t chanceSkipped() const noexcept { return chanceSkipped_; } // steps that lost their roll
    // The roll of one step: true = it plays. `percent` 0–100; `grid` = its absolute step index since the start.
    static bool chanceWins(std::uint64_t seed, std::uint64_t starts, long long grid, int track, int percent) noexcept;
    float gateSteps(int scene, int track) const noexcept
    {
        return gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    base::StepMask recordedThisPass(int track) const noexcept
    {
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        return suppress_[t] | suppressNext_[t];
    }
    int eventsThisBlock() const noexcept { return pushed_; }
    std::uint64_t routerDropped() const noexcept { return routerDropped_; }
    int pendingOffs() const noexcept { return numOffs_ + stoppedOffs_; }
    std::uint64_t offsForced() const noexcept { return offsForced_; } // Offs sent early because the heap was full
    std::int64_t clock() const noexcept { return clock_; }           // absolute frame of the next block
    struct CaptureCycle
    {
        double nextPpq = 0.0;
        double beats = 0.0;
    };
    // Unswung start of the next cycle and the track's nominal length for LIVE SAMPLING.
    void captureCycles(const BlockContext& ctx, const BlockBuffers::Timing& timing, unsigned tracks,
                       std::array<CaptureCycle, kTracks>& cycles) const noexcept;
    double phaseOrigin() const noexcept { return cur_.origin; }       // POLYMETER: where the current run began (PPQ)
    long long patternPass() const noexcept { return cur_.pass; }
    double runStart() const noexcept { return cur_.runStart; }        // where the current run began to play (PPQ)
    // FOLLOW ACTIONS (FollowPlayer.h, step 5 of this block): from `at`, track t of (scene, pattern) plays the steps of
    // pattern sources[t] of the scene (−1 = its own); the next set replaces any set not yet taken over.
    void setTrackSources(int scene, int pattern, const std::array<std::int8_t, kTracks>& sources, double at) noexcept;
    int trackSource(int track) const noexcept { return src_[static_cast<std::size_t>(track & kTrackMask)] - 1; }
    // The patterns the track can play steps of in this block besides the current one, -1 = none: the one it follows,
    // the one it follows from here on, and the one a switch leaves behind.
    struct SourcePatterns
    {
        int scene = -1, now = -1, next = -1;
    };
    SourcePatterns sourcePatterns(int track) const noexcept
    {
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        return {srcScene_, src_[t] - 1, cutPending_ ? srcNext_[t] - 1 : -1};
    }
    bool hasRun() const noexcept { return hasPrev_; }
    int runScene() const noexcept { return cur_.scene; } // the last block's
    int runPattern() const noexcept { return cur_.pattern; }
    // The scene's GENERATE tracks, and those that play as a DRUM MACHINE.
    unsigned generators(int scene) const noexcept
    {
        const auto s = static_cast<std::size_t>(scene & kSceneMask);
        return unsigned{genEnabled_[s]} | genDrums_[s];
    }
    std::uint16_t drumMachines(int scene) const noexcept
    {
        return genDrums_[static_cast<std::size_t>(scene & kSceneMask)];
    }
    void clearTrackSources() noexcept { clearSources(); } // every track back on its own steps now (song mode, restart)
    void fenceAt(double ppq) noexcept // a follow STOP: nothing of this block from `ppq` on
    {
        fence_ = ppq;
        fenced_ = true;
    }

private:
    static constexpr int kSceneMask = kScenes - 1, kPatternMask = base::kPatterns - 1, kTrackMask = kTracks - 1;

    // The pattern a segment plays: `start` = timing.patternStartPpq, `pass` = that pass's number since the run began,
    // `first` = no earlier pass of this run exists (a step of "pass −1" only fires when it is false).
    struct Where
    {
        int scene = 0, pattern = 0;
        double start = 0.0;
        long long pass = 0;
        bool first = true;
        double origin = 0.0; // POLYMETER: the run's phase origin (own-grid tracks start their loop there)
        double runStart = 0.0; // where the run began to play: a switch's boundary, a start, a locate off its passes
    };
    struct PendingOff
    {
        std::int64_t at = 0; // absolute frame
        std::int32_t noteId = notes::kNoNote;
        std::uint8_t track = 0;
        bool dry = false; // NoteEvent::dry
        bool onGrid = false; // its LENGTH ends at `until`: `at` follows the tempo (retimeOffs)
        double until = 0.0;  // PPQ
        std::int64_t from = 0; // … but not before the chord's last note has started: that one waits in frames
    };

    static double playbackBegin(const BlockContext& ctx) noexcept;
    Where follow(const BlockContext& ctx, const BlockBuffers::Timing& timing) const noexcept;
    void emit(const Where& w, double a, double b, bool current, notes::NoteRouter& router, int frameEnd) noexcept;
    // The step the hit was recorded on, −1 = none.
    int record(int track, int velocity, double hitPpq, const Where& w, bool current,
               std::uint8_t origin = EngineEvent::kOriginLive, RecordPitch pitch = {}) noexcept;
    void holdKey(const notes::NoteEvent& e, int step, const Where& w, double onPpq, bool waitsForStart,
                 RecordPitch pitch) noexcept;
    void push(EngineEvent::Kind kind, int track, int step, int value, int offset48,
              std::uint8_t origin = EngineEvent::kOriginLive, RecordPitch pitch = {}, int scene = -1,
              int pattern = -1, double plays = 0.0, double played = 0.0) noexcept;
    void joinFrozen(const BlockContext&, const BlockBuffers::Timing&, unsigned rejoin) noexcept;
    void startPrints(const PatternData&, unsigned tracks, int frame, double fraction, bool wrap = false) noexcept;
    std::array<PrintStart, 2 * kTracks> printStarts_{}; // at most one join and one downbeat per lane per block
    std::size_t numPrintStarts_ = 0;
    bool ctxReset_ = false;
    int arrivedScene_ = -1;
    std::uint16_t arrivedTracks_ = 0;
    void clearSuppress() noexcept;
    void advancePass(long long pass) noexcept;
    // POLYMETER (SequencerOwnGrid.cpp): the own-grid tracks of a segment, and a hit recorded on one.
    void emitOwn(const Where& w, const PatternData& pd, unsigned sources, double a, double b, bool current,
                 notes::NoteRouter& router, int frameEnd) noexcept;
    int recordOwn(int track, int velocity, double hitPpq, const Where& w, const PatternData& pd, bool current,
                  std::uint8_t origin, RecordPitch pitch) noexcept; // the step recorded, or -1
    bool ownGrid(const PatternData* pd, int track) const noexcept
    {
        return pd != nullptr && (pd->ownGridMask >> (track & kTrackMask) & 1u) != 0;
    }
    // One own-grid track: segments from `base` every `period` quarters (0 = one), none before `firstAt`; `live` = the
    // run's recording state applies (ERASE, "recorded this pass", PAD STARTS SEQ). Returns the earliest time a point it
    // has not finished can sound while nothing changes (Lull), or `a` when it cannot tell.
    double emitGrid(const Where& w, const PatternData& pd, int track, const model::trackloop::Grid& g, double base,
                    double period, double firstAt, double a, double b, bool live, bool dry, notes::NoteRouter& router,
                    int frameEnd) noexcept;
    bool mfxOff(int scene, int pattern, int track) const noexcept // the pattern's MIDI FX OFF for the track (dry steps)
    {
        return (midiFxOff_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)]
                    >> (track & kTrackMask) & 1u) != 0;
    }
    // FOLLOW ACTIONS: track t of segment w plays another pattern's steps; the take-over; back to every track's own.
    bool sourced(const Where& w, int track) const noexcept
    {
        return (srcMask_ >> (track & kTrackMask) & 1u) != 0 && w.scene == srcScene_ && w.pattern == srcPattern_;
    }
    // The MIDI FX SHIFT (PPQ, ≤ 0) of track t's steps in segment w: none when the pattern they come from has its MIDI FX
    // OFF.
    double shiftOf(const Where& w, int track) const noexcept
    {
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        const bool dry = sourced(w, track) ? mfxOff(w.scene, src_[t] - 1, track) : mfxOff(w.scene, w.pattern, track);
        return dry ? 0.0 : early_[t];
    }
    double zeroLockScanEnd(double end, double epsilon, bool hasZeroLocks) const noexcept;
    void queueZeroLockFade(int scene, int track, double at, double from, const notes::LockSet*) noexcept;
    void applyCut() noexcept;
    void clearSources() noexcept;

    GenPerformance performance_{};
    struct ArrangedKit
    {
        GenPerformance::Tracks tracks{};
        KitSteps steps{};
        std::uint32_t revision = 0, arrangement = 0;
        int scene = -1;
    };
    std::array<ArrangedKit, 2> kits_{};
    int arranged_ = -1, lastKit_ = 0; // the one this segment plays, -1 = gen_ as it is
    std::uint32_t kitRevision_ = 0;   // counts the changes of gen_
    std::uint32_t arrangement_ = 0;   // ... and those that arrange a kit anew
    std::uint32_t unarranged_ = 0;    // the scenes whose kit in gen_ is out of date
    struct Surroundings               // what the kit was last arranged for
    {
        const PatternData* pattern = nullptr;
        int scene = -1, index = -1;
        std::uint32_t rows = 0, kit = 0;
        bool operator==(const Surroundings&) const = default;
    } around_{};
    void arrangeAround(const Where&, const PatternData&) noexcept;
    const GenPerformance::Tracks& arrangedGenerators(int scene) const noexcept
    {
        return arranged_ < 0 ? gen_[static_cast<std::size_t>(scene)]
                             : kits_[static_cast<std::size_t>(arranged_)].tracks;
    }
    const GenPerformance::Tracks& playingGenerators(int scene) const noexcept
    {
        return performance_.active ? performance_.live : arrangedGenerators(scene);
    }
    // Counts what playingGenerators() can play: while it stands, every track's settings are the ones last seen.
    std::uint32_t genRevision_ = 1;
    struct GenSource
    {
        std::uint32_t kit = 0, performance = 0;
        int scene = -1, arranged = -1;
        bool operator==(const GenSource&) const = default;
    } genSource_{};
    void followGenerators(int scene) noexcept
    {
        const GenSource now{kitRevision_, performance_.revision, scene, arranged_};
        if (now == genSource_)
            return;
        genSource_ = now;
        ++genRevision_;
    }
    // Most blocks fall between two steps. A segment that goes on from the last one with nothing changed has nothing to
    // do in the step loop before `until`, the earliest time a point it has not finished can sound. Any change of what
    // plays, or a segment that starts somewhere else, looks at every point again.
    struct Lull
    {
        struct Playing
        {
            const PatternData* pattern = nullptr;
            double start = 0.0, runStart = 0.0, origin = 0.0;
            std::uint32_t rows = 0, generators = 0, epoch = 0;
            int scene = -1, index = -1;
            bool first = false, current = false;
            bool operator==(const Playing&) const = default;
        };
        struct Row // a step of the grid, and the tracks that are through with it
        {
            int step = std::numeric_limits<int>::min();
            unsigned done = 0;
        };
        Playing playing{};
        double end = 0.0, until = 0.0;
        std::array<double, kTracks> ownUntil{}; // the same for each track on its own grid
        std::array<Row, 16> rows{};              // lint-ok: more steps than a segment looks at, a power of two
        // The tracks whose decision for step `next`, and whose place in the kit on the step after it, are still to be
        // worked out: one a block, so they do not all fall into the block that plays the step.
        int next = 0;
        unsigned decide = 0, place = 0;
        bool holds = false;  // this segment and the next can use it
        bool goesOn = false; // this segment goes on from the last one
        Row& row(int step) noexcept
        {
            auto& r = rows[static_cast<std::size_t>(step) % rows.size()];
            if (r.step != step)
                r = {step, 0};
            return r;
        }
    } lull_{};
    std::uint32_t installs_ = 0;
    std::array<std::array<std::uint32_t, base::kPatterns>, kScenes> installedAt_{};
    std::uint32_t rowRevision_ = 0; // counts the changes of patterns, track sources, SWING and OFF SET
    void workAhead(const Where&, const PatternData&, unsigned tracks) noexcept;
    void replayBar(const Where&, double, double, notes::NoteRouter&, int) noexcept;
    struct GenStep;
    static constexpr double kNever = -1.0e300;
    // GENERATE's decision for a grid point of a GENERATE track, made before the block places its note (DRIFT and
    // GROOVE can time it off the point) and kept until the point sounds. GenStep says how to place it.
    GenStep& keptStep(std::size_t track, GenClock clock) noexcept;
    GenStep& genStep(const GenSpec& spec, bool stored, int phase, int span, GenClock clock, int track) noexcept;
    bool finishGenerated(const Where&, const PatternData&, const notes::NoteRouter&, const GenStep&,
                         GenDecision, StepCell&, int track, double gridPpq, bool swung) noexcept;
    struct RollCache
    {
        const PatternData* pattern = nullptr;
        GenClock clock {};
        int phase = 0, span = 0;
        RollRow row {};
    } rollCache_;
    // The point's time came in this block (decision `d`): it never sounds again this run. A GROOVE hit it plays is
    // remembered by its tick.
    void markHeard(GenStep& m, const GenSpec& spec, const GenDecision& d, int track) noexcept;
    // A point whose step has come while its note is still ahead, at `at` (decision `d`). Until it sounds, if it was
    // timed off its grid point, the step loop keeps looking around the block for its track: a knob may move it back
    // before a later block.
    void markAhead(GenStep& m, const GenDecision& d, int track, double at) noexcept;
    // Tracks with such a point (genAhead_), refreshed once a block.
    unsigned genPending() noexcept;
    // The decision as it sounds: a GROOVE hit already heard at this tick (before the loop changed) is not heard again.
    // `rest` holds the answer when it differs from the point's own.
    const GenDecision& heardDecision(const GenStep& m, const GenSpec& spec, bool stored, int track,
                                     GenDecision& rest) const noexcept;
    static constexpr GenDecision kNoDecision{};
    static void dressStep(StepCell& cell, const GenSpec& spec, const GenDecision& d) noexcept;
    static float gateOf(float trackGate, const notes::LockSet* locks) noexcept;
    // Whether a SAMPLE step ends at its LENGTH, a chord's or a recorded pad's (STRUM marks them), and that length.
    static bool gatesSample(const notes::NoteEvent& e, model::TrackType type, float& steps) noexcept;
    static double gatePpq(float steps, double swingDelay) noexcept; // a gate from its swung start, in quarter notes
    std::int32_t framesForGate(float steps, double swingDelay = 0.0) const noexcept; // rounded down, at least 1
    bool conditionMet(const Where& w, int track, const notes::LockSet* locks, double gridPpq) const noexcept;
    bool stepWins(int scene, int track, const PatternData& pattern, const notes::LockSet* locks,
                  double gridPpq, double gridUnit) const noexcept;
    // Pending Offs (min-heap on `at`).
    void flushOffs(notes::NoteRouter& router, std::int64_t until, bool all) noexcept;
    void drainStopped(notes::NoteRouter& router) noexcept;
    bool pushOff(int track, std::int32_t noteId, int frame, notes::NoteRouter& router, bool dry) noexcept;
    void schedule(PendingOff, notes::NoteRouter& router) noexcept;
    bool forceOff(notes::NoteRouter& router) noexcept;
    void retimeOffs(double p0, bool located) noexcept;
    void heapPush(const PendingOff&) noexcept;
    PendingOff heapPop() noexcept;

    EventSink* events_ = nullptr;
    const mod::LfoStage* stepLfos_ = nullptr;
    DrumMachines* drumMachines_ = nullptr; // DRUM MACHINE: the kits beside this sequencer
    int lfoTrack_ = -1; // a kit's sequencer: the track whose drums it plays, and whose LFO moves them. -1 = none
    std::uint8_t restingNotes(int scene, int track, const GenSpec& spec, const GenDecision* d, bool stored,
                              GenClock clock, const notes::LockSet* locks) const noexcept;
    void rememberHit(const Where& w, const GenSpec& spec, double at, const notes::NoteEvent& e, int step, float gate,
                     const GenNotes* sung = nullptr) noexcept; // for CATCH BAR
    // What a pattern has on a step, for sungAt. `swung`: how late SWING plays it, in steps of the track.
    static GridStep gridStep(const PatternData& pd, int step, int track, GenClock clock, int phase, int trackOffset,
                             double swung) noexcept
    {
        const auto& cell = pd.cells[static_cast<std::size_t>(step)][static_cast<std::size_t>(track)];
        const bool stored = (pd.stepTracks[static_cast<std::size_t>(step)] >> track & 1u) != 0;
        const int own = cell.ownOffset() ? cell.offset48 - trackOffset : 0;
        return {clock, phase, stored, pd.hasNote(step, track), swung + stepsOf(own, clock.stride)};
    }
    // NOTES: what a melodic part's stroke at the point plays, and how long in sixteenths. Its grid steps are `step`
    // quarter notes long, and at(i) is the one `i` points on (sungAt). No notes: the step plays its own.
    template <class At>
    GenNotes notesFor(const GenSpec& spec, const GenDecision& d, const notes::NoteEvent& e, model::TrackType type,
                      int span, GenClock clock, double step, bool forward, const At& at) const noexcept
    {
        if (! playsLine(spec, d, at(0).noted) || e.kind == notes::NoteKind::LockOnly || ! model::playsSteps(type))
            return {};
        const auto sing = [&](const GenSpec& as)
        { return sungOn(as, d, sliced(e.locks), span, seed_, starts_, forward, at); };
        GenNotes sung;
        if (! performance_.filling && performance_.fill >= 0 && performance_.fill == barOf(clock))
        {
            auto fills = spec; // FILL starts with its bar, and this block reaches over the bar line
            fills.fillBar = true;
            sung = sing(fills);
        }
        else
            sung = sing(spec);
        sung.length = static_cast<float>(static_cast<double>(sung.length) * (step / kStepPpq));
        return sung;
    }
    LentNotes lentNotes_;
    int lfoTrack(int track) const noexcept { return lfoTrack_ < 0 ? track : lfoTrack_; }
    bool starting_ = false;
    std::array<std::array<const PatternData*, base::kPatterns>, kScenes> patterns_ {};
    std::array<std::array<std::int8_t, kTracks>, kScenes> trackOffset_ {};
    std::array<std::array<float, kTracks>, kScenes> gate_ {};
    std::array<bool, kScenes> stockMidiGateTiming_ {};
    std::array<std::array<std::uint8_t, kTracks>, kScenes> condition_ {};
    std::array<std::array<std::uint8_t, kTracks>, kScenes> prob_ {}; // seq.probability (filled with 100)
    std::array<std::array<GenSpec, kTracks>, kScenes> gen_ {};
    std::array<std::uint16_t, kScenes> offsetTracks_ {}; // tracks with a nonzero track OFF SET
    std::array<std::uint16_t, kScenes> kitVoices_ {}; // active roles that can supply bare notes
    std::array<std::uint16_t, kScenes> genEnabled_{}; // includes GATE for CATCH BAR
    std::array<std::uint16_t, kScenes> genVoice_ {}; // bit t: GENERATE can sound with no stored trigger (PLAY, ADD)
    std::array<std::uint16_t, kScenes> genMine_{};   // bit t: GENERATE plays around the pattern's steps
    std::array<std::uint16_t, kScenes> genOffGrid_ {}; // bit t: DRIFT or GROOVE can time a note off its step
    std::array<std::uint16_t, kScenes> genDrums_{};    // bit t: a DRUM MACHINE, whose kit DrumMachine.h plays
    std::array<std::uint16_t, kScenes> genRests_{};    // ... whose written notes rest (GenSpec::playsWritten)
    // A written note of a DRUM MACHINE that rests: the kit plays there instead. PARAM steps still set their locks, and
    // a pattern that holds the printed kit plays it.
    bool restsWritten(int scene, const PatternData& pd, int track, notes::NoteKind kind) const noexcept
    {
        return (genRests_[static_cast<std::size_t>(scene)] & ~static_cast<unsigned>(pd.frozenGenerators)) >> track &
                   1u &&
               kind != notes::NoteKind::LockOnly;
    }
    std::uint64_t seed_ = 0, starts_ = 0, chanceSkipped_ = 0;
    double swing_ = 0.0; // in PPQ
    std::uint8_t swingPercent_ = 0; // as set
    std::array<std::array<std::uint16_t, base::kPatterns>, kScenes> midiFxOff_ {}; // MIDI FX OFF per pattern
    std::array<double, kTracks> stretch_ {};
    unsigned stretched_ = 0;
    unsigned stretchMask(const Where& w) const noexcept
    {
        return stretched_ & ~static_cast<unsigned>(midiFxOff_[static_cast<std::size_t>(w.scene)][static_cast<std::size_t>(w.pattern)]);
    }
    model::trackloop::Grid rateGrid(model::trackloop::Grid g, std::size_t t, int scene, int pat) const noexcept
    {
        if ((stretched_ & (1u << t)) && !mfxOff(scene, pat, static_cast<int>(t)))
        {
            g.independent = true;
            g.step *= stretch_[t];
            g.points = model::trackloop::pointsIn(g.period, g.step);
        }
        return g;
    }
    std::array<double, kTracks> early_ {}; // negative MIDI FX SHIFT per track, PPQ (≤ 0)
    std::uint32_t earlyTracks_ = 0; // bit t: early_[t] < 0
    std::uint16_t aheadTracks_ = 0; // tracks with steps already decided past the last segment end
    // A SHIFT that moves while the track plays: per track, the time without SHIFT (grid + OFF SET) up to which its steps
    // were sounded or passed over (decided_), carried to the next segment of the same pattern that continues it. A
    // segment [a, b) takes the steps from there to b minus its SHIFT, so each step is taken once: a SHIFT moved toward 0
    // waits for the steps it already sounded early, and one moved earlier sounds the steps it moved before a at a. A
    // segment that does not continue the last one (a start, a locate, another pattern, another track source) begins at
    // a minus its SHIFT, as a steady SHIFT always does. segFrom_ is only valid for the tracks in segMoved_,
    // where the start differs from a minus SHIFT. Other tracks use the exact [a, b) test of the shifted time.
    std::array<double, kTracks> decided_ {}, segFrom_ {};
    std::array<std::uint8_t, kTracks> decidedSrc_ {};
    std::uint16_t segMoved_ = 0;
    double decidedEnd_ = 0.0;
    int decidedScene_ = -1, decidedPattern_ = -1;
    bool decidedValid_ = false;
    double sampleRate_ = base::kEngineRate;
    model::QuantizeUnit quantize_ = model::QuantizeUnit::Step; // PAD QUANTIZE default 1/16 (SEQ-042)
    bool armed_ = false, padStarts_ = false, startRequest_ = false;
    std::uint16_t erase_ = 0;
    // "Recorded this pass": bit s = step s of the track must not sound again — for grid pass supBase_ (suppress_) and
    // the one after it (suppressNext_: a hit quantised onto the next pass's step 1).
    std::array<base::StepMask, kTracks> suppress_ {}, suppressNext_ {};
    long long supBase_ = 0;
    // POLYMETER: an own-grid track's "recorded this pass" points (their grid times; bit i of `used` = slot i holds one),
    // and PAD STARTS SEQ's "the run's first point" (bit t of ownFirst_). A recorded point waits until it plays: at most
    // its track's OFF SET (+1 step) and SWING (0.75 of a grid step) past the hit, plus half a grid step for the snap,
    // so on the finest grid (1/32) up to (0.25 + 0.094 + 0.0625) / 0.125 → 4 recorded points can wait at once.
    static constexpr int kOwnWaiting = 4; // lint-ok: see above
    struct OwnSuppress
    {
        std::array<double, kOwnWaiting> at {};
        std::uint8_t used = 0;
    };
    std::array<OwnSuppress, kTracks> ownSuppress_ {};
    std::uint16_t ownFirst_ = 0;
    bool suppressed_ = true; // something of the above may be set (or supBase_ moved): clearSuppress has work
    // FOLLOW ACTIONS: per track its source pattern + 1 (0 = its own steps) for srcScene_ / srcPattern_, where it took
    // over, the next set (from cutAt_), and a STOP's fence.
    std::array<std::uint8_t, kTracks> src_ {}, srcNext_ {};
    std::array<double, kTracks> srcOrigin_ {};
    std::uint16_t srcMask_ = 0;
    int srcScene_ = -1, srcPattern_ = -1;
    double cutAt_ = 0.0, fence_ = 0.0;
    bool cutPending_ = false, fenced_ = false;

    // The block being processed (collect → onLiveHit, same block).
    bool playing_ = false, preCount_ = false, hasPrev_ = false, boundary_ = false;
    int boundaryFrame_ = 0, firstFrame_ = 0; // start block: no step before the transport edge
    Top top_ {};
    void markTop(int frame, double ppq, bool wrap, bool midPass = false) noexcept
    {
        if (top_.frame < 0 || frame < top_.frame)
            top_ = {frame, ppq, wrap, midPass};
    }
    double p0_ = 0.0, ppf_ = 0.0, p1_ = 0.0, zeroLockUntil_ = 0.0;
    int zeroFadeFrames_ = 44;
    std::array<ZeroLockFade, notes::NoteRouter::kMaxEvents> zeroFades_ {};
    std::array<base::ClipBlock, base::kTracks> clips_ {};
    unsigned clipTracks_ = 0, previousClips_ = 0;
    std::size_t numZeroFades_ = 0;
    std::int64_t blockStart_ = 0, clock_ = 0; // absolute frames of this block / the next one
    Where cur_ {}, prev_ {};
    Where older_ {};          // the run before the current one (a pattern switch): where a hit heard before it goes
    bool hasOlder_ = false;
    int playStep_ = 0, pushed_ = 0;
    std::uint64_t routerDropped_ = 0, offsForced_ = 0;

    notes::NoteEvent blankStep_ {}; // what emit() starts each step's event from; never written
    std::array<PendingOff, kMaxPendingOffs + kSpareOffs> offs_ {};
    int numOffs_ = 0, stoppedOffs_ = 0; // live heap at the front, releases still owed after STOP at the back
    double offsPpf_ = 0.0, offsPpq_ = 0.0; // the tempo their frames are at, and where the next block starts by it

    // Recorded MIDI IN keys still held (key length), at most as many as the router pairs.
    struct HeldKey
    {
        std::int32_t noteId = notes::kNoNote; // kNoNote = free
        double onPpq = 0.0;
        std::uint8_t track = 0, step = 0;
        std::int8_t scene = 0, pattern = 0;
        bool waitsForStart = false; // recorded while stopped: measured from the first played block
        std::uint8_t origin = EngineEvent::kOriginMidi; // a MIDI IN key's, or a pad's (kOriginLive)
        RecordPitch pitch {};
    };
    std::array<HeldKey, notes::NoteRouter::kMaxHeldMidi> heldKeys_ {};
    bool keysWait_ = false; // one of them may wait for the start

    // Keep the optional RANDOM history out of the data used on every block.
    std::array<RandomHalf, kTracks> randomHalf_{};
    std::array<KitMemory, kTracks> kitMemory_{};
    // GENERATE decides every grid point of a GENERATE track before the block places its note, so every block the note
    // could reach asks for it again. Keep the last few per track, one per grid point (more than a block's window
    // holds), so each point is decided once. A point is decided again while a knob changes its settings, until it
    // sounds: then it is `heard`, and no later change can place it a second time.
    struct GenStep
    {
        GenClock clock {};
        std::uint64_t seed = 0, starts = 0;
        std::uint32_t epoch = 0, version = 0; // genEpoch_, and the settings it was decided with (KitMemory::follow)
        int phase = -1, span = 0;             // phase −1: empty
        double due = kNever; // when it was to sound as a block last saw it still to come (PPQ)
        bool stored = false;
        bool off = false;   // still to come, timed off its grid point (DRIFT, GROOVE)
        bool heard = false; // the point's time came: it sounded, or was passed over, in this run
        GenDecision decision {};
    };
    static constexpr int kGenSteps = 16; // a power of two
    std::array<std::array<GenStep, kGenSteps>, kTracks> genSteps_ {};
    // The GROOVE hits heard, by tick, so a point decided anew after its loop changed does not play twice.
    struct HeardSources
    {
        std::array<long long, kGenSteps> tick {};
        long long latest = 0;
        std::uint32_t epoch = 0;
        std::uint8_t count = 0, next = 0;
        bool has(long long t) const noexcept
        {
            if (count == 0 || t > latest)
                return false; // nearly always: a point comes after the ones that sounded
            for (int i = 0; i < count; ++i)
                if (tick[static_cast<std::size_t>(i)] == t)
                    return true;
            return false;
        }
    };
    std::array<HeardSources, kTracks> heardSources_ {};
    // A new run, a locate or a pattern change: the same grid ticks can come round again, so the decisions kept so far
    // no longer apply.
    std::uint32_t genEpoch_ = 1;
    // The tempo FREE RATE's period was last worked out at (GenSpec::freeSteps): it follows the transport's tempo, and
    // only a change past 0.2 % re-times FREE tracks, so a clock-followed tempo's jitter doesn't re-decide every block.
    double genBpm_ = 120.0;
    void retimeFree(double bpm) noexcept;
    std::uint16_t genAhead_ = 0; // bit t: track t may have a point seen ahead, off its grid point, not yet sounded
    std::uint16_t genPending_ = 0; // genAhead_ as this block began (genPending)
    std::uint16_t genPassed_ = 0;  // the tracks of which a point sounded or was replaced since then
};
} // namespace engine::seq
