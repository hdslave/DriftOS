// The typed messages from the message thread to the engine (plan §4.4, §5.1 step 1): one tagged union through one
// SPSC queue (engine/bridge/EngineBridge), drained at the block start in post order. They replace v1's string-keyed
// onParam scans: a parameter is its ParamId and its Scope, dispatched by one switch (ParamApply).
//
//   ParamMsg     a catalogue parameter (params/catalogue.def) of a scope: value in parameter units
//   LfoDestMsg   a track LFO's destination (the model stores a key; the domain resolves it to a ParamId)
//   TransportCmd PLAY / STOP / PAUSE / tempo / locate
//   SwitchMsg    scene / pattern requests and the switcher's settings
//   FxMsg        an FX slot edit of a scene (type, bypass, knob, option)
//   ControlMsg   the rest of the engine's live settings (pad mode, metronome, sampling, ribbon, …)
//   InstallMsg   an object swap: the engine takes the pointer at the block start and retires the old one (≥ 2 blocks
//                grace) through the bridge's retire queue, or releases a sample reference
//
// Trivially copyable, ≤ 32 bytes; no allocation anywhere.
#pragma once

#include "base/FxSlot.h"
#include "base/Types.h"
#include "engine/BlockContext.h"
#include "engine/notes/Strum.h"
#include "engine/seq/DrumKit.h"
#include "params/Params.h"

#include <cstdint>
#include <type_traits>
#include <variant>

