// The pads and the pad-mode keys (plan §12.3; ported in behaviour from v1 ui/input/pads/PadController, spec PAD-001…007,
// TRK-041, UI-104):
//
//   mode keys  TRACK / MUTE / SLICE / SCALE are one-hot; the lit key pressed again turns its mode off; none lit = PLAY.
//              SLICE is refused while the selected track is a MIDI / AS-1 / PLUGIN track (manual p.49), and ends when
//              such a track becomes selected. PAD MODE SELECT RESPONSE OVER 1sec (`pads.modeSelectResponse`): a key
//              must be held that long before its mode changes; a shorter press does nothing (own choice, PAD-007).
//   PLAY       pad n plays track n; the selected track stays (stock: only TRACK mode's pads select; the selection
//              also moves by the rotary, a tap on HOME, TRACK + pad at SILENT, and screens with pads of their own, such
//              as SCENE MANAGER's tabs)
//   TRACK      pad n plays track n and selects it (the engine routes TRACK's notes as PLAY's)
//   TRACK MODE (UTILITY › PADS, `pads.trackMode`, own; setSilentTrack) STANDARD: as above, TRACK is a mode key like
//              the others and there is no TRACK + pad. SILENT, the three below:
//   TRACK      (SILENT) pad n selects track n with no sound and no pad flash; the screen and the mode stay. A popup
//              that takes the pads still gets them (TO PAD). SHIFT + pad still pauses that track
//   TRACK held (SILENT) pad n selects track n the same way from any mode, also while a popup takes the pads; the
//              screen stays (it follows the selection, as for any selection; a track device's XY PAD keeps its
//              track, and a plug-in page moves only to another PLUGIN track) and so does the pad mode.
//              SCENE MANAGER, which follows the pads, gets the press too (the shell notes the hit time there). A TRACK
//              press with no other press during it is the mode key, on its release (IMMEDIATELY) or after the hold
//              time (OVER 1sec); a pad later in that hold puts back the mode the press found, unless another mode key
//              has switched since. Any pad press counts, whichever chord takes it. SLICE still ends when the track
//              selected is a MIDI / AS-1 / PLUGIN track (manual p.49), not a frozen PLUGIN track (it plays its print)
//   return     (SILENT) a temporary mode (MUTE, SLICE, SCALE) turned off, by its lit key or by SLICE ending on a note
//              track, returns to the TRACK or PLAY it was entered from (the base), not always to PLAY; switching from
//              one temporary mode to another keeps the base. The base lasts for the session only
//   no TRACK   a screen without TRACK mode (kNoTrackMode: SAMPLING/EDIT, as on the stock unit) ends TRACK mode and a
//              TRACK hold, and the TRACK key does nothing there: no TRACK mode, TRACK + pad or mute latch. PLAY, MUTE,
//              SLICE and SCALE work as on any screen. TRACK mode stays off when the screen closes
//   slices     a screen that shows the selected track's slices (kSliceMode: SLICE) turns SLICE mode on, and gives back
//              the mode it found when it closes. A mode key pressed there is the user's: its mode stays, there and
//              after, also when another track is selected and this one again
//   MUTE       pad n toggles track n's mute (the MIXER's track.mute, undoable)
//   SLICE      the pads play the selected track's slices   SCALE  the selected track at the pad's degree
//              (the engine's NoteRouter maps them: the surface only posts the pad and its velocity). The next step
//              entered takes the slice or pitch of the pad, and so do the steps held at its hit (the shell writes the
//              slices on slicePadHit, StepKeys the pitches)
//   MUTE held  the pads toggle SOLO (freesp16); the pads never sound meanwhile; when a pad was used, the release
//              restores the mode the press found, else the press works as a mode key press
//   MUTE + TRACK mute latch (freesp16): hold MUTE, press and hold TRACK, tap pads (a tap again drops the pad), let go
//              of both: while the sequencer plays, the picked tracks are armed — a muted one to unmute, the others to
//              mute — and change at the end of the playing pass, whatever the pattern length (domain::Performer::
//              armMutes); stopped, they change at once. The gesture starts from what is armed, so it also edits an
//              armed set; picking no pad disarms all. The pads never sound meanwhile (MUTE to the engine)
//
// The chords (SHIFT + pad, MUTE + SHIFT + pad, PATTERN + pad, TRACK + pad) are KeyChords rows; InputRouter calls solo /
// muteOthers / pause / selectSilent for them. Releases always go to the engine (it releases the note the press
// started). Message thread.
#pragma once

#include "base/Limits.h"
#include "domain/Performer.h"
#include "hal/Controls.h"

#include <array>
#include <cstdint>
#include <optional>

namespace surface
{
class ShellPort;

class PadModes
{
public:
    PadModes(domain::Performer& perf, ShellPort& shell) noexcept;

