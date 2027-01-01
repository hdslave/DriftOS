// The step keys, the BAR keys and the SCENE / PATTERN keys (plan §12.3; ported in behaviour from v1
// ui/input/scenes/ScenePatternKeys and ui/input/steps/StepController, spec SCN-011/020…027, SEQ-040, UI-153…155):
//
//   PATTERN          toggles PATTERN mode: the step keys show the current scene's 16 patterns in the scene colour
//                    (content dim, empty off, current full, pending blinking 2 Hz, SCN-022); a key selects that
//                    pattern — queued to PATTERN QUANTIZE while playing (SCN-020), the current one again cancels
//                    (SCN-021). CHAIN (the idea after tristantinus's SP-16 APP): hold a pattern key and press more.
//                    Each key pressed while another is down joins the chain, and only those keys: they play in turn and
//                    loop, from the left key to the right one, or in the order they went down (CHAIN ORDER,
//                    setChainAsHeld). The chain starts on its first pattern, queued like a selection, grows without
//                    starting over, and plays on when the keys are let go; its keys light dim white. A single pattern
//                    key ends the chain; SHIFT + a pattern key keeps it: that pattern plays next (blinking until then)
//                    — one of the chain goes on from there, one outside it plays once, then the chain resumes.
//                    PATTERN held + a pad clears that track's triggers (A p.23, a KeyChords row): the
//                    release then restores the mode the press found.
//   SCENE            toggles SCENE mode: the keys show the 16 scenes; a scene key shows that scene's patterns, a
//                    pattern key commits scene + pattern; leaving without one sends nothing (SCN-027).
//   SHIFT + PATTERN  pattern-length mode (A p.89): BAR n sets n bars, SHIFT + BAR n sets n + 4 bars. A step key sets
//                    the precise length within the final bar (4–128 steps). PATTERN leaves. In BAR MODE 4 BARS
//                    (model/BarMode.h) SHIFT does nothing to a BAR key and the length is 4–64 steps, as stock.
//   SHIFT + PATTERN  again: TRACK LENGTH mode (POLYMETER, ported from tristantinus's SP-16 APP): the step keys show the
//                    selected track's loop in the shown bar (BAR keys choose the bar); step key k = a loop of steps
//                    1…k, holding one step key and pressing another = a loop from the first to the second. A further
//                    SHIFT + PATTERN returns to LENGTH; PATTERN or BACK leaves either mode.
//   SHIFT + step     outside the modes above, copy a step and its locks, then paste on each press until SHIFT is up.
//   step entry       no mode on and the screen does not take the step keys: a short press of step key n toggles a
//                    trigger of the selected track on step (bar × 16 + n) of the current pattern (SEQ-040). Holding the
//                    keys and turning a knob writes locks instead (the shell's UID-166); those releases do not
//                    toggle. Nor does a release take a lit step off after a long hold (kLongHoldMs) or when a finger
//                    went to the screen under it: the key was held to look at the step or to edit it.
//                    In SLICE pad mode a new FULL step plays the slice a pad played last, in SCALE pad mode a
//                    new FULL or HALF step takes the pitch of the pad hit last, and a pad hit under held steps gives
//                    them its slice or pitch (Performer::entryPitches, padToSteps). On a DRUM MAP track whose NOTE is
//                    not on the map, a step entered before any pad takes pad 1's drum. With SEQUENCE FOLLOW enabled,
//                    BAR pins a bar or resumes following playback. Auto-follow waits for step edits to be released.
//                    AUTO follows in 8 BARS and keeps the edit bar in 4 BARS.
//
// Message thread.
#pragma once

#include "base/BarSelection.h"
#include "base/Limits.h"
#include "domain/Performer.h" // also model::BarMode (surface may not include model/)

#include <array>
#include <cstdint>

