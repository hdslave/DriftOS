// One track of one scene (plan §4.1; stock TrackData and its children, Appendix B). Native units as the stock tree
// keeps them (0–127 volumes, cents, frames, 0–1 envelope times), defaults as a new project has them (the manual's).
#pragma once

#include "base/FxSlot.h"
#include "model/Enums.h"
#include "model/Generative.h"
#include "model/Scales.h"
#include "model/Unknown.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace model
{
struct Playback // PlaybackData
{
    std::int64_t start = 0, loopStart = 0, length = 0; // frames of the sample
    bool loop = false;
    bool reverse = false;
    int pitchCents = 0;
    StretchMode stretch = StretchMode::Off;
    std::string sample {}; // the pool id of the sample ("" = none)
    bool bypass = false;
    // TIME STRETCH GRAIN's knobs: JITTER, SPEED (−64…63, 32 = real time), SIZE, DENSITY, SPRAY, SPREAD (0–127).
    std::array<int, kGrainKnobs> grain {0, 32, 40, 80, 0, 0};
    // TIME STRETCH WAVE's knobs: POSITION, SCAN (−64…63), FRAME SIZE (0 AUTO, 1–5 = 256…4096), MORPH, DETUNE, TONE.
    std::array<int, kWaveKnobs> wave {0, 0, 0, 127, 0, 127};
    double sourceBpm = 0.0; // 0 uses the sample's metadata or the playback estimate
    Unknown unknown {};
    friend bool operator== (const Playback&, const Playback&) = default;
};

struct AmpEnvelope // AmpEnvelopeData
{
    double attack = 0.0, hold = 1.0, release = 0.0; // 0–1 (hold/release 1 = INFINITY)
    int decay = 0, sustain = 0; // optional decay multiplier, 0 = off
    int velocityToAttack = 0, velocityToLevel = 100; // 2000 SAMPLE only, 0–100
    int volume = 127; // VELOCITY (ENV-011: 127)
    bool sync = false;
    bool velocitySensitive = true;
    bool retrigger = false;
    EnvelopeCurve attackCurve = EnvelopeCurve::Linear, releaseCurve = EnvelopeCurve::Linear;
    bool bypass = false;
    Unknown unknown {};
    friend bool operator== (const AmpEnvelope&, const AmpEnvelope&) = default;
};

struct SequencerSettings // SequencerData
{
    int retriggerCount = 1;          // a single trigger (M p.40)
    int retriggerSpeed = 2;          // 1/4 step (M p.40), index into base::retrig::kRates
    int offset = 0;                  // OFF SET, 1/48 step (−47…+47, model::musictime::kMaxOffset)
    int stepShiftArea = 1;           // BAR, ALL*
    int transpose = 0; // −24…+24 (MIDI tracks: semitones added to NOTE, A p.50)
    int condition = 0; // default pass condition for steps without their own lock
    int probability = 100; // % chance that a step without its own PROBABILITY lock plays (100 = always)
    GenerativeSettings gen {}; // GENERATE: Euclidean cell + clocked chaos (model/Generative.h)
    Unknown unknown {};
    friend bool operator== (const SequencerSettings&, const SequencerSettings&) = default;
};

struct SliceSound // one slice's own sound, on top of the track's (ranges: base/Limits.h kSlicePitchCents, kSliceLevelMin)
{
    bool reverse = false; // turns the track's REVERSE around
    int pitchCents = 0;   // added to the track's PITCH
    int levelTenths = 0;  // tenths of a dB
    Unknown unknown {};
    friend bool operator== (const SliceSound&, const SliceSound&) = default;
};

struct SliceSettings // SliceData
{
    std::vector<std::int64_t> grids {}; // user-moved slice points (frames)
    int gridCount = 16;
    int windowOffset = 0;              // native AREA, in pages of 16 pads
    std::optional<int> padOffset {};   // stock AREA, in slices
    std::vector<std::int64_t> colours {}; // per-slice overrides (−1 = automatic palette)
    std::vector<SliceSound> sounds {};    // by slice number; the slices past its end have no sound of their own
    std::int64_t gridStart = 0;        // grid origin after re-slicing from a moved first cut
    Unknown unknown {};
    friend bool operator== (const SliceSettings&, const SliceSettings&) = default;
};

struct PadScale // ScaleSetting (sample tracks)
{
    int type = 0, keyShift = 0, windowOffset = 0;
    Unknown unknown {};
    friend bool operator== (const PadScale&, const PadScale&) = default;
};

struct MidiScale // ScaleSettingMidi (MIDI / AS-1 tracks)
{
    int type = 0, position = 0, rootNote = 60;
    std::array<std::uint8_t, base::kPads> drumNotes = scales::kDefaultDrumNotes;
    int degreeOffset = 0; // MIDI AREA adjustment in scale degrees, added to the saved 16-pad page
    std::string drumMapName;
    std::array<std::string, base::kPads> drumNames {};
    Unknown unknown {};
    friend bool operator== (const MidiScale&, const MidiScale&) = default;
};

// The preset a slot's settings came from (the preset system, presets/ and domain/FxPresets; one for a built-in effect,
// one for a hosted plug-in): kept in the project so a project shows the name of what it plays on any drive, and the
// screens mark it modified ("*") while the slot's settings differ from `snapshot`.
enum class PresetOrigin : std::uint8_t
{
    None,    // no preset (the slot's settings are its own)
    Factory, // a bundled preset (the effect's table, a plug-in's preset-discovery)
    User,    // a user preset of the drive's library
    Init     // the defaults
};
struct PresetMark
{
    std::string name {};                         // as listed ("" = none)
    PresetOrigin origin = PresetOrigin::None;
    // What the slot held right after the preset was loaded or saved: a built-in effect's settings in
    // domain::fxPresetPayload form, a plug-in's state content id (clap::StateStore). Compared, never applied.
    std::string snapshot {};
    Unknown unknown {};
    friend bool operator== (const PresetMark&, const PresetMark&) = default;
};

// The settings of one effect type, kept while the slot holds another (FX-007: switching back restores them).
struct EffectSettings
{
    EffectType type = EffectType::Off;
    int type1 = 0, type2 = 0;                    // the effect's own enums
    std::array<double, base::kKnobs> params {}; // step fractions 0–1, knob order
    bool sync = false;
    bool lookAhead = false; // Send/Master compressor only
    PresetMark preset {};   // the type's preset in this slot, kept with its settings
    Unknown unknown {};
    std::optional<std::array<double, base::kKnobs>> shiftParams {}; // absent uses the effect's defaults
    std::vector<double> extraParams {}; // kEffectPage onward, allocated only for effects with additional pages
    friend bool operator== (const EffectSettings&, const EffectSettings&) = default;
};

// The plug-in a PLUGIN slot hosts (plan §10.2; v1 PluginTrack's FX slot `plugin`). Kept while the slot holds another
// type (choosing PLUGIN again brings it back, as FX-007 does for the other types' settings).
struct PluginFx
{
    std::string id{};    // the CLAP plugin id ("" = none)
    std::string name{};  // shown while the plugin is missing
    std::string path{};  // where its binary was (a hint: the scanner finds the id elsewhere when it moved)
    std::string state{}; // file of the saved state in the bundle's plugins/ ("" = default state)
    // The bundled preset the state was loaded from (plugin/clap/Presets.h presetRef; "" = none, a user preset or INIT),
    // as PluginInstrument::preset: a plug-in without a state loads it when mounted.
    std::string preset{};
    PresetMark mark{}; // the preset the state came from, for the screens (any origin, user presets too)
    std::array<std::uint32_t, 2> xyParams{UINT32_MAX, UINT32_MAX}; // CLAP IDs or the last known LV2 port indices
    Unknown unknown{};
    std::vector<std::string> xySymbols{}; // LV2 port symbols by axis; empty for native CLAP and older projects
    std::string_view xySymbol(std::size_t axis) const noexcept
    {
        return axis < xySymbols.size() ? std::string_view{xySymbols[axis]} : std::string_view{};
    }
    friend bool operator==(const PluginFx&, const PluginFx&) = default;
};

struct EffectSlot // InsertFx0/1, SendFx, MasterFx
{
    EffectType type = EffectType::Off;
    int type1 = 0, type2 = 0;
    std::array<double, base::kKnobs> params {};
    bool sync = false;
    bool lookAhead = false;
    bool bypass = false;
    std::vector<EffectSettings> memory {}; // the other types this slot has held
    PluginFx plugin{};                     // EffectType::Plugin's plug-in
    PresetMark preset {};                  // the built-in effect's preset (a PLUGIN slot's: plugin.mark)
    Unknown unknown {};
    std::optional<std::array<double, base::kKnobs>> shiftParams {}; // absent uses the effect's defaults
    std::vector<double> extraParams {}; // kEffectPage onward, allocated only for effects with additional pages
    double knob(int k, double fallback) const noexcept
    {
        if (k < 0 || k >= base::kEffectKnobs)
            return fallback;
        if (k < base::kKnobs)
            return params[static_cast<std::size_t>(k)];
        if (k < base::kEffectPage)
            return shiftParams ? (*shiftParams)[static_cast<std::size_t>(k - base::kKnobs)] : fallback;
        const auto i = static_cast<std::size_t>(k - base::kEffectPage);
        return i < extraParams.size() ? extraParams[i] : fallback;
    }
    friend bool operator== (const EffectSlot&, const EffectSlot&) = default;
};

struct Send // SendData
{
    int channel = 0;
    int amount = 0; // 0–127
    bool postFader = false;
    Unknown unknown {};
    friend bool operator== (const Send&, const Send&) = default;
};

// Additional matrix links. Native keys retain the four original destination fields when already assigned.
// A plug-in address never relies on the visible label, control bank or display order.
struct ModLink
{
    std::string key, pluginId, symbol, device, group, name;
    int insert = -1;
    std::uint32_t paramId = UINT32_MAX;
    double low = 0, high = 1;
    int source = 0, depth = 0, via = -1; // AT, LFO, ENV, VEL. Signed percent. -1 means no via.
    bool enabled = true;
    Unknown unknown {};
    bool sameTarget(const ModLink& o) const noexcept
    {
        return key == o.key && insert == o.insert && pluginId == o.pluginId && symbol == o.symbol && paramId == o.paramId;
    }
    friend bool operator==(const ModLink&, const ModLink&) = default;
};

struct Lfo // LfoData
{
    double speed = 21.0; // the stock default
    int depth = 63, phaseOffset = 0; // depth: the stock default
    std::string destination {}; // a parameter key ("" = none); the importer maps stock destination ids
    std::string destination2 {};
    int depth2 = 0; // signed amount for the second destination
    std::string envelopeDestination {}, aftertouchDestination {};
    int envelopeAttack = 0, envelopeHold = 0; // separate modulation stages, 0 = instant
    int envelopeDepth = 0, envelopeDecay = 64; // zero decay follows the amp envelope
    bool useAftertouchMappings = false;
    int aftertouchDepth = 0;
    std::vector<ModLink> links;
    int mutedRoutes = 0; // one bit per legacy destination
    int via = -1, via2 = -1;
    LfoShape shape = LfoShape::Sine;
    LfoTriggerMode triggerMode = LfoTriggerMode::Retrigger; // the stock default (TRIGGER)
    LfoTriggerOn triggerOn = LfoTriggerOn::Pad;
    bool sync = false;
    int randomSeedCount = 0;
    bool bypass = false;
    Unknown unknown {};
    friend bool operator== (const Lfo&, const Lfo&) = default;
};

inline constexpr std::array kTrackModDestinations {&Lfo::destination, &Lfo::destination2,
                                                   &Lfo::envelopeDestination, &Lfo::aftertouchDestination};

struct MidiCc
{
    int cc = 0, value = 0;
    bool active = false;
    Unknown unknown {};
    friend bool operator== (const MidiCc&, const MidiCc&) = default;
};

enum class MidiControlMode : std::uint8_t { Cc7, Cc14, Nrpn };

struct MidiControl
{
    MidiControlMode mode = MidiControlMode::Cc7;
    int number = 0, value = 0;
    bool active = false;
    Unknown unknown {};
    friend bool operator== (const MidiControl&, const MidiControl&) = default;
};

struct MidiGuideLabel
{
    int slot = 0; // zero-based column across the four CC pages
    MidiControlMode mode = MidiControlMode::Cc7;
    int number = 0;
    std::string name {};
    Unknown unknown {};
    friend bool operator== (const MidiGuideLabel&, const MidiGuideLabel&) = default;
};

inline constexpr std::string_view kAs1SynthPreset = "toraiz-as1";
inline constexpr std::string_view kGenericSynthPreset = "generic";

constexpr bool isAs1SynthPreset(std::string_view key) noexcept
{
    return key.empty() || key == kAs1SynthPreset;
}

struct MidiTrack // MidiTrackData (plan §9.5)
{
    // NOTE 0–119 (C0–B9), then NOTE2–8 as semitones from it (−127…+127, 0 = OFF).
    std::array<int, base::kMidiNotesPerStep> notes {60};
    bool sampleChord = false;
    // Part destinations are scene-local. -1 inherits the pre-scene project setting, 0 is explicit.
    int notesTo = 0, pluginThru = -1, captureTo = -1;
    int strum = 0; // signed 5 ms steps, from the first attack to the last
    int velocity = 100;  // 0 = OFF (pad/step velocity), 1–127
    double length = 1.0; // steps, 0.25–64
    bool noteBypass = false;
    int pitchBend = 0; // −8192…+8191
    bool pitchBendActive = false;
    int aftertouch = 0;
    bool aftertouchActive = false;
    int padAftertouchMode = 0; // off, channel pressure, polyphonic pressure
    std::array<MidiCc, 4> cc1 {{{7, 0, false, {}}, {1, 0, false, {}}, {2, 0, false, {}}, {10, 0, false, {}}}}; // P3–6
    bool cc1Bypass = false;
    std::array<MidiCc, base::kKnobs> cc2 {
        {{71, 0, false, {}}, {72, 0, false, {}}, {73, 0, false, {}}, {74, 0, false, {}}, {75, 0, false, {}},
         {76, 0, false, {}}}};
    bool cc2Bypass = false;
    std::array<MidiControl, base::kKnobs> cc3 {}, cc4 {};
    bool cc3Bypass = false, cc4Bypass = false;
    std::array<int, 3> mixValue {-1, -1, -1}; // 7-bit wire values; -1 means untouched
    std::array<int, 3> mixCc {7, 10, 91};       // volume, pan, reverb send; -1 disables a control
    int bankMsb = 0, bankLsb = 0, program = 0; // 0–127, always sent (no OFF, as the firmware)
    Unknown unknown {};
    // Stable manufacturer/device key. An empty key on a TrackType::As1 track means the stock TORAIZ AS-1.
    std::string synthPreset {};
    std::vector<MidiGuideLabel> guideLabels {}; // only slots explicitly assigned from a guide or parameter list
    friend bool operator== (const MidiTrack&, const MidiTrack&) = default;
};

// An immutable WAV. A project, its undo history and an offline render may share the
// working file. Native bundles store their own copy by content id.
struct FreezeAudio
{
    std::string id;
    std::shared_ptr<const std::string> file;
    std::uint64_t bytes = 0; // the working file's size
    friend bool operator==(const FreezeAudio& a, const FreezeAudio& b) { return a.id == b.id; }
};

struct FrozenPhrase
{
    std::string signature;
    int start = 0, length = 0;
    friend bool operator==(const FrozenPhrase&, const FrozenPhrase&) = default;
};

struct FrozenLoop
{
    FreezeAudio audio;
    std::array<int, base::kPatterns> start{}, length{};
    int padPattern = 0;
    double tempo = 0;                  // legacy prints derive their tempo from the original region length
    std::vector<FrozenPhrase> phrases; // capture-time identities, independent of subsequent pattern edits
    friend bool operator==(const FrozenLoop&, const FrozenLoop&) = default;
};

struct PluginInstrument // PLUGIN tracks (plan §10.2)
{
    std::string id {};    // the CLAP plugin id ("" = none)
    std::string name {};  // shown while the plugin is missing
    std::string state {}; // file of the saved state in the bundle's plugins/ ("" = default state)
    bool bypass = false;  // BYPASS: the instrument is not processed and stays silent (its notes are released)
    // The bundled preset the state was loaded from (plugin/clap/Presets.h presetRef: "plugin:<key>",
    // "file:<location>#<key>"; "" = none, a user preset or INIT). A plug-in without a state loads it when mounted.
    std::string preset {};
    PresetMark mark {}; // the preset the state came from, for the screens (any origin, user presets too)
    Unknown unknown {};
    std::optional<FrozenLoop> frozen{};
    std::array<std::string, 2> homePins{}; // HOME knobs 5 and 6: CLAP id or LV2 symbol, empty follows recent edits
    friend bool operator== (const PluginInstrument&, const PluginInstrument&) = default;
};

// The song of a DECK track. It is a pool entry as a sample is (a "song:…" id, services/decks/SongReader.h), so renaming
// or moving its file and saving a package take care of it; it is played from its file, never loaded into memory whole.
struct DeckCue // a hot cue
{
    int pad = 0; // 0–15
    std::int64_t frame = 0; // the file's
    Unknown unknown {};
    friend bool operator== (const DeckCue&, const DeckCue&) = default;
};
struct DeckPadValue // a setting of the deck's XY pad that is not at its default, as XY FX keeps its own
{
    std::string key {}, value {};
    Unknown unknown {};
    friend bool operator== (const DeckPadValue&, const DeckPadValue&) = default;
};
struct DeckTrack
{
    static constexpr int kMaxDevices = 3; // of its device chain, the first ones in it
    std::string song {}; // pool id ("" = none)
    double tempo = 0;    // percent, −50…+50: the speed, and the pitch with it
    bool sync = false;   // DriftOS's tempo and beats lead instead
    bool quantize = true; // new cues land on the song's beats
    std::int64_t cue = 0; // CUE's place, the file's frame
    std::vector<DeckCue> hotCues {}; // by pad, one each
    std::vector<DeckPadValue> pad {};
    bool nudge = false; // a finger on the song bends its speed (NUDGE) instead of scratching
    bool followStop = true; // DriftOS's STOP stops it too
    Unknown unknown {};
    friend bool operator== (const DeckTrack&, const DeckTrack&) = default;
};

// One recorded parameter automation lane (freesp16 motion lanes): values at positions in steps.
struct MotionPoint
{
    double position = 0.0; // steps from the pattern start
    double value = 0.0;    // the parameter's native unit
    Unknown unknown {};
    friend bool operator== (const MotionPoint&, const MotionPoint&) = default;
};

struct MotionLane
{
    std::string param {}; // parameter key
    int pattern = 0;      // the pattern the lane belongs to
    std::vector<MotionPoint> points {};
    Unknown unknown {};
    bool enabled = true;
    // A plug-in parameter's lane (model/PluginMotion.h): the plug-in's and the parameter's names, its range and
    // whether it moves in whole numbers. The app's own parameters have these in the catalogue: left at the defaults.
    std::string device {}, name {};
    double low = 0.0, high = 1.0;
    bool stepped = false;
    friend bool operator== (const MotionLane&, const MotionLane&) = default;
};

// One MIDI FX slot of a MIDI / AS-1 / PLUGIN track (ported from tristantinus's SP-16 APP, its own design): the effect
// type (params/MidiFx.h numbers, 0 = none; stored as numbers, never renumbered), its twelve values (knobs 1–6, then
// the SHIFT layer's six) and BYPASS. Three slots play in series, FX1 → FX2 → FX3, before the track's MIDI out or
// instrument.
inline constexpr int kMidiFxSlots = 3;
inline constexpr int kMidiFxValues = 12;
struct MidiFxSlot
{
    int type = 0;
    std::array<int, kMidiFxValues> values {};
    std::array<int, 64> groove {}; // four signed offsets for each sixteenth
    bool bypass = false;
    Unknown unknown {};
    friend bool operator== (const MidiFxSlot&, const MidiFxSlot&) = default;
};

struct Track
{
    TrackType type = TrackType::Sample;
    TriggerMode triggerMode = TriggerMode::OneShot;
    int chokeGroup = 0; // 0 = none, 1–8
    int volume = 100;   // 0–127
    int pan = 0;        // −64…+64
    bool mute = false, solo = false;
    MuteMode muteMode = MuteMode::Sound;
    int colour = 0;
    std::string category {}; // stock "instrument": the sample category
    std::string name {};
    int inputSource = 0; // THRU input code (LINE IN, L, R, MONO, USB pairs and channels)
    bool thruBypass = false;
    // EXTERNAL MIDI's AUDIO IN (model/InputCodes.h kSynthInput*): 0 OFF, 1 IN 1-2, 2 IN 1, 3 IN 2. The synth's audio
    // from the unit's INPUT plays through the track (its mixer strip, inserts and output) while it is a
    // TrackType::As1 track; other track types ignore it. Older projects have none: OFF.
    int synthInput = 0;
    bool motionRec = false;
    OutputAssign output = OutputAssign::Master; // TrackRoutingData.assignableOutCh
    DirectOut directOut = DirectOut::Off;       // USB OUT: a direct output instead (falls back to `output`)
    Playback playback {};
    AmpEnvelope ampEnv {};
    SequencerSettings seq {};
    SliceSettings slices {};
    PadScale padScale {};
    MidiScale midiScale {};
    std::array<EffectSlot, base::kInsertsPerTrack> insertFx {};
    base::InsertOrder insertOrder = base::kDefaultInsertOrder;
    int sendB = 0; // Retained for round-tripping older projects.
    Send send {};
    Lfo lfo {};
    MidiTrack midi {};
    PluginInstrument plugin {};
    DeckTrack deck {};
    std::vector<MotionLane> motion {};
    Unknown unknown {};
    bool isFrozen() const noexcept { return type == TrackType::Plugin && plugin.frozen.has_value(); }
    int masterKeyFollow = 0; // Auto, Follow, Off
    std::array<MidiFxSlot, kMidiFxSlots> midiFx {}; // MIDI FX1–FX3 (empty: the notes play as they are)
    bool usesAs1() const noexcept { return type == TrackType::As1 && isAs1SynthPreset(midi.synthPreset); }
    friend bool operator== (const Track&, const Track&) = default;
};
} // namespace model