    // 0 = IMMEDIATELY (a mode key switches on press); > 0 = the key must be held that long (OVER 1sec).
    void setModeHoldMs(double ms) noexcept;
    // TRACK MODE: false = STANDARD, true = SILENT (TRACK mode's pads only select, TRACK + pad, the return to base).
    void setSilentTrack(bool on) noexcept;
    bool silentTrack() const noexcept { return silent_; }
    // A pad-mode key press / release; true = consumed (always, for the four keys).
    bool modeKey(hal::Control key, bool pressed, double nowMs);
    // A pad press (velocity raw) or release in the current mode. True: a SCALE pad sounded.
    bool pad(int pad, int velocity, bool pressed, double nowMs);
    // Chord actions on a pad press.
    void solo(int pad, double nowMs);
    void muteOthers(int pad, double nowMs);
    void pause(int pad, int velocity, double nowMs); // SHIFT + pad: the engine pauses that track
    void selectSilent(int pad);                      // TRACK + pad: select that track; no note, no pad flash
    // Every press but TRACK's, before its chord: while TRACK is held, it makes TRACK a modifier, not the mode key. A
    // pad also puts back the mode the TRACK press found when OVER 1sec has already switched it.
    void padWhileTrackHeld();
    void keyWhileTrackHeld() noexcept;
    // The screen has no TRACK mode (kNoTrackMode: SAMPLING/EDIT): TRACK mode or a TRACK hold ends, and neither MUTE,
    // SLICE or SCALE turned off later nor a solo gesture's end brings it back. The other modes stay.
    void leaveTrack();
    // The screen shows slices or no longer does (kSliceMode); `open`: it is SLICE, with or without slices to show
    // (kSliceScreen). A MUTE hold ends first.
    void showSlices(bool on, bool open);
    void usedWhileHeld() noexcept { soloUsed_ = true; } // a chord used a pad while MUTE was held
    // Once per UI frame: the held mode key's hold time; the selection made elsewhere (rotary, HOME) to the engine.
    void tick(double nowMs);
    void sync();

    domain::PadMode mode() const noexcept { return mode_; }
    // Mute latch: the MUTE + TRACK gesture is open; the pads picked in it (bit t = track t); blink phases.
    bool latching() const noexcept { return latching_; }
    std::uint16_t latchPicked() const noexcept { return latchPick_; }
    double latchSinceMs() const noexcept { return latchSinceMs_; }
    double armSinceMs() const noexcept { return armSinceMs_; }
    bool muteHeld() const noexcept { return muteDown_; }
    bool trackHeld() const noexcept { return trackHeld_; } // TRACK held on its own (not the mute latch); SILENT only
    // SILENT TRACK mode with nothing else on the pads (MUTE held, the mute latch): a pad selects and makes no sound.
    bool padsSelectOnly() const noexcept
    {
        return silent_ && mode_ == domain::PadMode::Track && ! muteDown_ && ! latching_;
    }
    domain::PadMode base() const noexcept { return base_; } // the TRACK or PLAY a temporary mode came from
    double muteHeldSinceMs() const noexcept { return muteDown_ ? muteDownMs_ : -1.0; }
    // The track of pad `pad`'s lamp: SLICE / SCALE show the selected track on every pad.
    bool padsShowSelected() const noexcept
    {
        return ! muteDown_ && ! latching_ && (mode_ == domain::PadMode::Slice || mode_ == domain::PadMode::Scale);
    }
    double lastTrackHitMs(int track) const noexcept { return lastHit_[static_cast<std::size_t>(track & (base::kTracks - 1))]; }
    double lastPadHitMs(int pad) const noexcept { return lastPadHit_[static_cast<std::size_t>(pad & (base::kPads - 1))]; }

private:
    void onModeKey(domain::PadMode m);
    void setMode(domain::PadMode m) noexcept; // a TRACK or PLAY becomes the base too
    // Where a temporary mode goes when it ends: PLAY, or with TRACK MODE SILENT the base.
    domain::PadMode offMode() const noexcept { return silent_ ? base_ : domain::PadMode::Play; }
    void onMuteKey(bool pressed, double nowMs);
    void onTrackKey(bool pressed, double nowMs);          // TRACK on its own: the mode key, or held for TRACK + pad
    void onTrackKeyWhileMute(bool pressed, double nowMs); // mute latch: TRACK while MUTE is held
    void endLatch(double nowMs);                         // both keys up: arm (or change at once when stopped)
    void post(); // the effective mode to the engine (MUTE while MUTE is held)
    void select(int track);
    bool selectedIsNoteTrack() const noexcept;
    void hit(int track, int pad, double nowMs);

    domain::Performer& perf_;
    ShellPort& shell_;
    domain::PadMode mode_ = domain::PadMode::Play;
    domain::PadMode base_ = domain::PadMode::Play; // the last TRACK or PLAY (TRACK MODE SILENT returns to it)
    bool silent_ = false;                          // TRACK MODE SILENT
    double holdMs_ = 0;
    domain::PadMode heldMode_ = domain::PadMode::Play; // the key held under OVER 1sec (Play = none)
    double heldSinceMs_ = -1;
    bool muteDown_ = false, soloUsed_ = false;
    domain::PadMode modeBeforeMute_ = domain::PadMode::Play;
    double muteDownMs_ = 0;
    bool latching_ = false, trackDown_ = false; // mute latch: the gesture is open; TRACK is held in it
    bool trackHeld_ = false;     // TRACK held on its own: its pads select silently
    bool trackTap_ = false;      // IMMEDIATELY: the release is the mode key (no other press since TRACK's)
    bool trackSwitched_ = false; // OVER 1sec switched the mode in this hold: a pad puts back modeAtTrack_
    domain::PadMode modeAtTrack_ = domain::PadMode::Play; // the mode the TRACK press found
    domain::PadMode baseAtTrack_ = domain::PadMode::Play; // and the base
    bool slicesShown_ = false;
    struct Slices
    {
        std::optional<domain::PadMode> before; // the mode showSlices() found; none = the mode now is the user's own
        bool chosen = false;                   // a mode key was pressed on the screen: it no longer asks for SLICE
    };
    Slices slices_, slicesAtTrack_; // now, and as the TRACK press found them
    std::uint16_t latchPick_ = 0;
    double latchSinceMs_ = 0, armSinceMs_ = 0;
    int postedSelection_ = -1;
    std::array<double, base::kTracks> lastHit_ {};
    std::array<double, base::kPads> lastPadHit_ {};
};
} // namespace surface
