#include "surface/InputRouter.h"

#include "surface/ShellPort.h"

#include <cstdarg>
#include <cstdio>

namespace surface
{
namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;

constexpr std::string_view destinationName(Destination d) noexcept
{
    constexpr std::string_view names[] = {"sceneManager", "setScale", "setSlice", "liveSampling", "generate", "touchStrip"};
    return names[static_cast<int>(d)];
}

bool isBar(Control c) noexcept { return c >= Control::Bar1 && c <= Control::Bar4; }
int barOf(Control c) noexcept { return static_cast<int>(c) - static_cast<int>(Control::Bar1) + 1; }

constexpr std::int16_t kFingerDown = 1; // a Touch on Control::Screen: 0 = lifted, 1 = down, 2 = moved

// When the event happened: a busy frame can hand over a press and its release at other times.
double timeOf(const hal::ControlEvent& e, double nowMs) noexcept
{
    return e.timeNs != 0 ? static_cast<double>(e.timeNs) / 1e6 : nowMs;
}

// The pad mode a key set and the silence worked out after it reach the engine as one message (Performer).
class PadStateHold
{
public:
    explicit PadStateHold(domain::Performer& perf) noexcept : perf_(perf) { perf_.holdPadState(); }
    ~PadStateHold() { perf_.releasePadState(); }
    PadStateHold(const PadStateHold&) = delete;
    PadStateHold& operator= (const PadStateHold&) = delete;

private:
    domain::Performer& perf_;
};
} // namespace

InputRouter::InputRouter(domain::Performer& perf, ShellPort& shell)
    : perf_(perf), shell_(shell), pads_(perf, shell), steps_(perf, shell)
{
}

void InputRouter::trace(const char* fmt, ...) const
{
    if (! log)
        return;
    char line[160];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    log(line);
}

void InputRouter::setOptions(const SurfaceOptions& o)
{
    if (! o.shiftLatch && options_.shiftLatch)
    {
        shiftLatched_ = false;
        if (shift_ && shiftDown_.none())
            route({Kind::Release, Control::Shift}, nowMs_);
        shiftDown_.reset();
    }
    options_ = o;
    steps_.setSequenceFollow(o.sequenceFollow);
    steps_.setChainAsHeld(o.chainAsHeld);
    perf_.setFeel(o.feel);
    perf_.setPressureFeel(o.pressureFeel);
    perf_.setPreCountBars(o.preCountBars);
    perf_.setStopCutsAll(o.stopCutsAll);
    perf_.setStripApplyTo(o.stripApplyTo);
    perf_.setStripRepeatZones(o.stripRepeatZones);
    pads_.setModeHoldMs(o.modeHoldMs);
    pads_.setSilentTrack(o.silentTrack);
    updateSilence(); // TRACK MODE may have changed while TRACK mode is on
}

void InputRouter::knob(const hal::ControlEvent& e, double nowMs)
{
    steps_.knobTurned(); // hold + turn writes locks in the shell; those releases do not toggle
    hal::ControlEvent out = e;
    if (options_.accelerate && e.source == hal::kSourcePanel && ! shift_)
    {
        const int n0 = hal::indexOf(e.control) - 1;
        const auto turn = accel_.turn(n0, e.value, timeOf(e, nowMs));
        out.value = static_cast<std::int16_t>(turn.scaled(EncoderAccel::maxMultiplier(shell_.knobSteps(n0))));
    }
    shell_.forward(out, nowMs);
}