namespace engine::bridge
{
struct ParamMsg
{
    params::ParamId id {};
    base::Scope scope {};
    float value = 0.0f;
};

struct LfoDestMsg
{
    base::Scope scope {};
    std::int32_t dest = -1; // a params::ParamId, −1 = none
};

enum class SwitchOp : std::uint8_t
{
    Request,         // scene, pattern; flag = apply the scene BPM (SCN-004 ASK answered "yes")
    RequestAtPassEnd,
    Restore,         // scene, pattern: an opened project's selection; its saved tempo stays, not the SCENE BPM
    Cancel,
    Queue,           // value = a scene.queue value
    Switchable,      // flag
    Unit,            // value = model::QuantizeUnit
    Continue,        // flag
    FollowSceneBpm,  // flag
    SongMode,        // flag (project.playArrangement)
    SongLoop,        // flag = SONG END LOOP: row 1 again after the last row (else STOP)
    ArrangerStart,   // value = row; flag = start the transport when idle (SHIFT + push)
    ChainNext,       // scene, pattern: SHIFT + a pattern key, the pattern chain kept (seq::ChainPlayer::setNext)
};

struct SwitchMsg
{
    SwitchOp op {};
    std::uint8_t scene = 0, pattern = 0;
    bool flag = false;
    float value = 0.0f;
};

enum class FxOp : std::uint8_t { Type, Bypass, Knob, Option };

struct FxMsg
{
    FxOp op {};
    std::uint8_t scene = 0, slot = 0;
    std::int8_t type = -1;
    std::uint8_t index = 0; // knob k / option index
    float value = 0.0f;     // knob 0–1, option value, bypass ≥ 0.5
};

enum class ControlId : std::uint8_t
{
    PadMode,          // value = notes::PadMode, flag = suppress pad presses on the fast path,
                      // a = 1: a held step takes the pads, so they are not recorded
    SelectedTrack,    // a = track
    Shift,            // flag
    Erase,            // a = track, flag = held (SEQ-046)
    RecordArm,        // flag
    Metronome,        // flag
    MetronomeVolume,  // value
    Nudge,            // value = −1 / 0 / +1
    NudgeAmount,      // value = percent
    LfoSyncTable,     // value = model::lfo::SyncTable
    OutputTrim,       // value 0–1023 (MIX-060)
    MasterLimiter,    // flag
    Monitor,          // flag
    MainKnob,         // value 0–1023
    AfsDrive,         // value 0–1023 (the analog filter's DRIVE pot)
    AfsPing,          // measure the analog filter loop's latency
    FxQuirkProfile,   // value = mask
    FxMeteredSlot,    // value = slot (−1 none)
    FxOptionLive,     // momentary option: a = scene | option << 4, b = type, value = slot, flag = on (current scene only)
    FxRestartLfos,    // flag
    RibbonMode,       // value = mod::RibbonMode
    RibbonHold,       // flag
    RibbonApplyTo,    // value = mod::RibbonApplyTo
    RibbonRepeatZones,    // value = model::ribbon::RepeatZones
    RibbonRepeatPriority, // value = model::ribbon::RepeatPriority
    RibbonPitchMode,      // value = model::ribbon::PitchMode (PITCH MODE: BIPOLAR / UP)
    RibbonStrip,      // value = position, flag = contact
    RibbonItemTarget, // a = USER set, b = place, value = the target's ParamId (−1 = none)
    RibbonItemRange,  // a = USER set, b = place, flag = TOP (else BOTTOM), value 0–1
    RibbonScratchLaw, // flag = Direct (else Velocity)
    RibbonUser2Xy,    // flag: USER2 on the strip plays the current XY FX (UTILITY › PADS & STRIP › USER2 XY FX)
    LiveQuant,        // flag = LIVE QNT on, value = the QUANTIZE row's grid index (0 OFF … 5 1/8)
    SamplingSource,   // value = input code
    SamplingThreshold,
    SamplingLength,   // bars
    SamplingPreRoll,  // ms
    SamplingQuantize,
    SamplingLatency,  // frames
    SamplingScreen,   // flag
    SamplingRec,      // flag = on, a = scene, b = track
    SamplingDrop,     // a = scene, b = track
    // MIDI (engine/midi_rt/MidiStage, plan §9; the project's MidiSettingData and the machine settings, A.1)
    MidiInEnable,         // a = midi_rt::Enable (CLOCK, START/STOP/CONTINUE, NOTE/CC, SONG POSITION), flag
    MidiOutEnable,        // a = midi_rt::Enable, flag
    MidiInChannel,        // a = track, value = 0 OFF / 1–16
    XyMidi,               // a = mapping index, value = channel, controller or direction
    MidiOutChannel,       // a = track, value = 1–16
    MidiSyncSource,       // value = midi_rt::SyncSource (INTERNAL, PRO DJ LINK, DIN MIDI, USB MIDI, AUDIO IN, ABLETON LINK)
    MidiSyncPorts,        // a = the hub slot of "DIN", b = of "USB" (the desktop's port assignment)
    MidiUnitOutPorts,     // value = mask of the ports whose OUT MODE carries the unit's output (A.2)
    MidiClockLoss,        // value = midi_rt::ClockLoss
    MidiClockWhileStopped, // flag
    MidiCcResend,         // value = midi_rt::CcResend
    MidiNudgeReset,       // RESET of the sync nudge offset (A p.72)
    MidiBankProgram,      // send BANK / PROGRAM of the current MIDI tracks now
    MidiProgramScope,    // flag = per pattern (otherwise per scene)
    MidiProjectPrograms, // flag = begin load; finish: a/b = saved selection, value = per-pattern mode
    PreviewGain,          // value = the BROWSE preview's linear gain (PREVIEW VOLUME)
    PreviewPhones,        // flag = PREVIEW MONITOR HEADPHONES (the preview plays only in the headphones)
    MetronomeMonitor,     // value = mix::ClickMonitor (METRONOME MONITOR: master and headphones, or one of them)
    // Live sampling (engine/taps/LiveSampler, SMP-020…027)
    SamplingNewProject,   // invalidate capture history at the next audio block
    LiveMode,             // flag = LIVE SAMPLING open (off disarms armed tracks)
    LiveArm,              // a = scene, b = track, value = the arm's id (1 … 2^24 − 1, exact in a float), flag = now
    LiveDisarm,           // a = track (flag = every track): Armed → Idle, Recording → ends on the next boundary
    LiveOverdub,          // flag = arm/cancel, a = scene, b = track
    LiveLength,           // value = LiveSampler length index (kLiveBeats, kLiveManual)
    LiveStart,            // value = REC START mode or numbered bar (base::capture::LiveStart)
    LiveLoopAfterRec,     // flag
    LiveRetro,            // flag = RETRO: a take is the REC LENGTH that ends at the boundary
    LiveNudge,            // a = track, value = frames
    LiveInput,            // a = track, value = its input code for its next take (model/InputCodes.h; 3 = RESAMPLE)
    LiveTakeReady,        // a = track, value = the take's liveSeq: its buffer is installed in the track's slot
    LiveUnload,           // a = track: the take left the track (no more loop triggers)
    Xy,                   // XY FX (freesp16): a = fxbank::XyField, value (Option: b = effect × 8 + option)
    Xfade,                // XFADER (freesp16): a = mix::XfField, value
    MidiInToMidiTracks,   // flag = MIDI IN TO MIDI TRACKS (machine setting): MIDI IN keys play MIDI / AS-1 tracks
    AftertouchAttack,     // AT ATTACK: value = ms (0 = OFF)
    AftertouchRelease,    // AT RELEASE of the project: value = ms (−1 = AUTO, 0 = INSTANT)
    AftertouchPlaceRelease, // an AFTERTOUCH SETTING place's RELEASE: b = place, value = ms (−1 = the project's)
    MotionLive,           // a = track, b = scene, value = the ParamId being recorded (its lane rests), flag = on
    MotionTakeOver,       // a = track, value = the ParamId taken over with REC off (its lane rests this pass), flag = on
    PatternMasks,         // a = scene, b = pattern, flag = the solo mask (else the mute mask), value = the mask
    StopSamples,          // value = Engine::StopSamples (SAMPLES ON FIRST PRESS)
    StopCutsRepeat,       // flag = FIRST PRESS CUTS REPEAT (machine setting): the first STOP stops the strip's REPEAT
    RibbonRepeatVelocity, // flag = REPEAT VELOCITY FIXED (machine setting): repeats keep the strike's velocity
    MasterMeter,          // MASTER METER: a = mix::MasterMeterField, value
    SignalScope,          // OSCILLOSCOPE: a = mix::ScopeField, value
    KitSampleRole,        // a = scene, b = track, value = detected instrument, flag = follow it in AUTO
    GenPerformance,       // a = gesture, roll strip, fill or catch, value = setting
    FxRestLevel,          // value = EFFECTS REST BELOW, a linear level (0: OFF; fx::FxProcessor::setRestLevel)
    KitSounds,            // a = scene, b = track, value = seq::Sounds: what GENERATE's notes can sound there
    Count
};

struct ControlMsg
{
    ControlId id {};
    std::uint8_t a = 0, b = 0;
    bool flag = false;
    float value = 0.0f;
};

enum class InstallKind : std::uint8_t
{
    Scene,         // scene::SceneImage (copied into the mirror, then retired)
    Pattern,       // seq::PatternData of (scene, index = pattern)
    PatternEdit,   // Pattern plus its length, mute, solo and routing masks in the same block
    MidiControls,  // scene::TrackImage, only its note, scale and MIDI control fields
    MidiFx,        // notes::mfx::TrackImage for one track
    Motion,        // mod::MotionSet of (scene, index = pattern)
    Sample,        // voice::SampleBuffer of (scene, index = track): a retained reference the engine adopts
    SliceMap,      // voice::SliceMap (model::slice::SliceTable) of (scene, index = track)
    CaptureHub,    // base::capture::CaptureHub (refcounted; destroy = its release)
    Chain,         // seq::ChainPlan
    Arrangement,   // seq::ArrangementPlan
    FxInstance,    // fx::EffectBase prepared for (scene = FX slot, index = type), D7 (EngineBridge::prefetchFx)
    Instrument,    // sources::InstrumentSource of (scene, index = track): a PLUGIN track's instrument (plan §10.2)
    Preview,       // voice::SampleBuffer for the BROWSE preview voice (LIB-011): a retained reference, null = stop
    FxPlugin,      // fxbank::FxPlugin of (scene, index = FX slot): a PLUGIN slot's hosted effect (plan §10.2)
    TrackExchange, // bridge::TrackExchange: two tracks of a scene exchanged, with the scene's image, patterns and
                   // motion sets, all applied in one block (TRACK SETTING swap)
    WaveTable,     // voice::wave::WaveTableRef of (scene, index = track): TIME STRETCH WAVE's table, null = none
    FxSpare,       // fx::EffectBase prepared for (scene = insert FX slot, index = type): its RING spare
    LiveSample,    // Sample while the sounding take stays alive until its next loop retrigger
    RibbonBank,    // one complete USER bank and its performance controls
    FxSettings,    // one fxbank::FxSlotSettings of (scene, index = FX slot), copied and retired
    Modulation,    // scene::TrackModulation of (scene, index = track), copied and retired
    Audition,      // one HeldAudition: a stretch of a loaded sample for the preview voice, its buffer reference inside
};

struct InstallMsg
{
    InstallKind kind {};
    std::uint8_t scene = 0, index = 0;
    const void* object = nullptr;
    void (*destroy)(const void*) noexcept = nullptr; // frees `object` off the audio thread (null for samples)
    float sampleBpm = 0; // install together with the sample, 0 = estimate from length
};

// Change the armed actions as a unit. Tracks outside changed keep their actions.
struct MuteArmMsg
{
    std::uint16_t changed = 0, mute = 0, unmute = 0;
    bool toPattern = false; // MUTE / SOLO MEMORY = PATTERN: they land in the playing pattern's mutes (MuteLayers.h)
};

struct InsertOrderMsg
{
    int scene, track;
    base::InsertOrder order;
};
struct BusOrderMsg // the order SEND's and MASTER's devices run in
{
    int scene;
    base::SendOrder send;
    base::MasterOrder master;
};
struct PluginKeyMsg
{
    int scene, track;
    std::uint64_t key;
};
struct DrumKitMsg // DRUM MACHINE (seq/DrumMachine.h)
{
    int scene, track;
    seq::drums::Kit kit;
};
struct AnalogFilterMsg
{
    int scene;
    bool active;
    std::int8_t track;
    bool postFx;
};

using EngineMsg = std::variant<ParamMsg, LfoDestMsg, TransportCmd, SwitchMsg, FxMsg, ControlMsg, InstallMsg,
                               MuteArmMsg, notes::Preview, InsertOrderMsg, BusOrderMsg, PluginKeyMsg,
                               DrumKitMsg, AnalogFilterMsg>;
static_assert(std::is_trivially_copyable_v<EngineMsg>);
} // namespace engine::bridge
