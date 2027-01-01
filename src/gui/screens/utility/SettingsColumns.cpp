#include "gui/screens/utility/SettingsColumns.h"
#include "base/NoteRouting.h"

#include "base/BarSelection.h"
#include "base/Compiler.h"
#include "params/Display.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iterator>

namespace gui::screens::utility
{
namespace
{
using Kind = ColumnSpec::Kind;

int put(char* buf, int n, const char* fmt, ...) APP_PRINTF_FORMAT(3, 4);
int put(char* buf, int n, const char* fmt, ...)
{
    std::va_list args;
    va_start(args, fmt);
    const int r = std::vsnprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), fmt, args);
    va_end(args);
    return r;
}

// An enum's labels from value 0 (ColumnSpec::ctx of an Enum / Bool setting).
struct Labels
{
    const std::string_view* text;
    int count;
};

int formatLabel(const void* ctx, float v, char* buf, int n) noexcept
{
    const auto& l = *static_cast<const Labels*>(ctx);
    const long i = std::lround(v);
    if (i < 0 || i >= l.count)
        return put(buf, n, "%ld", i);
    const auto s = l.text[i];
    return put(buf, n, "%.*s", static_cast<int>(s.size()), s.data());
}
int formatInteger(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%ld", std::lround(v));
}
// v1 ParamSpec::formatValue + " unit" (SettingsList valueText).
int formatSamples(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%ld smp", std::lround(v));
}
int formatDefault5(const void*, float v, char* buf, int n) noexcept // "5 (Default)" (utility.md)
{
    const long i = std::lround(v);
    return i == 5 ? put(buf, n, "%ld (Default)", i) : put(buf, n, "%ld", i);
}
int formatUtcOffset(const void*, float v, char* buf, int n) noexcept
{
    const int minutes = static_cast<int>(std::lround(v));
    const int magnitude = std::abs(minutes);
    return put(buf, n, "UTC%c%02d:%02d", minutes < 0 ? '-' : '+', magnitude / 60, magnitude % 60);
}
int formatOffsetMs(const void*, float v, char* buf, int n) noexcept // CLOCK OFFSET "+0 ms" (v1 midi.cpp formatMs)
{
    return put(buf, n, "%+d ms", static_cast<int>(v < 0 ? v - 0.5f : v + 0.5f));
}
int formatChannel(const void*, float v, char* buf, int n) noexcept // CHANNEL MAPPING "OFF" / "CH 3"
{
    const long c = std::lround(v);
    return c <= 0 ? put(buf, n, "OFF") : put(buf, n, "CH %ld", c);
}
int formatNormalised(const void*, float v, char* buf, int n) noexcept // ribbon.userTop / userBottom (0–1, v1 "%.1f")
{
    return put(buf, n, "%.1f", static_cast<double>(v));
}
int formatAtSensitivity(const void*, float v, char* buf, int n) noexcept // AT SENSITIVITY "8 (Default)"
{
    const long i = std::lround(v);
    return i == params::display::aftertouch::kSensitivityNeutral ? put(buf, n, "%ld (Default)", i)
                                                                 : put(buf, n, "%ld", i);
}
int formatAtThreshold(const void*, float v, char* buf, int n) noexcept // AT THRESHOLD "OFF" / "12"
{
    const long i = std::lround(v);
    return i <= 0 ? put(buf, n, "OFF") : put(buf, n, "%ld", i);
}