bool InputRouter::chord(const Chord& ch, const hal::ControlEvent& e, double nowMs)
{
    const auto name = hal::nameOf(e.control);
    const bool padsCaptured = (shell_.captures() & kCapturePads) != 0;
    const int pad = hal::isPad(e.control) ? hal::indexOf(e.control) - 1 : -1;
    const auto open = [&](Destination d, bool toggle) {
        if (shell_.showing(d))
        {
            if (toggle)
                shell_.closeOverlay(); // SHIFT + SCENE again closes it (as a tap on the lit SCENE | PATTERN item, UI-408)
        }
        else
            shell_.open(d);
        trace("SURFACE chord shift+%.*s -> %.*s (%.*s)", static_cast<int>(name.size()), name.data(),
              static_cast<int>(destinationName(d).size()), destinationName(d).data(), static_cast<int>(ch.source.size()),
              ch.source.data());
    };
    switch (ch.action)
    {
    case ChordAction::SceneManager: open(Destination::SceneManager, true); return true;
    case ChordAction::SetScale: open(Destination::SetScale, false); return true;
    case ChordAction::SetSlice: open(Destination::SetSlice, false); return true;
    case ChordAction::LiveSampling: open(Destination::LiveSampling, false); return true;
    case ChordAction::Generate: open(Destination::Generate, true); return true;
    case ChordAction::UndoRecordingPass:
    {
        const bool ok = perf_.undoRecordingPass();
        trace("SURFACE chord shift+rec -> undo recording pass %s", ok ? "ok" : "(none)");
        return true;
    }
    case ChordAction::PatternLength:
        steps_.patternKey(true, true);
        trace("SURFACE chord shift+pattern -> %s", steps_.mode() == KeyMode::Length        ? "length mode"
                                                   : steps_.mode() == KeyMode::TrackLength ? "track length mode"
                                                                                           : "off");
        return true;
    case ChordAction::CopyPasteStep:
        return ! steps_.ownsStepKeys() && steps_.stepKey(hal::indexOf(e.control), true, nowMs, true);
    case ChordAction::ClearTriggers:
    {
        if (padsCaptured)
            return false;
        steps_.padWhilePatternHeld();
        // Stock: PLAY / TRACK clear the pad's track; SLICE / SCALE, whose pads all play the selected track, clear the
        // selected track whichever pad is hit. MUTE is the pad's track (the row matches before the pad mode).
        const auto mode = pads_.mode();
        const bool selectedTrack = mode == domain::PadMode::Slice || mode == domain::PadMode::Scale;
        const int track = selectedTrack ? shell_.selectedTrack() : pad;
        perf_.clearTriggers(perf_.currentScene(), perf_.currentPattern(), track);
        trace("SURFACE chord pattern+pad%d -> clear triggers of track %d", pad + 1, track + 1);
        return true;
    }
    case ChordAction::Solo:
        if (padsCaptured)
            return false;
        pads_.solo(pad, nowMs);
        trace("SURFACE chord mute+pad%d -> solo", pad + 1);
        return true;
    case ChordAction::MuteOthers:
        if (padsCaptured)
            return false;
        pads_.muteOthers(pad, nowMs);
        trace("SURFACE chord shift+pad%d -> mute others", pad + 1);
        return true;
    case ChordAction::PauseTrack:
        if (padsCaptured)
            return false;
        if (options_.shiftPick && pads_.mode() == domain::PadMode::Track)
        {
            pads_.selectSilent(pad); // TRACK MODE SHIFT+PAD: SHIFT + pad picks the track and stays on the screen
            trace("SURFACE chord shift+pad%d -> select", pad + 1);
            return true;
        }
        pads_.pause(pad, e.value, nowMs);
        return true;
    case ChordAction::SelectTrack:
        pads_.selectSilent(pad); // also while a popup takes the pads
        trace("SURFACE chord track+pad%d -> select", pad + 1);
        if (pads_.muteHeld()) // a popup that takes the pads: the MUTE and PATTERN rows stepped aside, but this pad
            pads_.usedWhileHeld(); // was their hold's too, so their release switches no mode
        if (steps_.patternHeld())
            steps_.padWhilePatternHeld();
        if ((shell_.captures() & kSharePads) != 0)
            shell_.forward(e, nowMs); // SCENE MANAGER's track tabs follow the pad (the shell notes the hit)
        return true;
    case ChordAction::BootmenuBack:
        if (! shell_.canHoldBackToExit() || usbStopDownMs_ >= 0 || bootmenuExitDownMs_ >= 0)
            return false;
        // The panel reports BACK before SHIFT when both change in one frame.
        pendingBack_ = e;
        backExitDownMs_ = shift_ ? nowMs : -1;
        return true;
    case ChordAction::ExitToBootmenu:
        bootmenuExitDownMs_ = nowMs;
        bootmenuExited_ = false;
        shell_.forward(e, nowMs);
        return true;
    case ChordAction::SafeEject:
        usbStopDownMs_ = nowMs;
        ejected_ = false;
        shell_.forward(e, nowMs);
        return true;
    case ChordAction::Shell: shell_.forward(e, nowMs); return true;
    }
    return false;
}

