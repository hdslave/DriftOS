// The input router of the physical UI (plan §12.3): every control event of every device (the panel, the desktop
// keyboard, the virtual panel, MIDI controller profiles, scripts) in the one hal::ControlEvent vocabulary goes through
// here before the touch-screen shell sees it:
//
//   1. modifiers    SHIFT (the engine needs it for SHIFT + pad; the shell for FINE) is tracked and passed on
//   2. key chords   a press is looked up in KeyChords (the manual's Appendix 2 and the freesp16 combinations)
//   3. capture      what the current screen takes for itself (ShellPort::captures: pads, step keys, BAR keys, REC)
//                   goes to the shell. SCENE / PATTERN / length modes take priority for step keys; length mode also
//                   takes the BAR keys.
//   4. surface      pads and pad-mode keys → PadModes; SCENE / PATTERN / step / BAR keys → StepKeys; PLAY / STOP /
//                   REC, TAP, NUDGE, ERASE, UNDO / REDO, the touch strip (MODE, HOLD, the strip), MAIN VOLUME →
//                   domain::Performer (PLAY pressed while the same device holds STOP: GATE PLAY until that PLAY's
//                   release); the ANALOG FILTER section (ACTIVE and its pots) → analogFilter;
//                   the knob encoders are accelerated
//                   (Encoders, the hardware panel's only) and passed on with the scaled detents
//   5. shell        everything else (navigation, BACK / HOME, the rotary, touch, jump keys) → ShellPort::forward
//
// Direct pads (setDirectPads; the app's when the panel runs the pads' fast path, domain/PadTriggers): the reader thread
// played a pad already, so the surface posts no note for it (it still flashes, solos, …, and in TRACK mode selects),
// and keeps the engine's pads silent while a pad means something else (PATTERN or TRACK held, TRACK mode at SILENT
// without SHIFT, a popup that takes the pads). MIDI sources (hal::kSourceMidi and up) never take the fast path.
//
// frame() runs the timed parts once per UI frame (PAD MODE SELECT RESPONSE, USB STOP's 2 s hold, the selection made
// on the screen reaching the engine); lamps() fills a lamp frame (surface/LampModel). Message thread.
#pragma once

#include "base/Compiler.h"
#include "domain/Performer.h"
#include "hal/Controls.h"
#include "surface/Encoders.h"
#include "surface/KeyChords.h"
#include "surface/LampRules.h"
#include "surface/PadModes.h"
#include "surface/StepKeys.h"

