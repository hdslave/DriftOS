// The engine-facing actions of the physical UI (plan §3, §12.3): what a pad, a transport key, a mode key or a
// performance chord does to the engine and the document, independent of the device that produced it. The surface
// (src/surface: input router, pad modes, key chords) decides *which* action an event is; this class performs it:
//
//   pads        padPress / padRelease → EngineBridge::postNote (a LiveNote with the pad; the engine's NoteRouter routes
//               it by the pad state below, PAD-001), the velocity through the PAD CURVE (domain/VelocityCurve); with
//               direct pads the panel's fast path (domain/PadTriggers) posted the note and these only report it
//   pad state   setPadMode / setSelected / setShift → the engine's ControlIds (the router needs them for its routing)
//   transport   PLAY: Stopped → Play (with the PRE-COUNT bars while REC is armed, SEQ-044), Playing → Pause(1) (the
//               engine fades looping voices, as the stock unit's pause does: they stay silent after CONTINUE until a
//               new hit), Paused → Continue, pre-count → Stop(0) (step 1); STOP: running → Stop(1) (step 1; the engine
//               also fades looping voices unless FIRST PRESS CUTS LOOPS is off, and stops REPEAT unless FIRST PRESS
//               CUTS REPEAT is off), Stopped → HardStop (every voice, FX tail and REPEAT cut); with FIRST PRESS CUTS
//               ALL (setStopCutsAll) every press is the HardStop. GATE PLAY (gateStart / gateEnd): PLAY pressed while
//               STOP is held plays from step 1. PLAY let go first cuts the cue (HardStop); STOP let go first latches
//               it.
//               REC toggles the record arm (ControlId::RecordArm). TAP → the project tempo through the bus (SYN-003);
//               NUDGE −1 / +1 while held (ControlId::Nudge); ERASE held for a track (SEQ-046)
//   strip       MODE cycles PITCH → REPEAT → USER1 → USER2 and cancels HOLD (RIB-001/005), HOLD toggles, the strip's
//               touch / move / release → the engine's ribbon (ControlId::Ribbon*); STRIP ACTS ON (ribbon.applyTo);
//               the LED mask the lamps show (model::ribbon::ledMask, RIB-006). MAIN VOLUME → ControlId::MainKnob
//   follow      observe(feed) once per frame: a start / stop by someone else (MIDI, project open) is adopted once the
//               engine had time to report the last command (kSettleBlocks); the requested scene / pattern is pending
//               until the engine reports it current
//   edits       mutes / solos (the MIXER's track.mute / track.solo, undoable), SHIFT + pad in MUTE mode (mute the
//               others / unmute all, one undo step, A p.89), PATTERN + pad (clear that track's triggers, A p.23), the
//               pattern length (SHIFT + PATTERN, SCN-011), step entry (a step key on the selected track, SEQ-040),
//               undo / redo, SHIFT + REC (undo the last recording pass, A p.23 / p.89)
//   mute latch  (freesp16) armMutes(scene, picked): while the sequencer plays, the picked tracks are armed — a muted
//               one to unmute, the others to mute; a track armed before keeps its action — and the engine changes them
//               at the end of the playing pass (engine/seq/ScenePatternSwitcher.h); stopped (or without an engine)
//               they change at once (one "MUTE" undo step). Picking nothing disarms all. onEngineEvent takes the
//               engine's MuteLatch events: the landed mutes into the model (one "MUTE" undo step), a cancel (STOP)
//               forgets them
//   scenes      requestPattern(scene, pattern) → the switcher's request (queued to PATTERN QUANTIZE; the current one
//               again cancels, SCN-020/021). setChain(scene, patterns) → a pattern chain (engine/seq/ChainPlan.h:
//               those patterns in that order, looping) that starts on the first one, requested with it unless this
//               scene's chain already starts there and is at one of them (a chain that grows plays on); clearChain()
//               ends it;
//               chainNext(scene, pattern) → SHIFT + a pattern key: that pattern next, the chain kept;
//               observeChain(feed) forgets a chain the engine ended (another scene, a switch it did not ask for,
//               a project open, song mode)
//   queries     what the lamps and the pad modes need of the model (colours, mutes, content), so the surface never
//               includes the model
//
// Without an engine (bridge null: no audio device, tests) the document edits still work and nothing is posted.
// Message thread only.
#pragma once

#include "domain/ScalePads.h"
#include "domain/VelocityCurve.h"
#include "model/BarMode.h"
#include "model/MuteLayers.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace edit
{
class CommandBus;
}
namespace engine
{
struct EngineEvent;
}
namespace engine::bridge
{
class EngineBridge;
}
namespace model::musictime
{
class TapTempo;
}