void InputRouter::setDirectPads(bool on) noexcept
{
    direct_ = on;
    if (! on)
        perf_.setDirectPads(false);
    updateSilence();
}

void InputRouter::updateSilence()
{
    // SILENT TRACK mode: the pads only select, but SHIFT + pad still pauses its track in the engine (A p.89).
    // SHIFT+PAD mode: in TRACK mode SHIFT + pad only picks its track, so the fast path's press must not reach the
    // engine either — there it would be a SHIFT + pad Choke and stop the track that was just picked.
    const bool shiftPickPad = options_.shiftPick && shift_ && pads_.mode() == domain::PadMode::Track;
    perf_.setPadsSilent(direct_ && (steps_.patternHeld() || pads_.trackHeld() || (pads_.padsSelectOnly() && ! shift_) ||
                                    shiftPickPad || (shell_.captures() & kCapturePads) != 0));
    const auto mode = perf_.padMode();
    perf_.setPadsToStep((mode == domain::PadMode::Slice && shell_.stepTakesSlices()) ||
                        (mode == domain::PadMode::Scale && shell_.stepTakesPitch()));
}

void InputRouter::followScreen()
{
    const auto captures = shell_.captures();
    pads_.showSlices((captures & kSliceMode) != 0, (captures & kSliceScreen) != 0);
    if ((captures & kNoTrackMode) != 0) // after SLICE gave its mode back: that may be TRACK
        pads_.leaveTrack();
}

void InputRouter::handle(const hal::ControlEvent& e, double nowMs)
{
    nowMs_ = nowMs;
    steps_.syncBars();
    if (hal::isPad(e.control))
        perf_.setDirectPads(direct_ && e.source < hal::kSourceMidi); // the fast path played it already
    const PadStateHold hold(perf_);
    if (options_.shiftLatch && e.control == Control::Shift && (e.kind == Kind::Press || e.kind == Kind::Release))
        latchShift(e, nowMs);
    else
        route(e, nowMs);
    followScreen();  // the event opened or closed a screen
    updateSilence(); // PATTERN went down / up, a popup opened that takes the pads
}

void InputRouter::latchShift(hal::ControlEvent e, double nowMs)
{
    const bool down = e.kind == Kind::Press;
    // Desktop SHIFT also wraps fine encoder turns and text input. Keep it momentary over a button latch.
    if (e.source != hal::kSourceKeyboard && down && ! shiftDown_[e.source])
        shiftLatched_ = ! shiftLatched_;
    shiftDown_[e.source] = down;
    const bool active = shiftLatched_ || shiftDown_[hal::kSourceKeyboard];
    if (active == shift_)
        return;

    // Chords, pending BACK, the engine and the shell must all see the same logical edges.
    e.kind = active ? Kind::Press : Kind::Release;
    if (! active)
        e.value = 0;
    route(e, nowMs);
}

void InputRouter::finishBack(double nowMs)
{
    // Deliver a tap while SHIFT is still visible to the shell (UNDO).
    if (shell_.canHoldBackToExit() && (shift_ || ! steps_.back()))
        shell_.forward(*pendingBack_, nowMs);
    pendingBack_.reset();
}

