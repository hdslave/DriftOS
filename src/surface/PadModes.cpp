#include "surface/PadModes.h"

#include "surface/ShellPort.h"

#include <utility>

namespace surface
{
namespace
{
using domain::PadMode;

PadMode modeOf(hal::Control key) noexcept
{
    switch (key)
    {
    case hal::Control::PadModeTrack: return PadMode::Track;
    case hal::Control::PadModeMute: return PadMode::Mute;
    case hal::Control::PadModeSlice: return PadMode::Slice;
    case hal::Control::PadModeScale: return PadMode::Scale;
    default: return PadMode::Play;
    }
}
} // namespace

PadModes::PadModes(domain::Performer& perf, ShellPort& shell) noexcept : perf_(perf), shell_(shell)
{
    lastHit_.fill(-1e12);
    lastPadHit_.fill(-1e12);
}

void PadModes::setModeHoldMs(double ms) noexcept
{
    if (ms == holdMs_)
        return;
    holdMs_ = ms < 0 ? 0 : ms;
    heldMode_ = PadMode::Play;
}

void PadModes::setSilentTrack(bool on) noexcept
{
    if (on == silent_)
        return;
    silent_ = on;
    if (on)
        return;
    trackHeld_ = trackTap_ = trackSwitched_ = false; // STANDARD has no TRACK + pad: a TRACK hold in progress ends
    if (heldMode_ == PadMode::Track)
        heldMode_ = PadMode::Play;
}

void PadModes::setMode(PadMode m) noexcept
{
    mode_ = m;
    if (m == PadMode::Play || m == PadMode::Track)
        base_ = m;
}

void PadModes::post()
{
    perf_.setPadMode(muteDown_ || latching_ ? PadMode::Mute : mode_);
}

bool PadModes::selectedIsNoteTrack() const noexcept
{
    return perf_.track(perf_.currentScene(), shell_.selectedTrack()).noteTrack;
}

void PadModes::sync()
{
    // "SLICE mode cannot be used for MIDI tracks" (manual p.49): a note track selected while it is on ends it.
    if ((mode_ == PadMode::Slice || (muteDown_ && modeBeforeMute_ == PadMode::Slice)) && selectedIsNoteTrack())
    {
        if (mode_ == PadMode::Slice)
            setMode(offMode());
        if (modeBeforeMute_ == PadMode::Slice)
            modeBeforeMute_ = offMode();
        post();
    }
    const int s = shell_.selectedTrack();
    if (s == postedSelection_)
        return;
    postedSelection_ = s;
    perf_.setSelected(s);
}

void PadModes::select(int track)
{
    shell_.selectTrack(track);
    sync();
}

void PadModes::onModeKey(PadMode m)
{
    if (m == PadMode::Slice && mode_ != PadMode::Slice && selectedIsNoteTrack())
        return; // manual p.49
    if (m != PadMode::Mute) // MUTE decides on its release: it may be a solo gesture
        slices_ = {.before = {}, .chosen = true};
    if (m != mode_ && m != PadMode::Play)
        setMode(m);
    else if (m == PadMode::Mute || m == PadMode::Slice || m == PadMode::Scale)
        setMode(offMode()); // UI-104: the lit key turns its mode off, to PLAY or (TRACK MODE SILENT) to the base
    else
        setMode(PadMode::Play); // the lit TRACK off
    if (trackHeld_ && m != PadMode::Track)
        trackTap_ = trackSwitched_ = false; // another mode key switched in the TRACK hold: it decides the mode
    if (muteDown_ && m != PadMode::Mute)
        modeBeforeMute_ = mode_; // another mode key while MUTE is held: the release keeps it
    post();
}

bool PadModes::modeKey(hal::Control key, bool pressed, double nowMs)
{
    const PadMode m = modeOf(key);
    if (m == PadMode::Play)
        return false;
    if (m == PadMode::Track && ((muteDown_ && pressed) || trackDown_))
    {
        onTrackKeyWhileMute(pressed, nowMs); // mute latch, not TRACK mode
        return true;
    }
    if (m == PadMode::Track && silent_)
    {
        onTrackKey(pressed, nowMs); // TRACK + pad: TRACK alone switches on its release (or after the hold time)
        return true;
    }
    if (m == PadMode::Mute)
    {
        onMuteKey(pressed, nowMs);
        return true;
    }
    if (! pressed)
    {
        if (heldMode_ == m)
            heldMode_ = PadMode::Play; // let go before the hold time: no change
        return true;
    }
    if (holdMs_ > 0)
    {
        heldMode_ = m;
        heldSinceMs_ = nowMs;
    }
    else
        onModeKey(m);
    return true;
}

void PadModes::onTrackKey(bool pressed, double nowMs)
{
    if (pressed)
    {
        if (trackHeld_)
            return; // a repeated press without its release
        trackHeld_ = true;
        trackTap_ = holdMs_ <= 0;
        trackSwitched_ = false;
        modeAtTrack_ = mode_;
        baseAtTrack_ = base_;
        slicesAtTrack_ = slices_;
        if (holdMs_ > 0)
        {
            heldMode_ = PadMode::Track;
            heldSinceMs_ = nowMs;
        }
        return;
    }
    if (heldMode_ == PadMode::Track)
        heldMode_ = PadMode::Play; // let go before the hold time: no change
    if (! trackHeld_)
        return; // its press was a chord's (SHIFT + TRACK)
    const bool tap = trackTap_;
    trackHeld_ = trackTap_ = trackSwitched_ = false;
    if (tap)
        onModeKey(PadMode::Track); // IMMEDIATELY: TRACK with no pad is the mode key, on its release
}

void PadModes::keyWhileTrackHeld() noexcept
{
    if (! trackHeld_)
        return;
    trackTap_ = false;
    if (heldMode_ == PadMode::Track)
        heldMode_ = PadMode::Play; // OVER 1sec: no switch at the end of the hold time either
}

void PadModes::padWhileTrackHeld()
{
    if (! trackHeld_)
        return;
    trackTap_ = false;
    if (heldMode_ == PadMode::Track)
        heldMode_ = PadMode::Play; // OVER 1sec: no switch at the end of the hold time
    if (! trackSwitched_)
        return;
    trackSwitched_ = false; // OVER 1sec switched already: back to the mode the press found
    mode_ = modeAtTrack_;
    base_ = baseAtTrack_;
    slices_ = slicesAtTrack_;
    if (! slicesShown_ && slices_.before) // the slices went during the hold: so does their mode
        setMode(*std::exchange(slices_.before, std::nullopt));
    if (muteDown_)
        modeBeforeMute_ = mode_; // MUTE held since: its release keeps this mode
    post();
    sync(); // SLICE ends if the selected track has become a note track meanwhile (manual p.49)
}

void PadModes::leaveTrack()
{
    trackHeld_ = trackTap_ = trackSwitched_ = false;
    if (heldMode_ == PadMode::Track)
        heldMode_ = PadMode::Play;
    if (base_ == PadMode::Track)
        base_ = PadMode::Play;
    if (modeBeforeMute_ == PadMode::Track)
        modeBeforeMute_ = PadMode::Play;
    if (mode_ != PadMode::Track)
        return;
    setMode(PadMode::Play);
    post();
}

void PadModes::showSlices(bool on, bool open)
{
    if (! open)
        slices_.chosen = false;
    if (on == slicesShown_ || muteDown_ || latching_)
        return;
    slicesShown_ = on;
    if (on ? slices_.chosen || mode_ == PadMode::Slice || selectedIsNoteTrack() : ! slices_.before)
        return;
    const auto found = mode_;
    setMode(on ? PadMode::Slice : *slices_.before);
    slices_.before = on ? std::optional(found) : std::nullopt;
    post();
}

void PadModes::selectSilent(int pad)
{
    if (pad < 0 || pad >= base::kPads)
        return;
    select(pad); // no note, no hit flash; the screen follows the selection where it is
}

void PadModes::onMuteKey(bool pressed, double nowMs)
{
    if (pressed)
    {
        if (muteDown_)
            return; // a repeated press without its release
        muteDown_ = true;
        soloUsed_ = false;
        muteDownMs_ = nowMs;
        modeBeforeMute_ = mode_;
        if (holdMs_ > 0)
        {
            heldMode_ = PadMode::Mute;
            heldSinceMs_ = nowMs;
            post();
        }
        else
            onModeKey(PadMode::Mute);
        return;
    }
    if (! muteDown_)
        return;
    muteDown_ = false;
    if (latching_ && ! trackDown_)
        endLatch(nowMs);
    if (heldMode_ == PadMode::Mute)
        heldMode_ = PadMode::Play;
    if (soloUsed_)
        setMode(modeBeforeMute_); // a solo gesture, not a mode change
    else if (mode_ != modeBeforeMute_)
        slices_ = {.before = {}, .chosen = true};
    post();
}

void PadModes::onTrackKeyWhileMute(bool pressed, double nowMs)
{
    if (! pressed)
    {
        trackDown_ = false;
        if (! muteDown_)
        {
            endLatch(nowMs);
            post(); // MUTE went up first: the pads play in their own mode again
        }
        return;
    }
    if (trackDown_)
        return; // a repeated press without its release
    trackDown_ = true;
    if (latching_)
        return; // TRACK again within the same gesture (MUTE still held)
    latching_ = true;
    soloUsed_ = true;          // the MUTE release restores the mode the press found
    heldMode_ = PadMode::Play; // OVER 1sec: the held MUTE key no longer switches the mode
    latchPick_ = static_cast<std::uint16_t>(perf_.armedToMute() | perf_.armedToUnmute()); // edit what is armed
    latchSinceMs_ = nowMs;
    post();
}

void PadModes::endLatch(double nowMs)
{
    latching_ = false;
    const bool hadArmed = perf_.muteArmed();
    perf_.armMutes(perf_.currentScene(), latchPick_);
    latchPick_ = 0;
    if (! hadArmed && perf_.muteArmed())
        armSinceMs_ = nowMs;
}

void PadModes::tick(double nowMs)
{
    if (heldMode_ != PadMode::Play && nowMs - heldSinceMs_ >= holdMs_)
    {
        const auto m = heldMode_;
        heldMode_ = PadMode::Play;
        if (m == PadMode::Track && trackHeld_)
            trackSwitched_ = true; // a pad later in this hold puts the mode back
        onModeKey(m);
    }
    sync();
}

void PadModes::hit(int track, int pad, double nowMs)
{
    lastHit_[static_cast<std::size_t>(track & (base::kTracks - 1))] = nowMs;
    lastPadHit_[static_cast<std::size_t>(pad & (base::kPads - 1))] = nowMs;
    shell_.trackHit(track, nowMs);
}

bool PadModes::pad(int pad, int velocity, bool pressed, double nowMs)
{
    if (pad < 0 || pad >= base::kPads)
        return false;
    sync();
    if (! pressed)
    {
        perf_.padRelease(pad); // the engine releases what the press started
        return false;
    }
    if (latching_) // MUTE + TRACK: pick / drop the pad's track, never a sound
    {
        latchPick_ = static_cast<std::uint16_t>(latchPick_ ^ (1u << pad));
        return false;
    }
    if (muteDown_)
    {
        solo(pad, nowMs);
        return false;
    }
    switch (mode_)
    {
    case PadMode::Play:
    case PadMode::Track:
        if (mode_ == PadMode::Track)
            select(pad); // TRACK mode: pad n selects track n; in PLAY the selection stays, as on the stock unit
        if (mode_ == PadMode::Track && silent_)
            break; // TRACK MODE SILENT: it only selects (no note, no pad flash; the fast path's pads are silent)
        if (perf_.padPress(pad, velocity) > 0)
            hit(pad, pad, nowMs);
        break;
    case PadMode::Mute: perf_.toggleMute(perf_.currentScene(), pad); break;
    case PadMode::Slice:
        if (perf_.padPress(pad, velocity) > 0)
        {
            hit(shell_.selectedTrack(), pad, nowMs);
            shell_.slicePadHit(pad);
        }
        break;
    case PadMode::Scale:
        if (perf_.padPress(pad, velocity) <= 0)
            break;
        hit(shell_.selectedTrack(), pad, nowMs);
        return true;
    }
    return false;
}

void PadModes::solo(int pad, double nowMs)
{
    (void) nowMs;
    soloUsed_ = true;
    if (heldMode_ == PadMode::Mute)
        heldMode_ = PadMode::Play; // OVER 1sec: the held key no longer switches the mode
    perf_.toggleSolo(perf_.currentScene(), pad);
}

void PadModes::muteOthers(int pad, double nowMs)
{
    (void) nowMs;
    if (muteDown_)
    {
        soloUsed_ = true;
        if (heldMode_ == PadMode::Mute)
            heldMode_ = PadMode::Play;
    }
    perf_.muteOthers(perf_.currentScene(), pad);
}

void PadModes::pause(int pad, int velocity, double nowMs)
{
    (void) nowMs;
    sync();
    perf_.padPress(pad, velocity); // with SHIFT held the engine pauses that track (A p.89); the release pairs it
}
} // namespace surface
