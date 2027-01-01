// What the physical UI needs of the touch-screen shell (plan §12.3): the surface may not include gui/, so the app
// implements this port over gui::Shell (app/SurfaceHost). The surface names screens by Destination, never by a screen
// id, and asks the current screen's capture mask instead of comparing screen ids (plan §2 rule 3).
#pragma once

#include "base/BarSelection.h"
#include "domain/ScalePads.h"
#include "hal/Controls.h"

#include <cstdint>

namespace surface
{
// The screens a key chord opens (KeyChords.h). The app maps each to its screen (SET SCALE: the selected track's —
// SET SCALE (MIDI) on MIDI / AS-1 tracks — with its breadcrumb parent first, so BACK returns there).
enum class Destination : std::uint8_t
{
    SceneManager, // SHIFT + SCENE
    SetScale,     // SHIFT + lit SCALE
    SetSlice,     // SHIFT + lit SLICE
    LiveSampling, // SHIFT + TRACK
    Generate,     // SHIFT + STRIP HOLD
    TouchStrip,   // hold strip MODE
};

// Controls the current screen takes for itself (its body handles them; the surface leaves them alone).
enum Capture : std::uint32_t
{
    kCaptureNone = 0,
    kCapturePads = 1u << 0,  // pads: the popup's (CHOP on a file, TO PAD)
    kCaptureSteps = 1u << 1, // step keys: the screen's step editor (SEQUENCE)
    kCaptureRec = 1u << 3,   // REC: the sampler's (SAMPLING/EDIT, LIVE SAMPLING)
    kSharePads = 1u << 4,    // the screen sees the pads too; the surface still plays them (SCENE MANAGER's track tab)
    kNoTrackMode = 1u << 5,  // TRACK mode ends here and the TRACK key does nothing (SAMPLING/EDIT, as on the stock unit)
    // As kSharePads, but only while a pad is a track's (PLAY and TRACK modes): MUTE, SLICE and SCALE pads stay the
    // surface's alone (LIVE SAMPLING, whose pads record onto their tracks).
    kShareTrackPads = 1u << 6,
    // The screen shows the selected track's slices (SLICE): the pads are in SLICE mode while it does.
    kSliceMode = 1u << 7,
    kSliceScreen = 1u << 8, // that screen is open, also while its track has no slices
};

// The open instrument page can restrict the step lamps to one part on the bar in view.
struct StepFocus
{
    int colour = 0;
    std::uint16_t hits = 0;
    std::uint64_t selection = 0; // nonzero, changes on another part or another page opening
};

class ShellPort
{
public:
    virtual ~ShellPort() = default;

    // The event goes on to the shell (navigation, encoders, the screen's body).
    virtual void forward(const hal::ControlEvent& e, double nowMs) = 0;
    // The one selected track (TRK-041), 0-based; the shell's UI state holds it.
    virtual int selectedTrack() const = 0;
    virtual void selectTrack(int track0) = 0;
    virtual base::BarSelection& barSelection() { return bars_; }
    virtual bool sequenceStepHeld() const { return false; }
    virtual const StepFocus* stepFocus() const { return nullptr; }
    virtual void toggleFocusedStep(int, int) {}
    virtual int stepEntry() const { return 0; }
    // The steps held now, for a pad that writes on them (`entered` is the caller's): their release leaves them as they
    // are. None are returned when the scene, pattern or track changed under the hold; the app says so.
    virtual domain::HeldSteps takeHeldSteps() { return {}; }
    // A held step takes the pitch of the SCALE pads: REC leaves those hits alone.
    virtual bool stepTakesPitch() const { return false; }
    // The slice (0-based) the selected track's SLICE pads played last, -1 = none.
    virtual int lastSlice() const { return -1; }
    // A held step takes the slices the pads play (the app writes them on slicePadHit): REC leaves those hits alone.
    virtual bool stepTakesSlices() const { return false; }
    // A clip may belong to a rest. Wait for release to distinguish entering a note from writing a clip.
    virtual bool deferStepEntry() const { return false; }
    // True while the held physical step key `key` (1–16) was used for a touch-screen edit (lock, lock-end).
    virtual bool stepKeyEdited(int /*key*/) const { return false; }
    // A pad hit for the screen's track tiles (HOME's flash).
    virtual void trackHit(int /*track0*/, double /*nowMs*/) {}
    virtual void slicePadHit(int /*pad0*/) {}
    // A key chose a pattern of another scene. True: the shell asks about the scene's tempo first (SCENE BPM ASK) and
    // makes the switch itself.
    virtual bool askSceneTempo(int /*scene0*/, int /*pattern0*/) { return false; }
    virtual bool showing(Destination) const = 0;
    virtual void open(Destination) = 0;
    virtual void back() = 0;
    // Close a toggleable overlay screen (e.g. SHIFT + SCENE) past any internal step-back levels.
    virtual void closeOverlay() { back(); }
    // Handle ExtUndo / ExtRedo through the shell when hosted (false = fall back to Performer).
    virtual bool handleEditHistory(bool /*undo*/) { return false; }
    // The current screen's Capture bits.
    virtual std::uint32_t captures() const { return kCaptureNone; }
    virtual bool blocksNavigation() const { return false; }
    // The coarse steps of the column encoder `knob0` turns (its span for the acceleration cap; 0 = never accelerate:
    // enums, ON/OFF, nothing bound).
    virtual long long knobSteps(int /*knob0*/) const { return 0; }
    // USB STOP held: safely eject the removable media (BM; needs the platform's safeEject capability).
    virtual void safeEject() {}
    // A dialog owns BACK. Only a session launched by the boot menu can defer it for a hold.
    virtual bool canHoldBackToExit() const { return false; }
    // SHIFT + BACK held 2 s or SHIFT + USB STOP held 1.5 s.
    virtual void exitToBootmenu() {}

private:
    base::BarSelection bars_;
};
} // namespace surface
