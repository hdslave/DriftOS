// The lamp model (plan §12.3 LampModel + LampRules; v1 PadController::paintLamps, ScenePatternKeys::lamps and the
// transport lamps): one lamp frame from the surface's state, the transport and the model, once per UI frame. The pads
// follow the ladder of LampRules in the track's LED colour (a muted pad at MUTE LED BRIGHTNESS, SurfaceOptions); the
// step keys show the step entry bar, or the patterns / scenes / length of a SCENE / PATTERN mode; the mode keys, PLAY,
// STOP, REC, SCENE and PATTERN show their state.
#include "surface/InputRouter.h"
#include "surface/ShellPort.h"

#include <algorithm>

namespace surface
{
namespace
{
LampPadMode lampMode(domain::PadMode m, bool muteHeld) noexcept
{
    if (muteHeld)
        return LampPadMode::Solo;
    switch (m)
    {
    case domain::PadMode::Play: return LampPadMode::Play;
    case domain::PadMode::Track: return LampPadMode::Track;
    case domain::PadMode::Mute: return LampPadMode::Mute;
    case domain::PadMode::Slice: return LampPadMode::Slice;
    case domain::PadMode::Scale: return LampPadMode::Scale;
    }
    return LampPadMode::Play;
}
} // namespace

void InputRouter::lamps(LampFrame& f, const LampFeed& feed, double nowMs) const
{
    (void) nowMs; // the states carry their own times; resolve() reads the clock
    ModeLamps m;
    m.padMode = lampMode(pads_.mode(), false); // the mode keys show the mode; MUTE held blinks the MUTE key (solo)
    m.muteHeldSinceMs = pads_.muteHeldSinceMs();
    const auto t = perf_.transport();
    m.recArmed = perf_.recArmed();
    m.recWaiting = t == domain::TransportState::PreCount;
    m.playing = t == domain::TransportState::Playing;
    m.paused = t == domain::TransportState::Paused;
    const auto km = steps_.mode();
    m.sceneMode = km == KeyMode::Scene || km == KeyMode::ScenePatterns;
    m.patternMode = km == KeyMode::Pattern || km == KeyMode::Length;
    m.hold = perf_.stripHold();
    m.stripMode = static_cast<StripMode>(std::clamp(perf_.stripMode(), 0, static_cast<int>(StripMode::Scratch)));
    m.afsActive = feed.afsActive;
    m.over = feed.afsOver;
    modeLamps(m, f);
    const bool stopping = usbStopDownMs_ >= 0 && ! ejected_;
    const auto usb = ! feed.usbMounted ? LampMode::Off
                   : stopping || feed.usbBusy ? LampMode::BlinkFast : LampMode::On;
    f[hal::Control::UsbStop] = {}; // The key's red WAKE UP lamp stays dark while the sampler runs.
    f[hal::Control::UsbConnect] = {usb, lampcolour::green, stopping ? usbStopDownMs_ : 0.0};
    if (pads_.latching()) // mute latch: MUTE and TRACK blink fast while the gesture is open
        f[hal::Control::PadModeMute] = f[hal::Control::PadModeTrack] =
            LampState {LampMode::BlinkFast, lampcolour::white, pads_.latchSinceMs()};
    const auto strip = m.stripMode == StripMode::Scratch && feed.scratchStripLeds && ! perf_.stripTaken()
                           ? *feed.scratchStripLeds : perf_.stripLeds();
    stripLamps(strip, f);

    const int scene = perf_.currentScene();
    const int selected = shell_.selectedTrack();
    const bool anySolo = perf_.anySolo(scene);
    const bool onSelected = pads_.padsShowSelected();
    const auto mode = pads_.latching() ? LampPadMode::Mute : lampMode(pads_.mode(), pads_.muteHeld());
    const auto armed = static_cast<std::uint16_t>(perf_.armedToMute() | perf_.armedToUnmute());
    const bool scalePlayback = mode == LampPadMode::Scale && feed.scaleScene == scene && feed.scaleTrack == selected;
    for (int pad = 0; pad < base::kPads; ++pad)
    {
        const int track = onSelected ? selected : pad;
        const auto look = perf_.track(scene, track);
        PadLamp p;
        p.hasContent = look.hasContent;
        auto led = ledColour(look.colour, options_.padPalette);
        p.lastHitMs = onSelected ? pads_.lastPadHitMs(pad) : pads_.lastTrackHitMs(track);
        if (options_.trigFlash && ! onSelected) // PAD TRIG FLASH: the track's steps and MIDI notes flash its pad too
            p.lastHitMs = std::max(p.lastHitMs, feed.trackTrigMs[static_cast<std::size_t>(track)]);
        if (scalePlayback)
            if (const auto& hit = feed.scaleHitMs[static_cast<std::size_t>(pad)])
                p.lastHitMs = std::max(p.lastHitMs, *hit);
        p.selected = track == selected;
        p.muted = look.muted;
        p.mutedLevel = options_.mutedPadLevel;
        p.soloed = look.soloed;
        p.anySolo = anySolo;
        if (mode == LampPadMode::Scale)
            p.root = feed.linkedScene == scene && feed.linkedTrack == selected
                         ? (feed.linkedRootPads >> pad & 1u) != 0
                         : perf_.scaleRoot(scene, selected, pad);
        else if (mode == LampPadMode::Slice)
        {
            const auto colour = feed.sliceColours[static_cast<std::size_t>(pad)];
            p.inSlices = colour.has_value();
            // SLICE PAD COLOR TRACK COLOR: the track's colour, as stock, but for a slice given a PAD COLOR of its own.
            const bool picked = (feed.sliceColoursPicked >> pad & 1u) != 0;
            if (colour && (picked || ! options_.sliceTrackColour))
                led = ledColour(*colour, options_.padPalette);
        }
        p.rgb = led.rgb;
        p.dimRgb = led.dim;
        f[hal::pad(pad + 1)] = padLamp(mode, p);
        const auto bit = 1u << track;
        if (pads_.latching() && (pads_.latchPicked() & bit) != 0) // mute latch: picked in the open gesture
            f[hal::pad(pad + 1)] = {LampMode::BlinkFast, p.rgb, pads_.latchSinceMs()};
        else if (! pads_.latching() && ! onSelected && (armed & bit) != 0) // armed, waiting for the pass end
            f[hal::pad(pad + 1)] = {LampMode::BlinkSlow, p.rgb, pads_.armSinceMs()};
    }
    steps_.lamps(f, feed.playStep, feed.beatPhase, feed.playing, options_.motionStepLeds, options_.padPalette);
}
} // namespace surface