#include <array>
#include <bitset>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace surface
{
class ShellPort;

// The UTILITY settings the surface follows (the app reads them from its settings each frame).
struct SurfaceOptions
{
    domain::PadFeel feel {};
    double modeHoldMs = 0;  // PAD MODE SELECT RESPONSE: 0 IMMEDIATELY, 1000 OVER 1sec
    bool shiftLatch = false; // SHIFT LATCH: each button press toggles the modifier
    bool silentTrack = false; // TRACK MODE: false STANDARD, true SILENT (surface::PadModes::setSilentTrack)
    bool shiftPick = false;   // TRACK MODE SHIFT+PAD: SHIFT + pad in TRACK mode selects that track, silently
    int preCountBars = 0;   // PRE-COUNT
    bool stopCutsAll = false; // FIRST PRESS CUTS ALL: the first STOP press is the hard stop (domain::Performer)
    LampBrightness brightness = LampBrightness::Normal;
    // MUTE LED BRIGHTNESS: a muted pad's lamp level (surface::mutedPadLevel), 0 = off.
    std::uint8_t mutedPadLevel = 0;
    base::SequenceFollow sequenceFollow = base::SequenceFollow::Auto;
    bool chainAsHeld = false; // CHAIN ORDER: false LEFT TO RIGHT, true ORDER HELD (surface::StepKeys)
    PadPalette padPalette = PadPalette::Stock; // PAD PALETTE: the LED colours of the pads and step keys
    bool motionStepLeds = false; // MOTION STEP LEDS: dim white for motion on steps without a note
    bool sliceTrackColour = true; // SLICE PAD COLOR: TRACK COLOR (a slice's own PAD COLOR still shows), false PER SLICE
    bool trigFlash = true; // PAD TRIG FLASH ON: a track's pad flashes on every trigger (steps, MIDI), not only a press
    bool accelerate = true; // knob acceleration on the hardware panel's encoders
    int stripApplyTo = 0;   // STRIP ACTS ON (model::ribbon::ApplyTo: HELD PADS, SELECTED TRACK, ALL TRACKS)
    int stripRepeatZones = 0; // REPEAT ZONES (model::ribbon::RepeatZones), for the panel lamps
    domain::PressureFeel pressureFeel {}; // AFTERTOUCH FEEL: SENSITIVITY, CURVE, THRESHOLD of the pad pressure
};

// What the lamps need of the engine beyond the model (the app fills it from the engine feed).
struct LampFeed
{
    bool playing = false;
    int playStep = -1;      // 0-based step of the current pattern, −1 = not playing
    double beatPhase = 0.0; // 0…1 within the beat
    bool afsActive = false; // the analog filter's ACTIVE (red)
    bool afsOver = false;   // its OVER (amber): the filter input (ACTIVE off: the master) above +5.1 dBFS
    int scaleScene = -1, scaleTrack = -1;
    int linkedScene = -1, linkedTrack = -1;
    std::uint16_t linkedRootPads = 0;
    std::array<std::optional<double>, base::kPads> scaleHitMs {};
    std::array<std::optional<int>, base::kPads> sliceColours {}; // empty pads have no slice
    std::uint16_t sliceColoursPicked = 0; // bit per pad: that colour is the slice's own PAD COLOR, not AUTO
    // Each track's newest trigger from the engine (any source; ≤ −1e11 = none): PAD TRIG FLASH's flash start.
    std::array<double, base::kTracks> trackTrigMs = [] {
        std::array<double, base::kTracks> a {};
        a.fill(-1e12);
        return a;
    }();
    std::optional<std::uint8_t> scratchStripLeds {};
    bool usbMounted = false;
    bool usbBusy = false;
};

class InputRouter
{
public:
    static constexpr double kStripEditorHoldMs = 500.0; // hold strip MODE without cycling the bank
    // A MODE hold ends by itself this long after its press or its last quick mapping (a release lost with its port).
    static constexpr double kStripMapIdleMs = 10000.0;
    static constexpr double kSafeEjectHoldMs = 2000.0;    // USB STOP held (BM)
    static constexpr double kBootmenuExitHoldMs = 1500.0; // SHIFT + USB STOP held (livesp16)
    static constexpr double kBackExitHoldMs = 2000.0;     // SHIFT + BACK

    InputRouter(domain::Performer& perf, ShellPort& shell);

    void setOptions(const SurfaceOptions& o);
    const SurfaceOptions& options() const noexcept { return options_; }
    void handle(const hal::ControlEvent& e, double nowMs);
    void setDirectPads(bool on) noexcept;
    bool directPads() const noexcept { return direct_; }
    void frame(double nowMs);
    void setPlayStep(int step) noexcept { steps_.setPlayStep(step); }
    void lamps(LampFrame& f, const LampFeed& feed, double nowMs) const;

    // One line per decision (emulator traces), e.g. "SURFACE chord shift+scene -> sceneManager (freesp16)".
    std::function<void(const std::string&)> log;
    // The analog filter's controls (ACTIVE, DRIVE, LP CUTOFF, RESONANCE, HP CUTOFF): the app writes the afs.* values.
    std::function<void(const hal::ControlEvent&)> analogFilter;

    // Hold strip MODE and move a control: the app maps that control to the strip (STRIP QUICK MAP). Armed while a
    // plain MODE press is down (not SHIFT + MODE). stripMapHold() changes with every press, so the app can tell holds
    // apart. stripMapUsed(): something was mapped or removed, so the release neither cycles the mode nor opens the
    // editor, and the hold's idle time starts again.
    bool stripMapArmed() const noexcept { return stripModeSource_.has_value() && ! stripModeShift_; }
    std::uint32_t stripMapHold() const noexcept { return stripModeHold_; }
    void stripMapUsed() noexcept;
    // The hold passed kStripEditorHoldMs: the app shows how to map, and that letting go opens the editor.
    std::function<void()> stripMapHint;

    bool shift() const noexcept { return shift_; }
    bool shiftLatched() const noexcept { return shiftLatched_; }
    const PadModes& pads() const noexcept { return pads_; }
    const StepKeys& steps() const noexcept { return steps_; }
    domain::Performer& performer() noexcept { return perf_; }

private:
    void route(const hal::ControlEvent& e, double nowMs);
    void updateSilence();
    void followScreen(); // the pad modes the current screen asks for (kSliceMode, kNoTrackMode)
    void checkStripMode(double nowMs);
    void endStripMode();
    void latchShift(hal::ControlEvent e, double nowMs);
    void finishBack(double nowMs);
    bool chord(const Chord& ch, const hal::ControlEvent& e, double nowMs);
    void knob(const hal::ControlEvent& e, double nowMs);
    APP_PRINTF_FORMAT(2, 3) void trace(const char* fmt, ...) const;

    domain::Performer& perf_;
    ShellPort& shell_;
    PadModes pads_;
    StepKeys steps_;
    EncoderAccel accel_;
    SurfaceOptions options_ {};
    std::array<std::uint16_t, 256> capturedPads_ {}; // presses owned by the foreground editor until release
    std::array<std::uint16_t, 256> shellStepKeys_ {}; // step releases follow the shell's presses from the same source
    std::bitset<256> shiftDown_; // physical presses by source, independent of the effective modifier
    bool shiftLatched_ = false;
    bool shift_ = false;
    bool direct_ = false;
    std::optional<std::uint8_t> stripModeSource_;
    // GATE PLAY: the devices holding STOP, and the one whose PLAY press started the gate (its PLAY let go first ends
    // the cue, its STOP let go first latches it).
    std::bitset<256> stopHeld_;
    std::optional<std::uint8_t> gateSource_;
    double stripModeDueMs_ = -1;   // a release before this is a tap (cycles the mode); −1 = no plain press down
    double stripModeIdleMs_ = -1;  // the hold ends by itself here (kStripMapIdleMs)
    bool stripModeLong_ = false;   // the hold passed kStripEditorHoldMs: its release opens the editor
    bool stripModeMapped_ = false; // a control was mapped during the hold: its release does nothing more
    bool stripModeShift_ = false;  // SHIFT + MODE (SCRATCH): no quick map, no cycle, no editor
    std::uint32_t stripModeHold_ = 0;
    double nowMs_ = 0;
    double usbStopDownMs_ = -1; // USB STOP held since, −1 = up
    bool ejected_ = false;
    double bootmenuExitDownMs_ = -1; // SHIFT + USB STOP held since, −1 = up
    bool bootmenuExited_ = false;
    std::optional<hal::ControlEvent> pendingBack_;
    double backExitDownMs_ = -1; // both SHIFT and BACK down
};
} // namespace surface