// ---- labels (v1 catalogue wording) ----
constexpr std::string_view kOffOn[] = {"OFF", "ON"};
constexpr std::string_view kClockFormat[] = {"OFF", "12-HOUR (AM/PM)", "24-HOUR"};
constexpr std::string_view kEnable[] = {"DISABLE", "ENABLE"};                                   // ProjectSettings.cpp
constexpr std::string_view kSyncSource[] = {"INTERNAL", "MIDI CLOCK", "PRO DJ LINK", "AUDIO IN", "ABLETON LINK"}; // SYN-010, A p.13; v2
constexpr std::string_view kPdjlMaster[] = {"AUTO", "PLAYER 1", "PLAYER 2", "PLAYER 3", "PLAYER 4"}; // A p.72
constexpr std::string_view kPdjlSync[] = {"BPM", "BEAT", "BAR"};                                 // A p.73
constexpr std::string_view kClockLoss[] = {"KEEP TEMPO", "STOP"};                               // SYN-013
constexpr std::string_view kPortMode[] = {"OUT", "OUT+MERGE A", "OUT+MERGE B", "THRU A", "THRU B"}; // MID-002
constexpr std::string_view kLink[] = {"START/STOP SYNC OFF", "START/STOP SYNC ON"};             // SYN-014
constexpr std::string_view kCurve[] = {"HARD 3", "HARD 2", "HARD 1", "LINEAR", "SOFT 1", "SOFT 2", "SOFT 3", "FIXED"};
constexpr std::string_view kResponse[] = {"IMMEDIATELY", "OVER 1sec"};                          // SET-016
constexpr std::string_view kTrackMode[] = {"STANDARD", "SILENT", "SHIFT+PAD"};                 // own: PadModes
constexpr std::string_view kMonitor[] = {"Master + Headphones", "Master", "Headphones"};        // SEQ-045
constexpr std::string_view kPreCount[] = {"OFF", "1 BAR", "2 BARS"};                            // SEQ-044
constexpr std::string_view kBrightness[] = {"NORMAL", "DIMMED 1", "DIMMED 2", "DIMMED 3"};      // UI-159
constexpr std::string_view kMutedBrightness[] = {"OFF", "FAINT", "LOW", "MEDIUM", "HIGH"};      // own: mutedPadLevel
constexpr std::string_view kPadPalette[] = {"STOCK", "SOFT", "AMBER"};                       // own: surface::PadPalette
constexpr std::string_view kSlicePadColour[] = {"PER SLICE", "TRACK COLOR"};                   // own: LampModel
constexpr std::string_view kBpmPolicy[] = {"APPLY", "ASK", "IGNORE"};                           // SCN-005
constexpr std::string_view kAutosave[] = {"OFF", "1 min", "5 min"};                             // PRJ-030
constexpr std::string_view kSaveTo[] = {"USB STICK", "INTERNAL"};
constexpr std::string_view kTheme[] = {"DARK", "LIGHT", "DRIFTOS", "SP-16 CLASSIC", "NOIR", "CLOUD POP"}; // Skin.h
constexpr std::string_view kSwitchMode[] = {"RESTART", "CONTINUE"};                             // SCN-025
constexpr std::string_view kSongEnd[] = {"STOP", "LOOP"};                                       // ARR-005
constexpr std::string_view kApplyTo[] = {"HELD PADS", "SELECTED TRACK", "ALL TRACKS"};          // RIB-002
constexpr std::string_view kPitchMode[] = {"BIPOLAR", "UP"};                                     // model::ribbon::PitchMode
constexpr std::string_view kStretch[] = {"WSOLA", "PVOC", "NONE", "TWO BAND"};
constexpr std::string_view kBuffer[] = {"64", "128", "256", "512"};
constexpr std::string_view kPairs[] = {"OFF", "1/2", "3/4", "5/6", "7/8", "9/10", "11/12", "13/14", "15/16"}; // MIX-032
constexpr std::string_view kMuteMemory[] = {"PATTERN", "SCENE"}; // model::mutes::Memory
constexpr std::string_view kXyInvert[] = {"OFF", "X", "Y", "BOTH"};
constexpr std::string_view kPluginThru[] = {"OFF", "TRACK 1", "TRACK 2", "TRACK 3", "TRACK 4", "TRACK 5", "TRACK 6", "TRACK 7", "TRACK 8", "TRACK 9", "TRACK 10", "TRACK 11", "TRACK 12", "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16", "MIDI 1", "MIDI 2", "MIDI 3", "MIDI 4", "MIDI 5", "MIDI 6", "MIDI 7", "MIDI 8", "MIDI 9", "MIDI 10", "MIDI 11", "MIDI 12", "MIDI 13", "MIDI 14", "MIDI 15", "MIDI 16"};
constexpr std::string_view kPluginCapture[] = {"THIS TRACK", "TRACK 1", "TRACK 2", "TRACK 3", "TRACK 4", "TRACK 5", "TRACK 6", "TRACK 7", "TRACK 8", "TRACK 9", "TRACK 10", "TRACK 11", "TRACK 12", "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16", "BY CHANNEL", "SPLIT PARTS"};
constexpr std::string_view kProgramScopes[] = {"SCENE", "PATTERN"};
constexpr std::string_view kTrashAutoEmpty[] = {"OFF", "7 DAYS", "30 DAYS"}; // the SP-16 APP's own choices
constexpr std::string_view kWaveStyle[] = {"STANDARD", "TWO TONE"}; // gui::WaveStyle
constexpr std::string_view kRecOffLane[] = {"TURN ON", "LEAVE OFF"}; // domain::Recorder::setOffLaneTurnsOn
constexpr std::string_view kSequenceFollow[] = {"AUTO", "OFF", "ON"}; // base::SequenceFollow
constexpr std::string_view kBarMode[] = {"4 BARS", "8 BARS"}; // model::BarMode
constexpr std::string_view kChainOrder[] = {"LEFT TO RIGHT", "ORDER HELD"}; // surface::StepKeys::setChainAsHeld
constexpr std::string_view kNoteStart[] = {"STEP", "ROLL"}; // the SEQUENCE screen's own two views
constexpr std::string_view kTouchResponse[] = {"ON TOUCH", "ON RELEASE"}; // gui::UiContext::touchOnRelease
constexpr std::string_view kPreviewMonitor[] = {"MASTER + HEADPHONES", "HEADPHONES"}; // Engine::setPreviewPhonesOnly

