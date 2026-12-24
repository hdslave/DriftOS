// The 16 track LFOs as an engine stage, and the engine's track-parameter sink of the ModMatrix (LFO-001…013,
// FX-083…085; ported from v1 engine/modulation/LfoStage). Plain members of the engine, called once per block.
//
// Block order (after the router and the FX step locks, before the sources render):
//   lfo.process(ctx, scene, router.blockEvents(), matrix)   restarts (transport start, triggers per MODE / TRIGGER
//                     ON), step locks of LfoSpeed / LfoDepth / LfoPhase, and one advanceBlock per LFO. Each active
//                     destination receives the waveform at its own depth. Bypass clears both routes.
//   sink.beginBlock(); matrix.applyBlock(fxBank, sink)
//
// Values (per scene and track, model::Lfo through fromModel; typed setters, no string ids on the audio thread):
// Speed 0–127 (fine 0.1), depth 0–127, second depth −64…63, phase 0–127, shape, two destination ParamIds resolved
// from the model keys on the message thread, sync, mode, trigger on, random start, and bypass. A scene switch
// reconfigures the LFOs and keeps their phases running.
//
// Trigger (LFO-007): FREE runs from transport start and never restarts on triggers; TRIGGER restarts at the phase
// offset on the chosen triggers — PAD: On hits of pads, MIDI and the strip's REPEAT; STEP: sequencer On / Half steps
// and their ratchet repeats (our reading of the stock TRIGGER ON); PAD & STEP: both — ONE SHOT restarts like TRIGGER
// and holds after one cycle. Every mode restarts at the transport start (renders repeat). SYNC restarts are anchored
// at the trigger's exact PPQ.
// Locks (LFO-010): a step's LfoSpeed / LfoDepth / LfoPhase lock applies from its trigger and reverts at the track's
// next step unless its change type is Hold or Glide (SEQ-021); ratchet repeats and the sequencer's Offs re-apply
// nothing.
#pragma once

#include "engine/BlockContext.h"
#include "engine/mod/Lfo.h"
#include "engine/mod/ModMatrix.h"
#include "engine/notes/NoteEvent.h"
#include "model/LfoLaw.h"
#include "model/Track.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::mix
{
class Mixer;
}
namespace engine::sources
{
class SourceBank;
}

namespace engine::mod
{
struct LfoParams // [scene][track]; the catalogue's defaults
{
    float speed = 21.0f; // knob 0–127
    std::uint8_t depth = 63, phase = 0, randomStart = 0;
    LfoShape shape = LfoShape::Sine;
    model::LfoTriggerMode mode = model::LfoTriggerMode::Retrigger;
    model::LfoTriggerOn triggerOn = model::LfoTriggerOn::Pad;
    bool sync = false, bypass = false;
    params::ParamId destination = kNoDest, destination2 = kNoDest;
    std::int8_t depth2 = 0;
    params::ParamId envelopeDestination = kNoDest, aftertouchDestination = kNoDest;
    std::int8_t envelopeDepth = 0, aftertouchDepth = 0;
    std::uint8_t envelopeAttack = 0, envelopeHold = 0, envelopeDecay = 64;
    bool useAftertouchMappings = false;
    float via = 0, via2 = 0;

    static LfoParams fromModel(const model::Lfo& l, params::ParamId dest, params::ParamId dest2 = kNoDest,
                               params::ParamId envelope = kNoDest, params::ParamId aftertouch = kNoDest) noexcept;
    friend bool operator== (const LfoParams&, const LfoParams&) = default;
};

class LfoStage
{
public:
    void prepare(double sampleRate) noexcept;

    // ---- audio thread ----
    void setParams(int scene, int track, const LfoParams& p) noexcept; // takes effect at this block's process()
    void setRoutes(int scene, int track, const base::RouteBank& bank) noexcept;
    unsigned pluginMask() const noexcept { return pluginMask_; }
    std::span<const base::PluginOffset> pluginOffsets(int track) const noexcept
    {
        const auto& out = offsets_[ti(track)];
        return {out.items.data(), out.count};
    }
    void setSyncTable(model::lfo::SyncTable t) noexcept;              // STEPS (default) or MUSICAL divisions
    // Sequencer decisions precede router triggers and matrix publication. Read only.
    int stepChance(int scene, int track, int chance, double blockPpq, double gridPpq,
                   double ppqPerFrame, bool start) const noexcept;
    // Whether stepChance() can answer with anything but the chance it is given.
    bool movesSteps(int scene, int track) const noexcept;
    // Restarts, locks, one value per LFO → the matrix (see the file comment).
    void process(const BlockContext& ctx, int scene, std::span<const notes::NoteEvent> events, ModMatrix& matrix,
                 sources::SourceBank* sources = nullptr, std::span<const std::uint8_t> pressure = {}) noexcept;
    // The same with AT DEST's pressure already followed (0–1 per track, PressureFollow::dest: ATTACK / RELEASE).
    void process(const BlockContext& ctx, int scene, std::span<const notes::NoteEvent> events, ModMatrix& matrix,
                 sources::SourceBank* sources, std::span<const float> pressure) noexcept;

