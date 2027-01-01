// The stock project importer (plan §11.4): container → tree → StockIR (pass 1) → model through semantic rules
// (pass 2: track types first, then patterns with the lock rules of each track's kind) → samples (pass 3, through the
// caller's resolver). Every value that does not map one to one is in the MigrationReport; nothing is clamped,
// approximated or dropped silently. Pure (no file access). Worker threads only.
//
// Fixes v1's I1 (MIDI/AS-1 locks decoded with the sample table), I3 (velocity forced to 127), I4 (AS-1 imported as
// MIDI + DRUM MAP), I5 (bank/program 0 = off), I6 (ranges; one bad channel resetting all 16), I7 (older StepData).
#pragma once

#include "base/RetriggerRates.h"
#include "model/Project.h"
#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/StockIR.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace services::interop::sp16
{
// The importer's version, kept in ProjectOrigin.importer (v1's importers were 1 and 2). What an older one read wrongly
// is corrected when its project opens: store::openBundle, and EarlierRetrigs.h for RETRIGGER SPEED.
inline constexpr int kStockSequencerImporterVersion = 11;
// A SAMPLE track's slot 13 is VOLUME and 15 SEND AMOUNT. Earlier importers read the two the other way round: opening
// a bundle they made converts its scenes (store::openBundle, which keeps this number as kStockMixerLockImporter).
inline constexpr int kStockMixerLockImporterVersion = 12;
// OFF SET (the track's and the OFFSET lock in word 10) as the unit counts it, 1/48 step. Earlier importers halved it
// toward zero into 1/24 step (StockOffsetLayout::Halved); store::openBundle doubles what they wrote.
inline constexpr int kStockOffsetImporterVersion = 13;
// SWING and the two QUANTIZE settings as the unit stores them: SWING 0–100 % as shown, every second step late by
// swing / 300 of a step (this app's SWING counts % of a step: a third of the unit's), and QUANTIZE (BPM/QUANTIZE) and
// PATTERN QUANTIZE as packed hi/lo ratios of a beat. Earlier importers read SWING as this app's unit and the ratios as
// fractions of a whole note, as earlier releases' exports wrote them (StockTransportLayout::Legacy).
inline constexpr int kStockTransportImporterVersion = 14;
// All nine of the unit's RETRIGGER SPEEDs. Earlier importers knew six (StockRetrigLayout::SixSteps).
inline constexpr int kNineRetrigsImporterVersion = 15;
inline constexpr int kStockCompressorOptionsImporterVersion = 16;
// EMBER16's patterns of more than 64 steps, and the options of its FX3 and bus effects. Earlier importers left them out:
// updateTristanExtras leaves what EMBER16 saved there alone in the packages of a project they imported.
inline constexpr int kEmberSequenceImporterVersion = 17;
// RETRIGGER SPEED as the unit plays it, a fraction of a beat. Earlier importers took it for a fraction of a step, four
// times as fast (StockRetrigLayout::Steps).
inline constexpr int kStockRetrigImporterVersion = 18;
inline constexpr int kAllStockRetrigs = (1 << base::kScenes) - 1; // ProjectOrigin::stockRetrigs of a corrected project
inline constexpr int kImporterVersion = kStockRetrigImporterVersion;

// One stock sample URL ("$Int0/%Smp/Kicks/k1.wav") → the pool entry, or nullopt when the file cannot be found (the
// track keeps a reference marked missing: id "sp16:<url>"). Called once per distinct URL; what it guessed (a path
// alias, a file found by name) goes in the report. StockDisk::resolver() is the one for a stock disk.
using SampleResolver = std::function<std::optional<model::SampleRef>(const std::string& url, MigrationReport& report)>;

enum class StockLfoLayout { Stock, Legacy };
enum class StockSequencerLayout { Stock, Legacy };
enum class StockMixerLockLayout { Stock, Legacy }; // Legacy: SAMPLE track slot 13 SEND AMOUNT, 15 VOLUME
enum class StockOffsetLayout { Stock, Halved };    // Halved: OFF SET in 1/24 step, as importers before 13 read it
enum class StockTransportLayout { Stock, Legacy }; // Legacy: SWING and QUANTIZE as importers before 14 read them
// RETRIGGER SPEED, Steps: as importers before 18 read it. SixSteps: as they did when this app had six rates.
enum class StockRetrigLayout { Stock, Steps, SixSteps };

// Legacy readings are used to verify and restore sidecars written by earlier releases (the mixer and offset ones only
// verify: a restored project keeps the unit's VOLUME and SEND AMOUNT, and OFF SET in 1/48 step).
struct StockProjectLayout
{
    StockLfoLayout lfo = StockLfoLayout::Stock;
    StockSequencerLayout sequencer = StockSequencerLayout::Stock;
    StockMixerLockLayout mixer = StockMixerLockLayout::Stock;
    StockOffsetLayout offsets = StockOffsetLayout::Stock;
    StockTransportLayout transport = StockTransportLayout::Stock;
    StockRetrigLayout retrig = StockRetrigLayout::Stock;
    bool legacyCompressorOptions = false; // importers before 16 ignored the named options
    bool delayOption = false; // read a delay's second option, as 0.0.7 did: only to write and verify the sidecar's hash
};

struct ImportOptions
{
    SampleResolver samples {}; // null: every sample missing
    StockProjectLayout layout {};
    bool legacyLoopVelocity = false; // only for checking sidecars hashed when omitted velocity always meant ON
    // A new project that also gets the RETRIGGER SPEEDs as StockRetrigLayout::Stock reads them, the tracks' and the locks.
    model::Project* playedSpeeds = nullptr;
};

struct Imported
{
    std::unique_ptr<model::Project> project;
    MigrationReport report;
};

// The tree of a stock project (ProjectData root).
Result<Imported> importTree(const Node& root, const ImportOptions& options = {});
// A .prj / data.rsm file's bytes ("vltrgzip" container).
Result<Imported> importPrj(std::span<const std::byte> bytes, const ImportOptions& options = {});

// How one stock lock word slot is read on one kind of track (exposed for the coverage and contract tests).
enum class LockCodec : std::uint8_t
{
    Raw,            // value22 as is
    Cents,          // value22 cents → semitones
    Frames,         // value22 + highSlot's value22 × 1,411,200
    Norm127,        // value22 / 2^21−1 = k/127 → index 0–127 (attack and LFO speed)
    EnvHoldRelease, // as Norm127, ≥ 1 → 128 (INF)
    LegacyFlag,     // the LOOP word in older hdslaveOS exports
    Fx,             // value22 / 2^21−1, 0–1
    QuarterSteps,   // value22 / 4 steps (MIDI LENGTH, as MidiNoteData.length)
    Offset,         // 1/48 step, as the unit and the native model count it
    RetrigSpeed,    // stock rate 0–8 → native index
    MidiVelocity,   // MIDI VELOCITY lock, 0 (OFF) to 127
};

// Stock rates 0–8: 1/16, 1/12, 1/8, 1/6, 1/4, 1/3, 1/2, 2/3 and 1 beat, that is a quarter step to four steps. This app
// has the same nine, and four faster ones that the unit does not.
inline constexpr int kStockRetrigRates = 9;
inline constexpr int kFasterThanStock = base::retrig::kCount - kStockRetrigRates;
constexpr int retrigFromStock(int word) noexcept
{
    return base::retrig::kByDuration[std::clamp(word, 0, kStockRetrigRates - 1) + kFasterThanStock];
}
// The stock rate nearest to a native one: rate 0 for the four faster ones.
constexpr int retrigToStock(int index) noexcept
{
    return std::max(0, base::retrig::kPosition[std::clamp(index, 0, base::retrig::kCount - 1)] - kFasterThanStock);
}
constexpr bool stockHoldsRetrig(int index) noexcept { return retrigFromStock(retrigToStock(index)) == index; }
inline constexpr int kLegacyRetrigFromStock[] = {0, 0, 0, 1, 2, 3, 4, 4, 5}; // StockRetrigLayout::SixSteps
// The native index of a track's RETRIGGER SPEED property. Nothing: a value that this app does not know.
std::optional<int> readRetrigSpeed(const Var& value, StockRetrigLayout layout) noexcept;
// The same for the word of a step's lock. Legacy sequencer words are the index, in range or not.
int readRetrigSpeed(int word, const StockProjectLayout& layout) noexcept;

struct LockRule
{
    int slot;              // the word's position 0–34 in the record
    model::LockSlot target;
    LockCodec codec;
    int highSlot;          // Frames: the slot of the high part, else −1
    Evidence evidence;     // how the slot's meaning is known
    std::string_view what; // for the report
};

std::span<const LockRule> sampleLockRules() noexcept; // SAMPLE and THRU tracks
std::span<const LockRule> sampleLockRules(StockMixerLockLayout) noexcept; // Legacy: slot 13 SEND AMOUNT, 15 VOLUME
std::span<const LockRule> midiLockRules() noexcept;   // MIDI and AS-1 tracks
// The stock file has a word for this lock on this kind of track. The exporter writes these; the project sidecar keeps
// every other lock.
bool stockHoldsLock(model::TrackType type, model::LockSlot slot) noexcept;

// Stock track destinations and FX1 / FX2 knob ids. A track parameter has effect Off.
struct LfoTarget
{
    std::string key;
    model::EffectType effect = model::EffectType::Off;
};
std::optional<LfoTarget> lfoTarget(std::int64_t id);
std::optional<std::int64_t> lfoId(const model::Track& track);
} // namespace services::interop::sp16