namespace surface
{
class ShellPort;
struct LampFrame;
enum class PadPalette : std::uint8_t;

enum class KeyMode : std::uint8_t { Off, Pattern, Scene, ScenePatterns, Length, TrackLength };

class StepKeys
{
public:
    static constexpr int kKeys = base::kPads; // step keys
    static constexpr double kLongHoldMs = 300.0; // a lit step's key held this long is no tap: the step stays

    StepKeys(domain::Performer& perf, ShellPort& shell) noexcept;

    void sceneKey(bool pressed);
    void patternKey(bool pressed, bool shift);
    void padWhilePatternHeld() noexcept { patternUsed_ = true; }
    // A step key (1–16) press / release at `ms`. Modes and SHIFT + step take the press exclusively.
    bool stepKey(int key, bool pressed, double ms, bool shift = false);
    // The bar (1–8; 1–4 in BAR MODE 4 BARS) selected with a BAR key.
    bool barKey(int bar);
    // BAR MODE (model/BarMode.h): the bars a pattern can have, 4 or 8 (SHIFT + BAR reaches 5–8 only with 8).
    int maxBars() const noexcept;
    void knobTurned() noexcept;
    // A finger went down on the screen: the lit steps held now stay when their keys are let go.
    void screenTouched() noexcept;
    // SCALE pad `pad` (0–15) sounded: the steps held now take its pitch, and their release leaves them as they are.
    void scalePad(int pad);
    // BACK: leaves LENGTH / TRACK LENGTH (true = it was on, the key is taken).
    bool back() noexcept;
    bool lengthMode() const noexcept { return mode_ == KeyMode::Length || mode_ == KeyMode::TrackLength; }

    KeyMode mode() const noexcept { return mode_; }
    bool ownsStepKeys() const noexcept { return mode_ != KeyMode::Off; }
    bool patternHeld() const noexcept { return patternDown_; }
    int shownBar() const noexcept; // 1–8, within the current pattern
    void setSequenceFollow(base::SequenceFollow mode) noexcept { sequenceFollow_ = mode; }
    void setChainAsHeld(bool on) noexcept { chainAsHeld_ = on; } // CHAIN ORDER: ORDER HELD (off: LEFT TO RIGHT)
    void syncBars() noexcept;
    void setPlayStep(int step) noexcept;
    int shownScene() const noexcept;

    // The step, SCENE / PATTERN and BAR key lamps (playStep: 0-based step of the current pattern, −1 = not playing).
    void lamps(LampFrame&, int playStep, double beatPhase, bool playing, bool showMotion, PadPalette) const noexcept;

private:
    struct StepPress
    {
        int patternStep = -1;
        int scene = 0, pattern = 0, track = 0;
        bool added = false, lockWritten = false;
        // The screen was touched or a pad without a pitch was hit: the release may enter the step, never take it off.
        bool keepLit = false;
        int deferredEntry = 0;
        std::uint64_t selection = 0; // the instrument part at key-down, never a borrowed plug-in pointer
        double downMs = 0;
    };

    int entrySlice() const; // for a new step: the slice played last in SLICE mode, else -1
    void select(int scene, int pattern);
    void patternPressed(int scene, int pattern, bool shift);
    int bars() const noexcept;

    domain::Performer& perf_;
    ShellPort& shell_;
    base::SequenceFollow sequenceFollow_ = base::SequenceFollow::Auto;
    KeyMode mode_ = KeyMode::Off;
    KeyMode modeBeforePattern_ = KeyMode::Off;
    int chosenScene_ = 0;
    bool patternDown_ = false, patternUsed_ = false;
    std::array<StepPress, kKeys> presses_ {};
    int loopHeld_ = -1; // TRACK LENGTH: the pattern step whose key is held (−1 none)
    bool chainAsHeld_ = false;
    std::uint16_t patternsDown_ = 0;               // PATTERN: the keys held (bit = pattern); SHIFT's are not counted
    std::array<std::uint8_t, kKeys> picked_ {};    // the patterns that joined since the first went down, in play order
    int pickedCount_ = 0, pickedScene_ = 0;
};
} // namespace surface