    std::uint16_t aftertouchMappings(int scene) const noexcept
    {
        return aftertouchMappings_[static_cast<std::size_t>(scene & (kScenes - 1))];
    }

    // ---- inspection (audio thread / tests) ----
    const Lfo& lfo(int track) const noexcept { return lfo_[identicalUnrouted_ ? 0 : ti(track)]; }
    const LfoParams& params(int scene, int track) const noexcept
    {
        return params_[static_cast<std::size_t>(scene & (kScenes - 1))][ti(track)];
    }
    params::ParamId appliedDestination(int track) const noexcept { return applied_[ti(track)]; }
    float amount(int track) const noexcept { return amount_[ti(track)]; } // 0 = not applied
    model::lfo::SyncTable syncTable() const noexcept { return table_; }
    // Track exchange (Engine::exchangeTracks): the scene's LFO parameters of tracks a and b, and, when `live`, the
    // running LFOs (phase, locks, the destination and amount the matrix holds), so both run on unbroken.
    void exchangeTracks(int scene, int a, int b, bool live) noexcept;

private:
    static std::size_t ti(int track) noexcept { return static_cast<std::size_t>(track & (kTracks - 1)); }
    struct Locks
    {
        std::uint8_t mask = 0, hold = 0; // bit 0 speed, 1 depth, 2 phase
        float value[3] {};
    };
    void configureWave(Lfo& l, float& lastSpeed, const Locks& locks, const LfoParams& p) const noexcept;
    void configure(int track, const LfoParams& p) noexcept; // shape, speed, sync, depth, phase, seed, one-shot
    void applyLocks(int track, const notes::LockSet* locks) noexcept;

    struct Offsets
    {
        std::array<base::PluginOffset, base::kMatrixTargets> items {};
        unsigned count = 0;
    };
    std::array<std::array<base::RouteBank, kTracks>, kScenes> banks_ {};
    std::array<Offsets, kTracks> offsets_ {};
    std::array<float, kTracks> velocity_ {};
    unsigned pluginMask_ = 0;
    std::array<std::array<LfoParams, kTracks>, kScenes> params_ {};
    std::array<std::uint16_t, kScenes> aftertouchMappings_ {}; // useAftertouchMappings bits by scene
    std::array<Lfo, kTracks> lfo_ {};
    std::array<Locks, kTracks> locks_ {};
    std::array<params::ParamId, kTracks> applied_ {}; // the destination the matrix holds for each LFO
    std::array<params::ParamId, kTracks> applied2_ {};
    std::array<params::ParamId, kTracks> appliedEnvelope_ {}, appliedAftertouch_ {};
    struct ModEnvelope
    {
        float level = 0.0f, rise = 0.0f;
        int attackLeft = 0, holdLeft = 0;
    };
    std::array<ModEnvelope, kTracks> envelope_ {};
    std::array<int, 128> durationBlocks_ {};
    std::array<float, 128> attackStep_ {};
    std::array<float, 128> decayFactor_ {};
    std::array<float, kTracks> amount_ {};
    std::array<float, kTracks> speedSet_ {};          // the speed knob value last converted (the law only on change)
    std::uint16_t dirty_ = 0xFFFF;                     // bit t = reconfigure LFO t at the next process()
    std::uint16_t routed_ = 0;                         // tracks with any configured modulation destination
    bool identicalUnrouted_ = false; // all oscillator states match, with no continuous routes
    double secondsPerFrame_ = 1.0 / base::kEngineRate;
    int scene_ = -1;
    model::lfo::SyncTable table_ = model::lfo::SyncTable::Steps;
};

// The engine's track destinations (ModMatrix::applyBlock → ParamStateSink), on top of their stored or locked base and
// clamped to the ParamSpec range (FX-084 / LFO-003); an Override replaces that base, the Offsets add:
//   playback.pitch      → the track's TrackVoice::setModCents(voice::ModSource::Lfo, …): the matrix sum in one slot,
//                         clamped against the pitch the notes play (SampleInstrument::basePitchCents)
//   playback.start/length → SampleInstrument latches the modulation at each start, within the sample or selected slice
//   env.velocity/attack/hold/release → AmpEnvelopeBank::setModulation (from its next segment or trigger)
//   track.volume/pan, send.amount → mix::Mixer::setModulation (index offset, absolute override; MIX-002 ramps)
// Any other id: not a track destination yet (modulate() returns false; MIDI / plugin destinations come with their
// sinks).
class TrackModSink final : public ParamStateSink
{
public:
    void attach(sources::SourceBank* sources, mix::Mixer* mixer) noexcept
    {
        sources_ = sources;
        mixer_ = mixer;
    }
    bool modulate(int track, params::ParamId dest, const ModValue& v) noexcept override;
    void release(int track, params::ParamId dest) noexcept override;

private:
    bool apply(int track, params::ParamId dest, const ModValue* v) noexcept; // null = release

    sources::SourceBank* sources_ = nullptr;
    mix::Mixer* mixer_ = nullptr;
};
} // namespace engine::mod