namespace domain
{
namespace scenes
{
class Clipboard;
}

// = engine::notes::PadMode (checked in Performer.cpp). PLAY = no mode key lit.
enum class PadMode : std::uint8_t { Play, Track, Mute, Slice, Scale };

enum class TransportState : std::uint8_t { Stopped, Playing, Paused, PreCount };

// What a pad lamp shows of a track (the lamp ladder, surface/LampRules).
struct TrackLook
{
    int colour = 0;            // the track colour 0–15
    bool muted = false, soloed = false;
    bool hasContent = false;   // a sample, or a track type that needs none (THRU, MIDI, AS-1, PLUGIN)
    bool noteTrack = false;    // MIDI / AS-1 / PLUGIN: no SLICE mode (manual p.49)
};

// Something else that the touch strip works while it says so (a deck: app/DeckHost).
class StripTaker
{
public:
    // The strip was touched, moved or let go. False: it is the ribbon's.
    virtual bool stripMoved(int position, bool contact) = 0;
    virtual int stripPlace() const = 0; // the place its lights show, 0…127; −1: the ribbon has the strip

protected:
    ~StripTaker() = default;
};

class Performer
{
public:
    // Blocks the engine needs to report a command in its feed before observe() trusts the feed again (≈ 46 ms).
    static constexpr std::uint64_t kSettleBlocks = 32;

    Performer(edit::CommandBus& bus, engine::bridge::EngineBridge* bridge);
    ~Performer();
    Performer(const Performer&) = delete;
    Performer& operator= (const Performer&) = delete;

    edit::CommandBus& bus() noexcept { return bus_; }
    const edit::CommandBus& bus() const noexcept { return bus_; }

    // ---- pads ----
    void setFeel(const PadFeel& feel) noexcept { feel_ = feel; }
    const PadFeel& feel() const noexcept { return feel_; }
    // AFTERTOUCH FEEL (SENSITIVITY, CURVE, THRESHOLD): shapes every pad pressure padPressure() posts.
    void setPressureFeel(const PressureFeel& feel) noexcept;
    const PressureFeel& pressureFeel() const noexcept { return pressureFeel_; }
    // The velocity posted (0 = nothing: no hit, or the queue was full). With direct pads the velocity the fast path
    // posted, nothing is posted here.
    int padPress(int pad, int rawVelocity) noexcept;
    void padPressure(int pad, int pressure) noexcept;
    void padRelease(int pad) noexcept;
    void setPadMode(PadMode m) noexcept;
    void setSelected(int track) noexcept;
    void setShift(bool held) noexcept;
    NoteKeeper keepsNote; // which notes of a held step stay with the pads' (setStepPitches)
    PadMode padMode() const noexcept { return mode_; }
    // The pads' fast path (domain/PadTriggers) played this pad already: padPress / padRelease post nothing.
    void setDirectPads(bool on) noexcept { direct_ = on; }
    bool directPads() const noexcept { return direct_; }
    // Suppress new pad notes when the surface uses the pads for PATTERN or a screen captures them.
    void setPadsSilent(bool silent) noexcept;
    bool padsSilent() const noexcept { return silent_; }
    // A held step takes what the SLICE or SCALE pads play: they sound, and REC does not write them at the playhead as
    // well. The engine decides when a pad is struck: on the fast path a press just before this call still has the old
    // state.
    void setPadsToStep(bool on) noexcept;
    // The engine takes the pad mode and the silence in one message. While a hold is open, setPadMode and setPadsSilent
    // only note the change and the last release posts the pair once: the surface holds it while it works out both
    // for one event, so the engine never applies a new mode with the old silence (a TRACK mode that sounds on its way
    // to TRACK MODE SILENT, if the audio thread drained the queue between two messages or the second did not fit).
    void holdPadState() noexcept { ++padStateHolds_; }
    void releasePadState() noexcept;
    int selected() const noexcept { return selected_; }
    // In SCALE mode the pad hit last on the selected track (with the pads held at that moment: a chord) gives its pitch
    // to the FULL or HALF steps entered there. Each track of each scene keeps its own, through other pad modes, tracks and
    // scenes, until a screen (Chord Lock) takes a pad there or the project changes. Without one, a step of a DRUM MAP
    // track whose NOTE is not a drum of the map takes pad 1's drum.
    PadPitches entryPitches(int scene, int track) const;
    // SCALE pad `pad` was hit while steps are held: they take its pitch, with those of the pads still held
    // (setStepPitches). False for a pad without a pitch: a DRUM MAP's that is OFF.
    bool padToSteps(int pad, const HeldSteps& held, int entry);
    void forgetPads() noexcept { played_[playedAt(currentScene(), selected_)].clear(); } // the selected track's
    // The track's steps can hold the pitch of a SCALE pad (not THRU, not a frozen plug-in).
    bool stepsTakePitch(int scene, int track) const noexcept;
    // LINK PADS (the feed, once per UI frame): the notes the strip's arpeggiator gives the SCALE pads of a track in
    // place of SET SCALE's; track −1 = none.
    void observeLinkedPads(int track, const std::array<std::uint8_t, base::kPads>& keys) noexcept;
    // The feed's tracks whose plug-in adds TRANSPOSE itself, in the playing scene (PadPitches::ownTranspose).
    void observeOwnTranspose(std::uint16_t tracks) noexcept { ownTranspose_ = tracks; }