#define APP_LABELS(name, array) constexpr Labels name {array, static_cast<int>(std::size(array))};
APP_LABELS(lOffOn, kOffOn)
APP_LABELS(lClockFormat, kClockFormat)
APP_LABELS(lEnable, kEnable)
APP_LABELS(lSyncSource, kSyncSource)
APP_LABELS(lClockLoss, kClockLoss)
APP_LABELS(lPdjlMaster, kPdjlMaster)
APP_LABELS(lPdjlSync, kPdjlSync)
APP_LABELS(lPortMode, kPortMode)
APP_LABELS(lLink, kLink)
APP_LABELS(lCurve, kCurve)
APP_LABELS(lResponse, kResponse)
APP_LABELS(lTrackMode, kTrackMode)
APP_LABELS(lMonitor, kMonitor)
APP_LABELS(lPreCount, kPreCount)
APP_LABELS(lBrightness, kBrightness)
APP_LABELS(lMutedBrightness, kMutedBrightness)
APP_LABELS(lPadPalette, kPadPalette)
APP_LABELS(lSlicePadColour, kSlicePadColour)
APP_LABELS(lBpmPolicy, kBpmPolicy)
APP_LABELS(lAutosave, kAutosave)
APP_LABELS(lSaveTo, kSaveTo)
APP_LABELS(lTheme, kTheme)
APP_LABELS(lSwitchMode, kSwitchMode)
APP_LABELS(lSongEnd, kSongEnd)
APP_LABELS(lApplyTo, kApplyTo)
APP_LABELS(lPitchMode, kPitchMode)
constexpr std::string_view kRepeatZones[] = {"4 (1/4-1/32)", "6 (+TRIPLETS)", "8 (1/2-1/64)"};
APP_LABELS(lRepeatZones, kRepeatZones)
constexpr std::string_view kRepeatPriority[] = {"HELD PADS", "STRIP ACTS ON"};
APP_LABELS(lRepeatPriority, kRepeatPriority)
constexpr std::string_view kRepeatVelocity[] = {"PRESSURE", "FIXED"};
APP_LABELS(lRepeatVelocity, kRepeatVelocity)
constexpr std::string_view kScratchLaw[] = {"VELOCITY", "DIRECT"};
APP_LABELS(lScratchLaw, kScratchLaw)
constexpr std::string_view kCodecBuffer[] = {"64 x 2", "64 x 3", "128 x 2", "128 x 3"}; // app::kCodecBuffers
APP_LABELS(lCodecBuffer, kCodecBuffer)
constexpr std::string_view kFxRest[] = {"OFF", "-100 dB", "-90 dB", "-80 dB"};
APP_LABELS(lFxRest, kFxRest)
constexpr std::string_view kNetTransport[] = {"DriftNet", "VBAN / EMBERLINE"};
APP_LABELS(lNetTransport, kNetTransport)
constexpr std::string_view kDriftNet[] = {"OFF", "MAC IP", "MULTICAST", "AUTO"};
APP_LABELS(lDriftNet, kDriftNet)
constexpr std::string_view kNetworkBuses[] = {"AUTO", "OFF", "ON"};
APP_LABELS(lNetworkBuses, kNetworkBuses)
constexpr std::string_view kNetworkMaster[] = {"POST DSI", "PRE DSI"};
APP_LABELS(lNetworkMaster, kNetworkMaster)
APP_LABELS(lStretch, kStretch)
APP_LABELS(lBuffer, kBuffer)
APP_LABELS(lPairs, kPairs)
APP_LABELS(lMuteMemory, kMuteMemory)
APP_LABELS(lPluginThru, kPluginThru)
APP_LABELS(lPluginCapture, kPluginCapture)
APP_LABELS(lXyInvert, kXyInvert)
APP_LABELS(lProgramScope, kProgramScopes)
APP_LABELS(lTrashAutoEmpty, kTrashAutoEmpty)
APP_LABELS(lWaveStyle, kWaveStyle)
APP_LABELS(lRecOffLane, kRecOffLane)
APP_LABELS(lBarMode, kBarMode)
APP_LABELS(lSequenceFollow, kSequenceFollow)
APP_LABELS(lChainOrder, kChainOrder)
APP_LABELS(lNoteStart, kNoteStart)
APP_LABELS(lTouchResponse, kTouchResponse)
APP_LABELS(lPreviewMonitor, kPreviewMonitor)
#undef APP_LABELS
// AFTERTOUCH FEEL (own design, model/AftertouchLaw.h): the curves without FIXED, the AT ATTACK / AT RELEASE choices.
namespace at = params::display::aftertouch;
constexpr Labels lAtCurve {kCurve, static_cast<int>(std::size(kCurve)) - 1};
constexpr Labels lAtAttack {at::kAttackLabels.data(), at::kAttackChoices};
constexpr Labels lAtRelease {at::kReleaseLabels.data(), at::kReleaseChoices};
constexpr Labels lAtPlaceRelease {at::kPlaceReleaseLabels.data(), at::kReleaseChoices};

