// The document root (plan §4.1): the shape of the stock tree (ProjectData, SceneData×16, ArrangementData, RibbonData,
// MidiSettingData) plus what freesp16 adds (MIDI learn, the import origin, the sample pool). Plain values owned by the
// message thread, changed only through edit/ commands; the engine reads SceneImages built from it, never the model.
// A Project is ≈ 1.2 MB: allocate it on the heap (newProject()).
#pragma once

#include "base/Limits.h"
#include "model/MusicTime.h"
#include "model/Scene.h"
#include "model/TouchArp.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace model
{
struct ProjectSettings // ProjectData
{
    int masterVolume = 100, headphoneVolume = 100, sendTrackVolume = 100, monitorVolume = 100; // MONITOR LEVEL 100 (M p.33)
    bool masterVolumePerScene = false;
    AfsSettings afs {};
    bool softLimiter = false;
    bool playArrangement = false;
    int swing = 0;        // SWING as the unit shows it, 0–225 %: every second step late by swing / 300 of a step
    double tempo = 120.0; // BPM
    QuantizeUnit patternQuantize = QuantizeUnit::Pattern;
    QuantizeUnit padQuantize = QuantizeUnit::Step; // record QUANTIZE 1/16*
    QuantizeUnit recQuantize = QuantizeUnit::Off; // freesp16 REC QUANTIZE
    bool padStartsSequence = false;
    bool liveQuantize = false; // LIVE QNT: live pad hits play on the QUANTIZE grid while the transport runs
    int currentScene = 0, currentPattern = 0;
    int masterKey = 0; // OFF or the index of a Camelot key
    bool sendIntoMaster = false; // in BOTH mode, process the send return through MASTER FX
    // Only in a saved project whose SWING is not 0: it counts the unit's % (above). Earlier builds counted % of a step,
    // and opening a project saved without it converts it (store::saveBundle writes it, store::openBundle reads it and
    // clears it).
    bool stockSwing = false;
    // Sound Mode: 2000 (UTILITY › AUDIO, saved with the project). The SAMPLE tracks' voices play the way a
    // late-1990s 16-bit sampler does (docs/2000-mode.md): linear interpolation when a sample is repitched (an estimate
    // until measured) and that sampler's amp envelope. Stock has no such field: the native sidecar carries it.
    bool mode2000 = false;
    bool stockPlayback = false; // Sound Mode: SP16 sample reader for OFF and RESAMPLE
    bool retriggerSwing = false; // Older projects keep their straight retrigger spacing.
    Unknown unknown {};
    friend bool operator== (const ProjectSettings&, const ProjectSettings&) = default;
};

struct Section // one arranger row
{
    int scene = 0, pattern = 0;
    int repeats = 1;
    std::optional<double> bpm {};
    Unknown unknown {};
    friend bool operator== (const Section&, const Section&) = default;
};

struct Arrangement
{
    std::vector<Section> sections {}; // ≤ base::kArrangerRows
    Unknown unknown {};
    friend bool operator== (const Arrangement&, const Arrangement&) = default;
};

struct RibbonItem
{
    std::string target {}; // parameter key ("" = none)
    double top = 1.0, bottom = 0.0;
    int curve = 0, smoothMs = 0;
    bool disabled = false;
    int release = 0; // AFTERTOUCH SETTING places: AT RELEASE choice (model/AftertouchLaw.h), 0 = the project's
    Unknown unknown {};
    friend bool operator== (const RibbonItem&, const RibbonItem&) = default;
};

inline constexpr int kRibbonUserSets = 2, kRibbonItems = 8; // USER1/USER2 × 8 targets

inline constexpr int kAftertouchMappings = kRibbonUserSets;

struct RibbonSettings // RibbonData
{
    std::array<std::array<RibbonItem, kRibbonItems>, kRibbonUserSets> user {};
    std::array<touch::Arp, kRibbonUserSets> arp{touch::defaults, touch::defaults};
    std::array<bool, kRibbonUserSets> arpLinkPads{};
    std::array<int, kRibbonUserSets> arpRoot{}; // 0 follows the track, 1..12 select C..B
    std::array<RibbonItem, kRibbonItems> aftertouch {};
    auto& mappings(int bank) noexcept
    {
        return bank == kAftertouchMappings ? aftertouch : user[static_cast<std::size_t>(bank)];
    }
    const auto& mappings(int bank) const noexcept
    {
        return bank == kAftertouchMappings ? aftertouch : user[static_cast<std::size_t>(bank)];
    }
    int pitchTopCents = 200, pitchBottomCents = -200; // TOUCH STRIP PITCH RANGE ±200 ct (M p.15; also PB receive)
    int aftertouchRelease = 0; // AT RELEASE choice (model/AftertouchLaw.h), 0 = AUTO
    Unknown unknown {};
    friend bool operator== (const RibbonSettings&, const RibbonSettings&) = default;
};

inline constexpr std::array<int, base::kTracks> kDefaultChannels {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

constexpr std::array<int, base::kTracks> padDefaults(int cc)
{
    std::array<int, base::kTracks> values {};
    values.fill(cc);
    return values;
}

struct MidiPortSettings // MidiSettingData Input / Output
{
    bool clock = true, startStop = true, noteCc = true, songPosition = true;
    int xyChannel = 0;
    int xyX = 85;
    int xyY = 86;
    int xyTouch = -1;
    int xyInvert = 0;
    // MIDI XY follows the same track-number scope as the outgoing channel map.
    std::array<int, base::kTracks> padX = padDefaults(85), padY = padDefaults(86);
    std::array<int, base::kTracks> padTouch = padDefaults(-1), padInvert {};
    std::array<int, base::kTracks> pluginThru {};
    std::array<int, base::kTracks> pluginCapture {};
    bool programPerPattern = false; // output only
    std::array<int, base::kTracks> channels = kDefaultChannels; // per track: 1–16 (IN: 0 = OFF)
    Unknown unknown {};
    friend bool operator== (const MidiPortSettings&, const MidiPortSettings&) = default;
};

struct MidiSettings
{
    MidiPortSettings input {}, output {};
    Unknown unknown {};
    friend bool operator== (const MidiSettings&, const MidiSettings&) = default;
};

struct MidiLearn // a controller and a stable parameter key, shared across the scenes of one project
{
    int channel = 1;   // 1–16
    int controller = 0; // CC number 0–127
    std::string param {}; // parameter key
    int track = -1;       // −1 = the selected track or a bus
    std::string port {};  // MIDI input id. Older projects without one match any port.
    int mode = 0;         // 0 absolute, 1 two's complement, 2 binary offset
    std::string pluginId {}, pluginParam {}; // for plug-in targets only: CLAP id or LV2 symbol
    Unknown unknown {};
    friend bool operator== (const MidiLearn&, const MidiLearn&) = default;
};

struct SampleRef // a sample of the pool: tracks refer to it by id
{
    std::string id {};   // content hash
    std::string path {}; // "$Lib/…", "$Bundle/…", "$Ext:<name>/…" or absolute
    std::string name {};
    bool elsewhere = false; // the project was saved to another disk than its file: only the same recording stands in for it
    Unknown unknown {};
    friend bool operator== (const SampleRef&, const SampleRef&) = default;
};

// Where an imported project came from (a later importer can re-import an unedited one).
struct ProjectOrigin
{
    std::string format {};    // "" = made here; "sp16-prj" = a stock project / resume file
    std::string file {};      // the source's file name
    std::string contentId {}; // "sha256:<hex>" of the source's bytes
    int sourceVersion = 0, sourceMinorVersion = 0;
    int importer = 0; // the importer's version
    bool nativeEnvelopeTiming = false; // a DriftOS package can carry native timing
    // The scenes (bits) of an importer before 18 whose RETRIGGER SPEEDs have been corrected (interop/sp16/EarlierRetrigs.h).
    int stockRetrigs = 0;
    Unknown unknown {};
    friend bool operator== (const ProjectOrigin&, const ProjectOrigin&) = default;
    bool imported() const noexcept { return ! format.empty(); }
    // Stock 1.60 writes project format version 3. A DriftOS package can restore its native timing.
    bool usesStockTiming() const noexcept
    {
        return format == "sp16-prj" && sourceVersion == 3 && ! nativeEnvelopeTiming;
    }
};

struct Project
{
    ProjectSettings settings {};
    ProjectOrigin origin {};
    std::array<Scene, base::kScenes> scenes;
    Arrangement arrangement {};
    RibbonSettings ribbon {};
    MidiSettings midi {};
    std::vector<MidiLearn> midiLearn {};
    std::vector<SampleRef> samples {};
    Unknown unknown {};
    friend bool operator== (const Project&, const Project&) = default;

    const SampleRef* sample(std::string_view id) const noexcept;
    int masterVolumeForScene(int scene) const noexcept
    {
        const int volume = scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))].masterVolume;
        return settings.masterVolumePerScene && volume >= 0 ? volume : settings.masterVolume;
    }
    bool stockEnvelopeTiming(int scene) const noexcept
    {
        return scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))].stockEnvelopeTiming.value_or(
            origin.usesStockTiming());
    }
    // The part of a step's LENGTH that SWING takes, in steps (musictime::soundingLength): what a LENGTH written from a
    // note that was heard has to add. `ownGrid`: POLYMETER plays the track, and there no step is always a swung one.
    double swingInLength(TrackType type, bool ownGrid, int step) const noexcept
    {
        const bool sendsNotes = type == TrackType::Midi || type == TrackType::As1;
        if (! origin.usesStockTiming() || ! sendsNotes || ownGrid || (step & 1) == 0)
            return 0.0;
        return std::clamp(settings.swing, 0, musictime::kMaxSwing) / static_cast<double>(musictime::kSwingPerStep);
    }
};

// A new project as the manual describes it: the header defaults plus the per-index ones (track n and scene n take
// palette colour n).
std::unique_ptr<Project> newProject();
} // namespace model