    // ---- transport ----
    // OPEN holds one PLAY until the replacement has reached the engine. STOP clears the request.
    void beginProjectOpen() noexcept;
    void endProjectOpen(bool ready);
    void play();
    void stop();
    // GATE PLAY (the DJS-1000's STOP/GATE, played like a CDJ's CUE): the surface calls gateStart for a PLAY press while
    // STOP is held, then gateEnd when that PLAY is let go, or latchGate when STOP is let go before it: the song plays
    // on and PLAY's release does nothing. From Stopped, gateStart plays from step 1 at once (no
    // count-in, REC armed or not) and returns true; otherwise it does nothing and returns false, and the press is an
    // ordinary PLAY. gateEnd is the HardStop (back to step 1; every voice, FX tail, REPEAT and plug-in note is cut at
    // once, so the cue ends sharply; HardStop(1): a held XY effect stays on), also when the run stopped by itself
    // while PLAY was held; it does nothing if another PLAY or STOP ended the gate, or the feed showed a run started
    // elsewhere after such a stop.
    bool gateStart();
    void gateEnd();
    void latchGate() noexcept { gating_ = false; }
    bool gating() const noexcept { return gating_; }
    void toggleRecArm();
    void setPreCountBars(int bars) noexcept { preCount_ = bars < 0 ? 0 : (bars > 2 ? 2 : bars); }
    void setStopCutsAll(bool on) noexcept { stopCutsAll_ = on; } // FIRST PRESS CUTS ALL (UTILITY › PLAYBACK)
    bool stopCutsAll() const noexcept { return stopCutsAll_; }
    TransportState transport() const noexcept { return state_; }
    bool playing() const noexcept { return state_ == TransportState::Playing; }
    bool recArmed() const noexcept { return recArmed_; }
    // TAP (SYN-003): from the second tap the project tempo follows. Returns the BPM set, if any.
    std::optional<double> tap(double nowMs);
    void nudge(int direction, bool held) noexcept;
    int nudging() const noexcept { return nudge_; }
    void erase(int track, bool held) noexcept;

    // Once per UI frame with the engine's feed (blocks = 0: no engine block yet, nothing is adopted).
    void observe(bool playing, int scene, int pattern, std::uint64_t blocks) noexcept;
    // The switch the engine has queued (feed.pendingScene / pendingPattern, -1 none), after observe(): adopted once
    // settled, so a switch queued elsewhere (SCENE MANAGER, MIDI, the arranger) flashes the lamps too.
    void observeQueued(int scene, int pattern) noexcept;

    // ---- touch strip, MAIN VOLUME ----
    void setStripMode(int mode) noexcept;
    void nextStripMode() noexcept;
    void toggleScratchMode() noexcept;
    void toggleStripHold() noexcept;
    void strip(int position, bool contact) noexcept; // position 0…127 (bottom → top)
    void setStripTaker(StripTaker* taker) noexcept { stripTaker_ = taker; } // null: none
    bool stripTaken() const noexcept { return stripTaker_ != nullptr && stripTaker_->stripPlace() >= 0; }
    void setStripApplyTo(int applyTo) noexcept;      // model::ribbon::ApplyTo; posted when it changes
    void setStripRepeatZones(int zones) noexcept;   // panel LEDs; UtilitySync sends the setting to the engine
    void setMainVolume(int value) noexcept;          // 0–1023: PHONES + OUT 3–8 level, the MAIN gate
    int stripMode() const noexcept { return stripMode_; } // model::ribbon::Mode: 0 PITCH … 4 SCRATCH
    bool stripScratch() const noexcept;
    bool stripHold() const noexcept { return stripHold_; }
    bool stripTouched() const noexcept { return stripContact_; }
    int stripPosition() const noexcept; // the position shown: touched, or latched under HOLD; −1 = none
    std::uint8_t stripLeds() const noexcept;