void InputRouter::route(const hal::ControlEvent& e, double nowMs)
{
    const bool press = e.kind == Kind::Press, release = e.kind == Kind::Release;
    const auto c = e.control;
    if (pendingBack_)
    {
        if (press && c == Control::Shift && ! shift_)
            backExitDownMs_ = nowMs;
        else if (release && (c == Control::Back || (c == Control::Shift && shift_)))
            finishBack(nowMs);
        else if ((press && c != Control::Shift) || e.kind == Kind::Touch)
            pendingBack_.reset(); // never replay BACK into a new screen or a USB STOP gesture
    }
    if (press && c != Control::PadModeTrack) // TRACK held: any other press makes it a modifier, not the mode key
    {
        if (hal::isPad(c))
            pads_.padWhileTrackHeld();
        else
            pads_.keyWhileTrackHeld();
    }
    if (c == Control::Screen && e.kind == Kind::Touch && e.value == kFingerDown)
        steps_.screenTouched();
    if (c == Control::Shift && (press || release))
    {
        shift_ = press;
        if (! press)
        {
            bootmenuExitDownMs_ = -1;
            bootmenuExited_ = false;
        }
        perf_.setShift(shift_);
        shell_.forward(e, nowMs);
        return;
    }
    if (shell_.blocksNavigation() && ! release && c != Control::Play && c != Control::Stop &&
        c != Control::UsbStop && ! hal::isPad(c))
    {
        shell_.forward(e, nowMs); // progress can take CANCEL, but the screen and edit shortcuts are unavailable
        return;
    }
    if (hal::isKnob(c) && e.kind == Kind::Turn)
    {
        knob(e, nowMs); // The shell resolves SHIFT pages and fine adjust; SHIFT is never accelerated.
        return;
    }
    const std::uint32_t cap = shell_.captures();
    if (press && ! (hal::isPad(c) && pads_.latching())) // the mute latch picks pads: no MUTE + pad solo chord
    {
        ChordContext ctx;
        ctx.held = static_cast<std::uint8_t>((shift_ ? kHeldShift : 0) | (steps_.patternHeld() ? kHeldPattern : 0) |
                                             (pads_.muteHeld() ? kHeldMute : 0) | (pads_.trackHeld() ? kHeldTrack : 0));
        ctx.mode = pads_.mode();
        ctx.captures = cap;
        for (const auto* ch = findChord(c, ctx); ch != nullptr; ch = findChord(c, ctx, ch))
            if (chord(*ch, e, nowMs))
                return; // a row that refuses the press (a popup takes the pads) leaves it to the next
    }
    if (hal::isPad(c))
    {
        const auto bit = static_cast<std::uint16_t>(1u << (hal::indexOf(c) - 1));
        auto& captured = capturedPads_[e.source];
        if (press && (cap & kCapturePads))
        {
            captured |= bit;
            perf_.forgetPads(); // the pad hit last is the screen's
        }
        if ((captured & bit) != 0)
        {
            if (release)
                captured = static_cast<std::uint16_t>(captured & ~bit);
            if (cap & kCapturePads)
                shell_.forward(e, nowMs);
            return;
        }
        if ((cap & kCapturePads) && ! press)
        {
            if (release) // End a note started before this editor opened.
                perf_.padRelease(hal::indexOf(c) - 1);
            shell_.forward(e, nowMs);
            return;
        }
        if (press || release)
        {
            if (pads_.pad(hal::indexOf(c) - 1, e.value, press, nowMs) && ! shift_) // SHIFT + pad pauses the track
                steps_.scalePad(hal::indexOf(c) - 1);
        }
        else if (e.kind == Kind::Pressure)
            perf_.padPressure(hal::indexOf(c) - 1, e.value);
        const bool trackPads = pads_.mode() == domain::PadMode::Play || pads_.mode() == domain::PadMode::Track;
        if ((cap & kSharePads) != 0 || ((cap & kShareTrackPads) != 0 && trackPads))
            shell_.forward(e, nowMs);
        return;
    }
    if (hal::isStep(c) && (press || release))
    {
        const int step = hal::indexOf(c);
        const double ms = timeOf(e, nowMs);
        const auto key = static_cast<std::uint16_t>(1u << (step - 1));
        auto& shellKeys = shellStepKeys_[e.source];
        if (press)
        {
            if (steps_.ownsStepKeys())
            {
                steps_.stepKey(step, true, ms, shift_);
                return;
            }
            if ((cap & kCaptureSteps) == 0)
                steps_.stepKey(step, true, ms);
            shellKeys |= key;
        }
        else
        {
            if ((shellKeys & key) == 0)
            {
                if (steps_.ownsStepKeys())
                    steps_.stepKey(step, false, ms); // a mode's own key (TRACK LENGTH's held step)
                return;
            }
            shellKeys = static_cast<std::uint16_t>(shellKeys & ~key);
            steps_.stepKey(step, false, ms);
        }
        shell_.forward(e, nowMs);
        return;
    }
    if (isBar(c) && (press || release))
    {
        if (press)
            steps_.barKey(barOf(c) + (shift_ && steps_.maxBars() > base::kStockBarsPerPattern ? 4 : 0));
        return;
    }
    if (c == Control::Back && ! shift_ && press && steps_.back())
    {
        trace("SURFACE back -> length mode off");
        return; // BACK leaves LENGTH / TRACK LENGTH (the screen stays)
    }
    switch (c)
    {
    case Control::PadModeTrack:
    case Control::PadModeMute:
    case Control::PadModeSlice:
    case Control::PadModeScale:
        if (press && c == Control::PadModeTrack && (cap & kNoTrackMode) != 0)
            return; // no TRACK mode, TRACK + pad or mute latch on this screen; a release still ends what began before it
        if (press || release)
            pads_.modeKey(c, press, nowMs);
        return;
    case Control::Scene:
        steps_.sceneKey(press);
        return;
    case Control::Pattern:
        if (press || release)
            steps_.patternKey(press, false);
        return;
    case Control::Play:
        // GATE PLAY: PLAY pressed while the same device holds STOP plays from step 1. The key let go first decides:
        // PLAY cuts the cue, STOP lets it play on.
        if (press)
        {
            gateSource_.reset();
            if (stopHeld_.test(e.source) && perf_.gateStart())
                gateSource_ = e.source;
            else
                perf_.play();
        }
        else if (release && gateSource_ == e.source)
        {
            gateSource_.reset();
            perf_.gateEnd();
        }
        return;
    case Control::Stop:
        if (press)
        {
            perf_.stop();
            stopHeld_.set(e.source);
        }
        else if (release)
        {
            stopHeld_.reset(e.source);
            if (gateSource_ == e.source)
            {
                gateSource_.reset();
                perf_.latchGate();
            }
        }
        return;
    case Control::Rec:
        if ((cap & kCaptureRec) != 0)
            shell_.forward(e, nowMs); // the sampler's REC
        else if (press)
            perf_.toggleRecArm();
        return;
    case Control::ExtUndo:
    case Control::ExtRedo:
        if (press)
        {
            const bool undo = c == Control::ExtUndo;
            if (! shell_.handleEditHistory(undo))
            {
                const bool ok = undo ? perf_.undo() : perf_.redo();
                trace("EDIT %s %s", undo ? "undo" : "redo", ok ? "ok" : "refused");
            }
        }
        return;
    case Control::ExtTap:
        if (press)
            perf_.tap(nowMs);
        return;
    case Control::ExtNudgeDown:
    case Control::ExtNudgeUp:
        if (press || release)
            perf_.nudge(c == Control::ExtNudgeUp ? 1 : -1, press);
        return;
    case Control::ExtErase:
        if (press || release)
            perf_.erase(shell_.selectedTrack(), press);
        return;
    case Control::StripMode:
        if (press)
        {
            // A press while another is still down means that one's release was lost (a MIDI port gone, a dropped
            // event): the new press takes over and the old one neither cycles nor opens the editor.
            stripModeSource_ = e.source;
            ++stripModeHold_;
            stripModeLong_ = stripModeMapped_ = false;
            stripModeShift_ = shift_;
            stripModeDueMs_ = shift_ ? -1 : nowMs + kStripEditorHoldMs;
            stripModeIdleMs_ = shift_ ? -1 : nowMs + kStripMapIdleMs;
            if (shift_)
                perf_.toggleScratchMode();
        }
        else if (release && stripModeSource_ == e.source)
        {
            checkStripMode(nowMs); // a long hold can end between UI frames
            if (! stripModeShift_ && ! stripModeMapped_)
            {
                if (stripModeLong_)
                {
                    if (! shell_.showing(Destination::TouchStrip))
                        shell_.open(Destination::TouchStrip);
                }
                else
                    perf_.nextStripMode();
            }
            trace("RIBBON mode %d%s", perf_.stripMode(), stripModeMapped_ ? " (quick map)" : "");
            endStripMode();
        }
        return;
    case Control::StripHold:
        if (press)
            perf_.toggleStripHold();
        return;
    case Control::Strip:
        // Touch = contact at a position, Value = a move, Release = lifted (the position stays the last touched).
        if (e.kind == Kind::Touch || e.kind == Kind::Value || press)
            perf_.strip(e.value, true);
        else if (release)
            perf_.strip(e.value, false);
        return;
    case Control::MainVolume:
        if (e.kind == Kind::Value)
            perf_.setMainVolume(e.value);
        return;
    case Control::AfsActive:
    case Control::AfsDrive:
    case Control::AfsCutoff:
    case Control::AfsResonance:
    case Control::AfsHpCutoff:
        if (analogFilter)
            analogFilter(e);
        return;
    case Control::UsbStop:
        if (release)
        {
            usbStopDownMs_ = -1;
            ejected_ = false;
            bootmenuExitDownMs_ = -1;
            bootmenuExited_ = false;
        }
        break;
    default: break;
    }
    shell_.forward(e, nowMs);
}