// An enum (v1 ParamType::Enum) or a switch (ParamType::Bool: OFF / ON) of `labels`, default `def`.
constexpr Setting choice(std::string_view key, std::string_view label, const Labels& l, float def,
                         Kind kind = Kind::Enum)
{
    Setting s {};
    s.key = key;
    s.column.label = label;
    s.column.kind = kind;
    s.column.minValue = 0;
    s.column.maxValue = static_cast<float>(l.count - 1);
    s.column.format = &formatLabel;
    s.column.ctx = &l;
    s.defaultValue = def;
    return s;
}
constexpr Setting integer(std::string_view key, std::string_view label, float lo, float hi, float def,
                          int (*format)(const void*, float, char*, int) noexcept = &formatInteger, float coarse = 1,
                          float fine = 1)
{
    Setting s {};
    s.key = key;
    s.column.label = label;
    s.column.kind = Kind::Integer;
    s.column.minValue = lo;
    s.column.maxValue = hi;
    s.column.coarseStep = coarse;
    s.column.fineStep = fine;
    s.column.format = format;
    s.defaultValue = def;
    return s;
}
constexpr Setting channelMap(std::string_view key, std::string_view label)
{
    auto s = integer(key, label, 0, base::kMidiChannels, 1, &formatChannel);
    s.trackDefault = true;
    return s;
}
constexpr Setting normalised(std::string_view key, std::string_view label, float def)
{
    Setting s {};
    s.key = key;
    s.column.label = label;
    s.column.kind = Kind::Continuous;
    s.column.minValue = 0;
    s.column.maxValue = 1;
    s.column.coarseStep = 0.01f;
    s.column.fineStep = 0.001f;
    s.column.format = &formatNormalised;
    s.defaultValue = def;
    return s;
}

int formatXyCc(const void*, float v, char* buf, int n) noexcept
{
    return v < 0 ? put(buf, n, "OFF") : put(buf, n, "CC %d", static_cast<int>(v));
}