    // ---- scenes and patterns ----
    void requestPattern(int scene, int pattern);
    int currentScene() const noexcept;
    int currentPattern() const noexcept;
    int pendingScene() const noexcept { return pendingScene_; }     // −1 = none
    int pendingPattern() const noexcept { return pendingPattern_; } // −1 = none
    void setChain(int scene, std::span<const std::uint8_t> patterns); // 0-based, in play order
    void clearChain();
    void chainNext(int scene, int pattern); // SHIFT + a pattern key: the chain plays it next (inside: on from it)
    bool hasChain() const noexcept { return chainSet_ != 0; }
    int chainScene() const noexcept { return chainScene_; } // −1 none
    bool chained(int scene, int pattern) const noexcept // the pattern is part of the chain
    {
        return scene == chainScene_ && pattern >= 0 && pattern < base::kPatterns && (chainSet_ >> pattern & 1u) != 0;
    }
    bool chainNextIs(int scene, int pattern) const noexcept // chainNext's pattern, not yet playing
    {
        return hasChain() && scene == chainScene_ && pattern == chainNext_;
    }
    // Once per UI frame with the feed's chainActive and chainNext, after observe().
    void observeChain(bool active, int next) noexcept;

    // ---- edits (true = the document changed) ----
    bool toggleMute(int scene, int track);
    bool toggleSolo(int scene, int track);
    // MUTE / SOLO MEMORY (model/MuteLayers.h): the layer mute and solo edits write, the playing pattern's or the
    // tracks' own. Without the UTILITY setting: SCENE, the tracks' own (what this class always did).
    void setMuteMemory(model::mutes::Memory m) noexcept { memory_ = m; }
    model::mutes::Memory muteMemory() const noexcept { return memory_; }
    // BAR MODE (model/BarMode.h): 4 BARS shows and edits every pattern as at most its first 64 steps (patternLength,
    // the LENGTH keys); a longer stored LENGTH is kept. Without the UTILITY setting: 8 BARS.
    void setBarMode(model::BarMode m) noexcept { barMode_ = m; }
    model::BarMode barMode() const noexcept { return barMode_; }
    int maxPatternSteps() const noexcept { return model::maxSteps(barMode_); }
    // Mute latch: `picked` bit t = track t. True = something was armed, disarmed or changed.
    bool armMutes(int scene, std::uint16_t picked);
    std::uint16_t armedToMute() const noexcept { return armMute_; }
    std::uint16_t armedToUnmute() const noexcept { return armUnmute_; }
    bool muteArmed() const noexcept { return (armMute_ | armUnmute_) != 0; }
    // The engine's MuteLatch events (true = it was one: consumed); other kinds are left alone.
    bool onEngineEvent(const engine::EngineEvent& e);
    // An arm was canceled (picked nothing, or STOP) since the last call: the app shows it once.
    bool takeArmCanceled() noexcept
    {
        const bool c = armCanceled_;
        armCanceled_ = false;
        return c;
    }
    bool muteOthers(int scene, int track); // every other track muted already: unmute all
    bool clearTriggers(int scene, int pattern, int track);
    bool setPatternLength(int scene, int pattern, int steps);
    // POLYMETER (TRACK LENGTH mode): the track's loop [start, start + steps) in the pattern (domain/StepEdits.h).
    bool setTrackLoop(int scene, int pattern, int track, int start, int steps);
    bool toggleStep(int scene, int pattern, int track, int step);
    // slice >= 0: a new FULL trigger of a SAMPLE track plays that slice.
    bool setStepTrigger(int scene, int pattern, int track, int step, bool on, int entry, int slice = -1);
    // The first step pressed under SHIFT is the source for every subsequent press until SHIFT is released.
    void copyOrPasteStep(int scene, int pattern, int track, int step);
    struct StepCopyStatus
    {
        int source = 0, destination = 0; // pattern steps, 1-based. Zero means none.
    };
    StepCopyStatus stepCopyStatus() const noexcept;
    void setStepTrig(int trig) noexcept { stepTrig_ = trig; } // the TRIGGER TYPE step entry writes (1 FULL, 2 HALF)
    bool undo();
    bool redo();
    bool undoRecordingPass();

