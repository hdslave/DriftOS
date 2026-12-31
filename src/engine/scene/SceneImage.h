// The SceneImage (plan §4.4): one scene of the model as plain engine data, built off the audio thread (a worker, or the
// message thread) and installed by the bridge at a block start. It replaces v1's ~15,000 parameter messages of a
// project open and its shadow copies: a project open is 16 installs.
//
// Install (Engine::installScene, audio thread) copies the image into the stages' per-scene tables — the engine's
// "mutable mirror", which the live typed messages patch afterwards: the mixer strips, the router's track settings,
// the LFOs, the ratchets, the sequencer's gate and offset, the switcher's pattern lengths, masks and scene BPM, the
// output routing, and the engine's own per-scene tables of the single-scene stages (sample playback, envelopes, FX).
// Those are applied to the stages when the scene becomes current (Engine::activateScene: at install for the current
// scene, else at the scene switch).
//
// Not in the image: the samples (installed per scene and track with their own swaps: a sample is shared and large),
// the patterns' steps (seq::PatternData), the motion lanes (mod::MotionSet), the chain and the arrangement (plans).
// The image is trivially copyable and has no pointer: it may be freed as soon as the install returns, but it goes
// through the retire path like every swap (one mechanism).
#pragma once

#include "base/Limits.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotState.h"
#include "engine/midi_rt/TxTrack.h"
#include "engine/mix/Mixer.h"
#include "engine/mod/AmpEnvelopeParams.h"
#include "engine/mod/LfoStage.h"
#include "engine/notes/mfx/MidiFxStage.h"
#include "engine/seq/DrumKit.h"
#include "engine/seq/Generative.h"
#include "engine/seq/Retrigger.h"
#include "engine/voice/PlaybackParams.h"
#include "model/Enums.h"
#include "model/FollowRule.h"

#include <array>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace model
{
struct AfsSettings;
struct Project;
struct Track;
} // namespace model

namespace engine::fxbank
{
class FxSlotBank;
}

namespace engine::scene
{
// Quick links and matrix edits replace one track's modulation atomically, without activating its scene.
struct TrackModulation
{
    mod::LfoParams lfo {};
    base::RouteBank routes {};
};
TrackModulation modulationOf(const model::Track& track) noexcept;
notes::mfx::TrackImage midiFxOf(const model::Track& track) noexcept;
std::uint64_t pluginKeyOf(const model::Track& track) noexcept;
// DRUM MACHINE: the drums and notes of a track that plays a whole kit, off for any other.
seq::drums::Kit drumKitOf(const model::Track& track) noexcept;
// GENERATE's notes: whether the track plays chords, one note at a time, or a sample at other pitches.
seq::Sounds soundsOf(const model::Track& track) noexcept;

struct TrackImage
{
    model::TrackType type = model::TrackType::Sample;
    model::TriggerMode triggerMode = model::TriggerMode::OneShot;
    std::uint8_t chokeGroup = 0;
    std::uint8_t input = 0; // model/InputCodes.h
    std::uint8_t synthInput = 0; // EXTERNAL MIDI AUDIO IN (model/InputCodes.h kSynthInput*)
    std::uint8_t scaleType = 0, midiScaleType = 0, midiScaleRoot = 60;
    std::int8_t keyShift = 0, scaleArea = 0, midiScaleArea = 0, midiScaleDegreeOffset = 0, transpose = 0;
    std::uint8_t midiNote = 60;
    std::array<std::uint8_t, base::kPads> drumNotes = model::scales::kDefaultDrumNotes;
    std::uint8_t outAssign = 0;
    std::uint8_t directOut = 0;
    bool thruBypass = false;
    voice::PlaybackParams playback {};
    mod::AmpEnvParams env {};
    mix::StripParams strip {};
    mod::LfoParams lfo {};
    base::RouteBank routes {};
    seq::RetrigSpec retrig {};
    float gateSteps = 0.0f; // the note length of note tracks (steps); 0 = sample tracks (no Off)
    midi_rt::TxTrack midi {}; // what a MIDI / AS-1 track transmits (A.4)
    std::int16_t offset48 = 0;
    notes::mfx::TrackImage midiFx {}; // MIDI FX1–FX3 (types params::midifx::Type, values clamped to their ranges)
    std::uint8_t condition = 0; // seq.condition
    std::uint8_t probability = 100; // seq.probability: the chance of a step without its own lock (%)
    seq::GenSpec generative {};     // GENERATE (seq.gen): the Euclidean cell and its clocked chaos
    // A PLUGIN track's plug-in as PluginHost mounts it (its id and state, or its preset when it has no state), frozen
    // or not; 0 for other types. UNFREEZE plays the notes held for it on only onto the plug-in the frozen track holds
    // (SourceBank::freezeState).
    std::uint64_t pluginKey = 0;
    seq::drums::Kit drumKit{}; // DRUM MACHINE (drumKitOf)
};

struct SceneImage
{
    std::uint8_t scene = 0;
    bool stockMidiGateTiming = false;
    float bpm = 0.0f; // 0 = the scene has no BPM (the project's)
    int masterVolume = -1; // -1 = the project's level
    std::array<TrackImage, base::kTracks> tracks {};
    std::array<std::uint8_t, base::kPatterns> patternLength {};
    std::array<std::uint16_t, base::kPatterns> patternMute {}, patternSolo {};
    std::array<std::uint16_t, base::kPatterns> patternXfadeB {}; // XFADER (freesp16): the tracks in group B
    std::array<std::uint16_t, base::kPatterns> patternMidiFxOff {}; // MIDI FX OFF (FREEZE TO PATTERN) per track
    model::AssignMode assignMode = model::AssignMode::MasterPlus6;
    std::uint8_t headphoneCue = 0;
    afs::AfsConfig afs {}; // the analog filter's ACTIVE / INSERT TRACK / INSERT ORDER (the scene's or the project's)
    fxbank::FxSlotState fx {};
    model::FollowRule follow {}; // FOLLOW ACTIONS: the scene's rule (engine/seq/FollowPlayer.h)
};
static_assert(std::is_trivially_copyable_v<SceneImage>);

// Message thread / worker: the image of `scene`. `fx` gives the slot kinds' type lists (FxSlotBank::types, fixed
// after build()); quirkMask = the project's FX quirk profile; maxSteps = BAR MODE's longest pattern (model/BarMode.h).
std::unique_ptr<SceneImage> buildSceneImage(const model::Project& project, int scene, const fxbank::FxSlotBank& fx,
                                            std::uint32_t quirkMask = 0, int maxSteps = base::kStepsPerPattern);
// The analog filter slot's settings of a scene's AfsSettings (stock DaveSmith*): INSERT TRACK is sendTrack (−1 or a
// MASTER route = MASTER); INSERT ORDER is the route mode PRE / POST, else the send mode (0 PRE FX, 1 POST FX).
afs::AfsConfig afsConfigOf(const model::AfsSettings& a) noexcept;
// One track's part (tests, the track copy / swap operations). `bpm` is the tempo GENERATE's FREE RATE plays at
// (specFrom's default 120 when a caller has no project to hand).
TrackImage trackImageOf(const model::Track& track, bool stockEnvelopeTiming = false, double bpm = 120.0) noexcept;
// A frozen track's image sets these itself (TRIG, every playback value, ENV BYPASS), whatever the model's track holds:
// a message with one would make the engine's track differ from it.
bool frozenImageSets(params::ParamId id) noexcept;
} // namespace engine::scene