void InputRouter::checkStripMode(double nowMs)
{
    nowMs_ = nowMs;
    if (! stripModeSource_ || stripModeShift_)
        return;
    if (! stripModeLong_ && stripModeDueMs_ >= 0 && nowMs >= stripModeDueMs_)
    {
        stripModeLong_ = true;
        if (! stripModeMapped_ && stripMapHint)
            stripMapHint();
    }
    if (stripModeIdleMs_ >= 0 && nowMs >= stripModeIdleMs_)
    {
        // Held this long with nothing moved: its release was most likely lost. Finish it as a hold would have.
        if (! stripModeMapped_ && ! shell_.showing(Destination::TouchStrip))
            shell_.open(Destination::TouchStrip);
        trace("RIBBON mode hold ended by itself");
        endStripMode();
    }
}

void InputRouter::endStripMode()
{
    stripModeSource_.reset();
    stripModeDueMs_ = stripModeIdleMs_ = -1;
    stripModeLong_ = stripModeMapped_ = stripModeShift_ = false;
}

void InputRouter::stripMapUsed() noexcept
{
    if (! stripMapArmed())
        return;
    stripModeMapped_ = true;
    stripModeIdleMs_ = nowMs_ + kStripMapIdleMs;
}

void InputRouter::frame(double nowMs)
{
    checkStripMode(nowMs);
    {
        const PadStateHold hold(perf_); // a mode the hold time switched, with its silence
        followScreen(); // the screen changed without a key; before the hold time can switch to TRACK
        pads_.tick(nowMs);
        updateSilence();
    }
    if (pendingBack_ && ! shell_.canHoldBackToExit())
        pendingBack_.reset();
    if (pendingBack_ && shift_ && nowMs - backExitDownMs_ >= kBackExitHoldMs)
    {
        pendingBack_.reset();
        trace("SURFACE shift+back held -> exit to bootmenu");
        shell_.exitToBootmenu();
    }
    if (usbStopDownMs_ >= 0 && ! ejected_ && nowMs - usbStopDownMs_ >= kSafeEjectHoldMs)
    {
        ejected_ = true;
        trace("SURFACE usb.stop held -> safe eject");
        shell_.safeEject();
    }
    if (bootmenuExitDownMs_ >= 0 && ! bootmenuExited_ && nowMs - bootmenuExitDownMs_ >= kBootmenuExitHoldMs)
    {
        bootmenuExited_ = true;
        trace("SURFACE shift+usb.stop held -> exit to bootmenu");
        shell_.exitToBootmenu();
    }
}
} // namespace surface