    // ---- queries ----
    TrackLook track(int scene, int track) const noexcept;
    bool anySolo(int scene) const noexcept;
    std::uint16_t patternContent(int scene) const noexcept; // bit p = pattern p has a trigger
    bool sceneHasContent(int scene) const noexcept;
    int patternLength(int scene, int pattern) const noexcept;
    // POLYMETER: the loop the track plays (first step 0-based, steps; the whole pattern when it has none of its own).
    std::pair<int, int> trackLoop(int scene, int pattern, int track) const noexcept;
    int stepTrig(int scene, int pattern, int track, int step) const noexcept; // 0 off, 1 full, 2 half, 3 param
    bool hasLocks(int scene, int pattern, int track, int step) const noexcept;
    // Bit k marks a point of an enabled MOTION RECORD lane on key k + 1 of the given 0-based bar.
    std::uint16_t recordedMotionKeys(int scene, int pattern, int track, int bar) const noexcept;
    int sceneColour(int scene) const noexcept; // the scene colour 0–15
    bool scaleRoot(int scene, int track, int pad) const noexcept; // SCALE pads: pad plays a root note of the track's scale

private:
    void transportCmd(int kind, double value) noexcept;

    edit::CommandBus& bus_;
    engine::bridge::EngineBridge* bridge_;
    PadFeel feel_ {};
    PressureFeel pressureFeel_ {};
    std::array<std::uint8_t, 128> pressureTable_ = identityPressure(); // shapePressure of 0–127 under pressureFeel_
    static std::array<std::uint8_t, 128> identityPressure() noexcept;
    PadMode mode_ = PadMode::Play;
    bool direct_ = false, silent_ = false, padsToStep_ = false;
    int padStateHolds_ = 0;
    bool padStatePending_ = false; // a change made while held, posted by the last release
    void postPadState() noexcept;
    int selected_ = 0;
    bool shift_ = false;
    std::optional<int> padPitch(int scene, int track, int pad) const noexcept; // semitones above the track's own
    PadPitches playedPitches(int scene, int track) const; // entryPitches without a DRUM MAP's default
    PadPitches noPitches(int scene, int track) const noexcept; // none yet, for the track's instrument
    static std::size_t playedAt(int scene, int track) noexcept
    {
        return static_cast<std::size_t>(scene) * base::kTracks + static_cast<std::size_t>(track);
    }
    // SCALE pads: hit last on each track (playedAt) of project playedGeneration_, and during the step hold padHold_.
    std::array<PlayedPads, static_cast<std::size_t>(base::kScenes) * base::kTracks> played_ {};
    PlayedPads heldPlayed_;
    std::uint64_t playedGeneration_ = 0;
    std::uint32_t padHold_ = 0;
    std::uint16_t ownTranspose_ = 0; // observeOwnTranspose
    int linkedTrack_ = -1; // LINK PADS (−1 none)
    std::array<std::uint8_t, base::kPads> linkedKeys_ {};
    std::unique_ptr<scenes::Clipboard> stepCopy_; // independent of the Scene Manager clipboard
    std::uint64_t stepCopyGeneration_ = 0;
    StepCopyStatus stepCopyStatus_ {};
    TransportState state_ = TransportState::Stopped;
    bool recArmed_ = false, stopCutsAll_ = false;
    bool opening_ = false, playOnOpen_ = false;
    bool gating_ = false; // a GATE PLAY is held (gateStart until gateEnd, play, stop or a start elsewhere)
    int preCount_ = 0, nudge_ = 0, stepTrig_ = 1;
    std::uint64_t feedBlocks_ = 0, postedAt_ = 0;
    int feedScene_ = -1, feedPattern_ = -1;
    int pendingScene_ = -1, pendingPattern_ = -1;
    int chainScene_ = -1, chainFirst_ = -1; // the chain set: its scene and the pattern it starts on (−1 none)
    std::uint16_t chainSet_ = 0;            // bit p = pattern p is part of it (0 = no chain)
    int chainNext_ = -1;                    // chainNext's pattern until it plays (−1 none)
    std::unique_ptr<model::musictime::TapTempo> tap_;
    int stripMode_ = 0, stripPos_ = 0, stripLatched_ = -1, stripApplyTo_ = -1, mainVolume_ = -1;
    int stripRepeatZones_ = 0;
    bool stripHold_ = false, stripContact_ = false;
    StripTaker* stripTaker_ = nullptr;
    std::uint16_t armMute_ = 0, armUnmute_ = 0; // mute latch: armed in the engine (cleared by its MuteLatch events)
    model::mutes::Memory memory_ = model::mutes::Memory::Scene;
    model::BarMode barMode_ = model::kDefaultBarMode;
    model::mutes::Memory latchMemory_ = model::mutes::Memory::Scene; // the memory the armed tracks land with
    bool armCanceled_ = false;
};
} // namespace domain