constexpr Setting kSettings[] = {
    choice("browse.preview", "PREVIEW", lOffOn, 1, Kind::Bool),
    integer("browse.previewVolume", "PREVIEW VOLUME", 0, 127, 50),
    // BROWSE / FILES SETTING › PREVIEW MONITOR: the preview on MAIN and the headphones, or the headphones only.
    choice("browse.previewMonitor", "PREVIEW MONITOR", lPreviewMonitor, 0),
    // ---- the project's MIDI switches and channel maps (v1 ProjectSettings: saved with the project, undoable)
    choice("midi.in.clock", "CLOCK", lEnable, 1),
    choice("midi.in.startStop", "START/STOP/CONTINUE", lEnable, 1),
    choice("midi.in.noteCc", "NOTE/CC", lEnable, 1),
    choice("midi.in.songPosition", "SONG POSITION", lEnable, 1),
    choice("midi.out.clock", "CLOCK", lEnable, 1),
    choice("midi.out.startStop", "START/STOP/CONTINUE", lEnable, 1),
    choice("midi.out.noteCc", "NOTE/CC", lEnable, 1),
    choice("midi.out.songPosition", "SONG POSITION", lEnable, 1),
    integer("midi.out.xyChannel", "XY MIDI CHANNEL", 0, 16, 0, &formatChannel),
    integer("midi.out.xyX", "XY X CC", -1, 119, 85, &formatXyCc),
    integer("midi.out.xyY", "XY Y CC", -1, 119, 86, &formatXyCc),
    integer("midi.out.xyTouch", "XY TOUCH CC", -1, 119, -1, &formatXyCc),
    choice("midi.out.xyInvert", "XY REVERSE", lXyInvert, 0),
    integer("midi.out.padX", "X CC", -1, 119, 85, &formatXyCc),
    integer("midi.out.padY", "Y CC", -1, 119, 86, &formatXyCc),
    integer("midi.out.padTouch", "TOUCH CC", -1, 119, -1, &formatXyCc),
    choice("midi.out.padInvert", "REVERSE", lXyInvert, 0),
    choice("midi.out.pluginThru", "NOTE THRU", lPluginThru, 0),
    integer("midi.out.notesTo", "NOTES TO", 0, base::kLastPart, 0),
    choice("midi.out.pluginCapture", "CAPTURE TO", lPluginCapture, 0),
    choice("midi.out.programScope", "PROGRAM CHANGE", lProgramScope, 0),
    channelMap("midi.in.channel", "RECEIVE CH"),
    channelMap("midi.out.channel", "SEND CH"),
    // ---- MIDI / sync preferences (v1 midi.cpp, settings.cpp, Prefs.cpp)
    choice("midi.syncSource", "SYNC SOURCE", lSyncSource, 0),
    integer("midi.syncPort", "SYNC PORT", 1, 8, 1),
    choice("midi.clockLoss", "CLOCK LOSS", lClockLoss, 0),
    choice("midi.clockWhileStopped", "CLOCK WHILE STOPPED", lOffOn, 0, Kind::Bool),
    // A machine setting (not "midi.in.": the project does not store it): MIDI IN keys play MIDI / AS-1 tracks.
    choice("midi.inToMidiTracks", "MIDI IN TO MIDI TRACKS", lOffOn, 1, Kind::Bool),
    choice("midi.portIn", "IN", lOffOn, 1),
    choice("midi.portMode", "PORT MODE", lPortMode, 0),
    integer("midi.portOffset", "PORT OFFSET", -50, 50, 0, &formatOffsetMs),
    choice("settings.linkStartStop", "LINK SETTING", lLink, 0),
    choice("pdjl.master", "MASTER PLAYER", lPdjlMaster, 0),
    choice("pdjl.syncMode", "PRO DJ LINK SYNC SETTING", lPdjlSync, 2),
    integer("sync.audioOffset", "AUDIO IN OFFSET", -50, 50, 0, &formatOffsetMs), // v2: AUDIO IN (app/AudioBeatSync)
    // v2: the input AUDIO INPUT BPM and the AUDIO IN sync hear (an input code, model/InputCodes.h; 0 = LINE IN).
    integer("sync.audioSource", "AUDIO IN SOURCE", 0, 51, 0),
    // ---- pads, metronome, lamps (v1 track.cpp, settings.cpp, transport.cpp)
    // No PAD VELOCITY: as on the stock unit, each track decides with TRACK SETTING VELOCITY (env.velocitySensitive);
    // PAD CURVE FIXED plays every pad at one velocity. A saved pads.velocity is ignored.
    choice("pads.velocityCurve", "PAD CURVE", lCurve, 3),
    integer("pads.threshold", "PAD THRESHOLD", 1, 16, 5, &formatDefault5),
    integer("pads.sensitivity", "PAD SENSITIVITY", 1, 16, 5, &formatDefault5),
    choice("pads.shiftLatch", "SHIFT LATCH", lOffOn, 0, Kind::Bool),
    choice("pads.modeSelectResponse", "PAD MODE SELECT RESPONSE", lResponse, 0),
    // TRACK MODE (own, surface::PadModes::setSilentTrack / InputRouter): STANDARD, TRACK mode's pads play and select
    // their track; SILENT, they only select it, TRACK + pad selects from any mode, and a temporary mode turned off
    // returns to the TRACK or PLAY it was entered from; SHIFT+PAD, TRACK mode's SHIFT + pad selects that track
    // without a sound and stays on the screen (instead of pausing the track). In PLAY the pads never select (as on the
    // stock unit).
    choice("pads.trackMode", "TRACK MODE", lTrackMode, 0),
    choice("transport.metronomeMonitor", "METRONOME MONITOR", lMonitor, 0),
    integer("transport.metronomeVolume", "METRONOME VOLUME", 0, 127, 100),
    choice("transport.preCount", "PRE-COUNT", lPreCount, 0),
    // STOP BUTTON (own, machine settings): what the first STOP press cuts. The sequence stops; one-shots and FX tails
    // go on until the second press. FIRST PRESS CUTS LOOPS ON (the default, engine::Engine::setStopCutsLoops):
    // looping samples fade; OFF, they play on until the second press. FIRST PRESS CUTS REPEAT ON (the default,
    // Engine::setStopCutsRepeat): the strip's REPEAT stops; OFF, it goes on until the second press. FIRST PRESS CUTS
    // ALL ON (domain::Performer::setStopCutsAll): the first press is the hard stop, every voice, FX tail and REPEAT.
    choice("transport.stopCutsLoops", "FIRST PRESS CUTS LOOPS", lOffOn, 1, Kind::Bool),
    choice("transport.stopCutsRepeat", "FIRST PRESS CUTS REPEAT", lOffOn, 1, Kind::Bool),
    choice("transport.stopCutsAll", "FIRST PRESS CUTS ALL", lOffOn, 0, Kind::Bool),
    choice("lamps.brightness", "PAD/BUTTON BRIGHTNESS", lBrightness, 0),
    // Own, beside it: a muted pad OFF (the default) or a steady light in its track colour, under PAD/BUTTON BRIGHTNESS
    // like every lamp (surface::mutedPadLevel; app/SurfaceHost).
    choice("lamps.mutedBrightness", "MUTE LED BRIGHTNESS", lMutedBrightness, 0),
    choice("lamps.motionSteps", "MOTION STEP LEDS", lOffOn, 0, Kind::Bool),
    // PAD PALETTE (own): the light of the PAD COLORs on the pads and step keys, as on the stock unit (STOCK, the
    // default), paler (SOFT) or all one color (AMBER). The screen keeps its theme's (surface::ledColour).
    choice("lamps.padPalette", "PAD PALETTE", lPadPalette, 0),
    // SLICE PAD COLOR (own): in SLICE pad mode each pad lights in the track's colour (TRACK COLOR, the default: as
    // stock, and a palette of sixteen would look like TRACK mode's pads) or in its slice's (PER SLICE). A slice given a
    // PAD COLOR of its own shows it either way (surface::LampModel; app/SurfaceHost).
    choice("lamps.slicePadColour", "SLICE PAD COLOR", lSlicePadColour, 1),
    // Flash on steps and MIDI notes as well as presses in PLAY, TRACK and MUTE (surface::LampModel).
    choice("lamps.trigFlash", "PAD TRIG FLASH", lOffOn, 1, Kind::Bool),
    // ---- the display and power (manual p.43–44; app/PowerHost, domain/PowerPolicy)
    integer("system.lcdBrightness", "LCD BRIGHTNESS", 1, 5, 3),
    choice("system.screenSaver", "SCREEN SAVER", lOffOn, 1, Kind::Bool),
    choice("system.autoStandby", "AUTO STANDBY", lOffOn, 1, Kind::Bool),
    // ---- behaviour and display (v1 scene.cpp, project.cpp, settings.cpp, arrangement.cpp, ribbon.cpp, fx.cpp)
    choice("scene.bpmPolicy", "SCENE BPM", lBpmPolicy, 0),
    choice("project.resume", "RESUME", lOffOn, 1, Kind::Bool),
    choice("settings.autosave", "AUTOSAVE", lAutosave, 1),
    choice("storage.saveTo", "SAVE TO", lSaveTo, 0), // where new files go (app/SavePlace.h)
    // A project is one folder with everything in it (domain/ProjectSamples.h). OFF: SAVE leaves the samples where they are.
    choice("storage.copySamples", "COPY SAMPLES INTO PROJECT", lOffOn, 1, Kind::Bool),
    choice("ui.theme", "THEME", lTheme, 3), // SP-16 CLASSIC unless a theme is saved
    choice("ui.envAutoZoom", "AMP ENV AUTO ZOOM", lOffOn, 0),
    choice("ui.showDsp", "DSP USAGE", lOffOn, 0),
    choice("ui.showRam", "RAM USAGE", lOffOn, 0), // own: the memory in use, in the status row (app/RamReadout)
    // v2: the platform's CPU / SoC temperature in the status row (app/TemperatureReadout), where it has a sensor.
    choice("ui.showCpuTemp", "CPU TEMP", lOffOn, 0),
    choice("clock.format", "CLOCK DISPLAY", lClockFormat, 0),
    choice("clock.network", "NETWORK TIME", lOffOn, 0, Kind::Bool),
    integer("clock.utcOffset", "UTC OFFSET", -720, 840, 0, &formatUtcOffset, 60, 15),
    // How sample waveforms are drawn (gui::WaveStyle, gui/widgets/WaveformEditor.h WaveLook): STANDARD by default.
    choice("ui.waveStyle", "WAVEFORM STYLE", lWaveStyle, 0),
    // TRACK MENU: the FX cards' icons move with their effect while the track sounds (trackmenu/FxIconMotion.h): ON.
    choice("ui.fxIconAnim", "ANIMATED FX ICONS", lOffOn, 1),
    // TRACK TRIG FLASH (own, requested: "toggle to disable on screen track flash on trig"): ON (the default, and what
    // older settings files get), HOME's and TRACK SETTING's track tiles flash in the track colour on a trigger; OFF, they
    // stay still (gui::TrackGrid).
    choice("ui.trackTrigFlash", "TRACK TRIG FLASH", lOffOn, 1, Kind::Bool),
    // Names wider than their room (track and sample names, TRACK MENU's FX and PLUGIN cards) scroll, in every theme:
    // ON. OFF shortens them in the middle (gui::UiContext::scrollNames).
    choice("ui.scrollNames", "SCROLL NAMES", lOffOn, 1),
    // BOOT FILM (gui/film/Player.h): ON, the film plays at start-up. A press or a touch ends it; OFF, HOME comes at once.
    choice("ui.bootFilm", "BOOT FILM", lOffOn, 1, Kind::Bool),
    // TOUCH BUTTON RESPONSE (after tristantinus's SP-16 APP; gui::UiContext::touchOnRelease): ON TOUCH, the header's,
    // the rail's and messages' buttons act on the touch (UID-155); ON RELEASE, on the lift inside them, as on stock.
    choice("ui.touchRelease", "TOUCH BUTTON RESPONSE", lTouchResponse, 0),
    choice("scene.switchMode", "SWITCH MODE", lSwitchMode, 0),
    choice("arrangement.loop", "ARRANGEMENT END", lSongEnd, 0),
    choice("ribbon.applyTo", "STRIP ACTS ON", lApplyTo, params::display::ribbon::kDefaultApplyTo),
    choice("ribbon.pitchMode", "PITCH MODE", lPitchMode, params::display::ribbon::kDefaultPitchMode),
    choice("ribbon.repeatZones", "REPEAT ZONES", lRepeatZones, 0),
    choice("ribbon.repeatPriority", "REPEAT PRIORITY", lRepeatPriority, 0),
    // REPEAT VELOCITY (own, machine setting; engine::mod::Ribbon::setRepeatFixedVelocity): PRESSURE, the default, gives
    // each later repeat the held pad's current pressure; FIXED plays every repeat at the press's strike velocity.
    choice("ribbon.repeatVelocity", "REPEAT VELOCITY", lRepeatVelocity, 0),
    choice("ribbon.scratchLaw", "SCRATCH LAW", lScratchLaw, 0),
    // USER2 XY FX (own, EngineBridge RibbonStrip): with USER2 the touch strip plays the current XY FX (X and Y along
    // the strip, like XY FX's own STRIP) instead of the USER2 items.
    choice("ribbon.user2Xy", "USER2 XY FX", lOffOn, 0, Kind::Bool),
    choice("fx.restartLfoOnPlay", "RESTART FX LFOS ON PLAY", lOffOn, 1, Kind::Bool),
    // MUTE / SOLO MEMORY (after tristantinus's SP-16 APP; model/MuteLayers.h): mutes and solos kept per pattern or per
    // scene. Saved projects play the same either way.
    choice("seq.muteMemory", "MUTE / SOLO MEMORY", lMuteMemory, 0),
    // MOTION RECORD into a lane that is OFF (domain::Recorder): the recorded point turns the lane ON, as it always did,
    // or the lane stays OFF and keeps the point for when it is turned ON.
    choice("motion.recOffLane", "REC INTO OFF LANE", lRecOffLane, 0),
    // BAR MODE (model/BarMode.h): 8 BARS, patterns of up to 128 steps with SHIFT + BAR for bars 5-8; 4 BARS works as
    // stock, every pattern plays and shows at most its first 64 steps (a longer LENGTH is kept for 8 BARS).
    choice("seq.barMode", "BAR MODE", lBarMode, 1),
    choice(base::BarSelection::kFollowSetting, "SEQUENCE FOLLOW", lSequenceFollow, 0),
    // CHAIN ORDER (surface::StepKeys): how the pattern keys held together play, from the left key to the right one or
    // in the order they went down.
    choice("seq.chainOrder", "CHAIN ORDER", lChainOrder, 0),
    // The view SEQUENCE opens in on a MIDI, AS-1 or PLUGIN track. A drum plug-in's track opens in ROLL either way.
    choice("seq.noteStart", "NOTE TRACKS OPEN IN", lNoteStart, 0),
    // ---- AUDIO DEVICE (v1 settings.cpp, sampling.cpp)
    choice("driftnet.transport", "PROTOCOL", lNetTransport, 0),
    choice("driftnet.mode", "CONNECTION", lDriftNet, 3),
    choice("driftnet.buses", "STEREO BUSES", lNetworkBuses, 0),
    choice("driftnet.stereo", "STEREO TRACKS", lNetworkBuses, 0),
    choice("driftnet.master", "NETWORK MASTER", lNetworkMaster, 0),
    integer("driftnet.ip1", "MAC IP 1", 0, 223, 0, &formatInteger),
    integer("driftnet.ip2", "MAC IP 2", 0, 255, 0, &formatInteger),
    integer("driftnet.ip3", "MAC IP 3", 0, 255, 0, &formatInteger),
    integer("driftnet.ip4", "MAC IP 4", 0, 255, 0, &formatInteger),
    choice("audio.hybrid", "HYBRID", lOffOn, 0),
    choice("audio.bufferSize", "BUFFER SIZE", lBuffer, 2),
    choice("audio.parityMode", "PARITY MODE", lOffOn, 0),
    integer("live.inputLatency", "INPUT LATENCY", 0, 8192, 0, &formatSamples),
    choice("audio.stretchBackend", "STRETCH ENGINE", lStretch, 0),
    choice("audio_filter_return_headroom", "FILTER RETURN HEADROOM", lOffOn, 1),
    choice("audio_aux_headroom", "PHONES / SEND HEADROOM", lOffOn, 1),
    choice("dsp_threads", "DSP HELPER", lOffOn, 1),
    choice("dsp_adaptive", "ADAPTIVE DSP SPLIT", lOffOn, 1),
    choice("dither", "PLAYBACK DITHER", lOffOn, 0),
    choice("audio_diagnostics", "AUDIO DIAGNOSTICS", lOffOn, 0),
    // BUFFER SIZE of the SP-16's codecs, frames x periods (app::codecBuffer, at launch)
    choice("audio_buffer", "BUFFER SIZE", lCodecBuffer, 0),
    // ---- DEBUG: experimental, all OFF by default (fx::FxProcessor::setRestLevel)
    choice("dsp.fxRest", "EFFECTS REST BELOW", lFxRest, 0),
    // ---- OUTPUT CHANNEL MAP (MIX-032): the interface channel pair of each port
    choice("audio.out.main", "MAIN", lPairs, 1),
    choice("audio.out.assign34", "ASSIGN 3/4", lPairs, 2),
    choice("audio.out.assign56", "ASSIGN 5/6", lPairs, 3),
    choice("audio.out.assign78", "ASSIGN 7/8", lPairs, 4),
    choice("audio.out.phones", "HEADPHONES", lPairs, 0),
    // The analog filter loop on a computer (the unit's codecs have their own): OFF until an interface pair is chosen
    // (the return then opens the device's inputs at the next start).
    choice("audio.out.afsSend", "AFS SEND", lPairs, 0),
    choice("audio.in.afsReturn", "AFS RETURN", lPairs, 0),
    // ---- TOUCH STRIP SETTING: the focused place's range, normalised (v1 ribbon.cpp; scope = set × 8 + place)
    normalised("ribbon.userBottom", "BOTTOM VALUE", 0),
    normalised("ribbon.userTop", "TOP VALUE", 1),
    // ---- AFTERTOUCH FEEL (own design, model/AftertouchLaw.h): machine preferences, then the project's AT RELEASE and
    // an AFTERTOUCH SETTING place's own (scope = 2 × 8 + place, domain/SystemSettings)
    integer("pads.atSensitivity", "AT SENSITIVITY", at::kSensitivityMin, at::kSensitivityMax, at::kSensitivityNeutral,
            &formatAtSensitivity),
    choice("pads.atCurve", "AT CURVE", lAtCurve, at::kDefaultCurve),
    integer("pads.atThreshold", "AT THRESHOLD", 0, at::kThresholdMax, 0, &formatAtThreshold, 4),
    choice("pads.atAttack", "AT ATTACK", lAtAttack, 0),
    choice("ribbon.atRelease", "AT RELEASE", lAtRelease, 0),
    choice("ribbon.atPlaceRelease", "RELEASE", lAtPlaceRelease, 0),
    // ---- FILES: Trash entries older than this go when FILES opens (app/views/system/Files.cpp), OFF by default
    choice("files.trashAutoEmpty", "TRASH AUTO-EMPTY", lTrashAutoEmpty, 0),
};
} // namespace

const Setting* findSetting(std::string_view key) noexcept
{
    for (const auto& s : kSettings)
        if (s.key == key)
            return &s;
    return nullptr;
}

std::span<const Setting> allSettings() noexcept
{
    return kSettings;
}
} // namespace gui::screens::utility
