// What SAMPLING/EDIT and LIVE SAMPLING know of the sampler (v1 ui/screens/sampling/SamplingHost.h, which the screens
// called directly): view "sampling", kept current by the app's sampling session. Null = no sampler (the screens show
// their empty state; REC still sends its command).
//   hub        the capture hub (ring + status; base/rt/CaptureHub.h): the INPUT meter, the growing take, the ring
//              view. Null until the first REC / arm, or RETRO on with LIVE SAMPLING open, allocated the ring.
//   unsaved    bit t = track t (0-based) of the current scene plays an unsaved take (RECORDED TEMP., SMP-010): the
//              leave question (UID-784)
//   liveTrack  the newest live take's track (0-based; LIVE SAMPLING's header), −1 = none; liveUnsaved = it is not
//              saved yet (UNSAVED TAKE, UID-789); otherLiveUnsaved = another live take, in any scene, is not
//   liveTakes  bit t = track t of the current scene holds a live take (one per track: several record at once);
//              renameTracks / normalizeTracks / overdubTracks / undoLayerTracks = the available take tools
//   overdubTrack  the track an OVERDUB is armed, recording or mixing on (−1 = none; one at a time): overdubActive =
//              armed or recording, overdubBuilding = its pass being mixed into the take
//   liveSources  each track's input for its live takes (live.source; model/InputCodes.h, 3 = RESAMPLE): LIVE
//              SAMPLING's SOURCE shows its track's
//   bpm / ppq / playing   the transport (the ring view's bar lines; stopped = frozen); bpm = the tempo the bars run
//              at: a followed source's as the BPM readout shows it, else the stored tempo
//   settings   the session values the screens' columns show (sampling.* / live.*: no catalogue row, v1 session
//              state), indexed by SamplingSetting; the screens write them with `sampling.set` (sampling/Commands.md)
#pragma once

#include "base/Limits.h"
#include "base/rt/CaptureHub.h"
#include "gui/core/UiState.h"

#include <array>
#include <cstdint>

namespace gui::screens
{
enum SamplingSetting : int
{
    kSmpSource,       // sampling.source     0 LINE IN, 1 L, 2 R, 3 RESAMPLE, 4 … USB, 52 … tracks (model/InputCodes.h)
    kSmpThreshold,    // sampling.threshold  0 OFF, 1 … 41 = −60 … −20 dB, 42 PLAY
    kSmpLength,       // sampling.length     0 OFF, 1 … 8 BAR
    kSmpQuantize,     // sampling.quantize   0 OFF, 1 / 2 / 4 / 8 / 16 BEATS
    kLiveTrack,       // live.track          0–15
    kLiveLength,      // live.length         0 … 7 fixed beats, 8 MANUAL, 9 TRACK CYCLE
    kLiveLoopAfterRec, // live.loopAfterRec  0 / 1
    kLiveNudge,       // live.nudge          frames
    kLiveRetro,       // live.retro          0 OFF, 1 ON: REC keeps the window of buffered audio shown on screen
    kLiveMonitor,     // live.monitor        INPUT MONITOR 0 OFF, 1 ON: the input is heard while LIVE SAMPLING is open
    kLiveStart,       // live.start          base::capture::LiveStart
    kSamplingSettings
};
// v1's defaults (core/params/catalogue/sampling.cpp, samplingui.cpp); LIVE SAMPLING's are the stock unit's: REC LENGTH
// 4 BEATS, LOOP AFTER REC ON, INPUT MONITOR OFF.
inline constexpr std::array<float, kSamplingSettings> kSamplingDefaults = {{0, 0, 0, 0, 0, 4, 1, 0, 0, 0, 0}};

// SAMPLING/EDIT's selection: the stretch of the selected track's sample its edits act on, apart from what PLAYBACK
// plays (as on the stock unit). It is the whole sample when the screen opens, and it is not saved. BAR and BPM describe
// it: the one set last is held (`holdBpm`), the other follows the selection's length.
struct SamplingSelection
{
    int track = -1; // 0-based; −1 = no sample
    std::int64_t start = 0, end = 0;
    double bars = 0, bpm = 0;
    bool holdBpm = false;
    bool known = false; // false: BAR and BPM are the guess TIME STRETCH would make
    double sourceBpm = 0; // the track override, independent of moving the selection after setting BAR
};

struct SamplingView
{
    const base::capture::CaptureHub* hub = nullptr;
    std::uint32_t unsaved = 0; // bit t = track t of the current scene
    int finishingTrack = -1; // capture complete, awaiting the next frame to build the take
    int liveTrack = -1;
    bool liveUnsaved = false, otherLiveUnsaved = false; // another live take, in any scene
    std::uint32_t liveTakes = 0, renameTracks = 0, normalizeTracks = 0, overdubTracks = 0, undoLayerTracks = 0;
    int overdubTrack = -1;
    bool overdubActive = false, overdubBuilding = false;
    std::array<std::uint8_t, 16> liveSources {};
    double bpm = 120, ppq = 0;
    bool playing = false;
    std::array<float, kSamplingSettings> settings = kSamplingDefaults;
    SamplingSelection selection;
};

// SAMPLING/EDIT's take waiting or recording (track 0 = none), whatever scene, track and screen are shown.
inline TakeInFlight takeInFlight(const base::capture::CaptureHub* hub) noexcept
{
    using base::capture::RecState;
    if (hub == nullptr)
        return {};
    const auto& s = hub->status;
    const auto state = static_cast<RecState>(s.state.load(std::memory_order_acquire));
    if (state != RecState::Standby && state != RecState::Recording)
        return {};
    return {(s.takeScene.load(std::memory_order_relaxed) & (base::kScenes - 1)) + 1,
            (s.takeTrack.load(std::memory_order_relaxed) & (base::kTracks - 1)) + 1, state == RecState::Recording};
}
// The toast that refuses another REC, a live arm or a SOURCE change meanwhile. `scene` = the one shown (1–16).
inline FixedText<56> takeBusyText(const TakeInFlight& t, int scene) noexcept
{
    FixedText<56> text;
    const char* state = t.recording ? "recording" : "armed";
    if (t.scene == scene)
        text.format("Track %d is %s. Stop it first", t.track, state);
    else
        text.format("Scene %d track %d is %s. Stop it first", t.scene, t.track, state);
    return text;
}
} // namespace gui::screens
