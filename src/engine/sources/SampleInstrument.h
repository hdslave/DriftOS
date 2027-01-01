// The source of a SAMPLE track (plan §5.2; ported from v1 engine/trigger/TrackSource, its sample half): TrackVoice ×
// the track's lane of the engine's AmpEnvelopeBank. Real-time: everything but prepare()/attach() is noexcept,
// allocation-free and lock-free; one per track, a plain member array of the SourceBank.
//
// Per block (the NoteRouter pushes in frame order, then the bank renders):
//   On        envelope trigger (gate as the router resolved it) + voice start at the event frame with a 1 ms onset
//   delay on idle stock-format tracks, the step's
//             playback locks (SEQ-021) and the pad-scale / MIDI note offset in cents (PLY-022)
//   Half      envelope trigger only, and only while the voice sounds (SEQ-011: the sample is not restarted)
//   LockOnly  the locks only (envelope release lock, playback locks of the sounding note)
//   Off       gate off of note `noteId`: the envelope enters its release at the event frame if that note sounds
//   AllOff    gate off of whatever sounds
//   Choke     the voice fades out over 2 ms (PLY-042), the envelope is dropped once it is silent
// render(): when the block has a voice start, the envelope's gains are rendered first so the old note moves to the
// voice's release tail with the gain it had just before the start frame (sample-accurate PLY-042 handoff); else
// AmpEnvelopeBank::process multiplies in place. The voice's tails (post-envelope) are added last. The envelope
// finishing stops the voice; a voice that stopped (sample end, choke, type change, no sample) resets its envelope,
// so idle tracks cost one branch.
#pragma once

#include "engine/Block.h"
#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/PluginPlay.h"
#include "engine/voice/PlaybackParams.h"
#include "engine/voice/SliceMap.h"
#include "engine/voice/TrackVoice.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::sources
{
class SampleInstrument final : public notes::NoteSink
{
public:
    static constexpr int kMaxStarts = 8; // voice starts per block (≥ TrackVoice::kMaxEventsPerBlock)

    SampleInstrument() noexcept;
    ~SampleInstrument() override;
    SampleInstrument(const SampleInstrument&) = delete;
    SampleInstrument& operator= (const SampleInstrument&) = delete;

    // ---- message thread ----
    void prepare(double sampleRate, int maxBlock);
    void attach(mod::AmpEnvelopeBank* bank, int lane) noexcept;
    // Track exchange (SourceBank::exchangeTracks): the two instruments swap their voice, locks, slices and pending
    // starts; each keeps its envelope lane (the bank exchanges the lanes, AmpEnvelopeBank::exchangeLanes).
    void exchange(SampleInstrument& o) noexcept;

    // ---- audio thread ----
    void setSample(const voice::SampleBuffer* b, bool keepVoice = false) noexcept;
    bool needsPrintStretch(double bpm) const noexcept;
    void startPrint(int start, int length, int offset, int frame, bool stepsMuted, float recordedBpm,
                    double transportBpm, bool wrap) noexcept;
    float playbackTempo(float sampleBpm) const noexcept { return playingPrint_ ? printTempo_ : sampleBpm; }
    void setPlayback(const voice::PlaybackParams& p) noexcept; // the track's current playback parameters
    void setRegionModulation(bool start, const mod::ModValue& value) noexcept;
    // The track's installed slice table (null = the default grid). An On with a slice lock (SLICE pad mode, a
    // sequencer step) plays [start, next start) of that slice with the track's envelope, pitch, loop and FX
    // (SLC-004; the loop runs inside the slice); a slice the grid lacks is silent. The slice's own sound goes on top:
    // its REVERSE turns the direction the note would have had (the track's, or the step's lock), its PITCH adds to the
    // note's as a transposition does, its LEVEL is the voice's gain, before the envelope (BYPASS keeps it).
    // `edited`: the scene's table was edited, so a sounding slice takes on its new sound (followSliceEdit), also when
    // the scene is installed again in the same block.
    void setSliceMap(const voice::SliceMap* map, bool edited = false) noexcept
    {
        sliceEdited_ = edited || (sliceEdited_ && map == sliceMap_);
        sliceMap_ = map;
    }
    int playingSlice() const noexcept { return voice_.mainActive() ? noteSlice_ : -1; } // −1 = whole region / idle
    void push(const notes::NoteEvent& e) noexcept override { pushChord(e, nullptr); }
    void pushChord(const notes::NoteEvent&, const notes::PluginPlay*) noexcept;
    void allNotesOff(int frame) noexcept override;
    // Collect sequenced pad flashes during NoteRouter::process, using the selected SAMPLE track's scale.
    void beginScalePadHits(std::span<const std::int8_t> pads) noexcept;
    std::uint16_t endScalePadHits() noexcept;
    void fadeBeforeZeroLock(int frame, const notes::LockSet*) noexcept;
    // A STOP (Engine::stepTransport): the sounding note and a start not yet played fade or drop; loopsOnly (pause or
    // STOP LOOPS): only looping ones. True when one did.
    bool stopPlayback(bool loopsOnly) noexcept;
    void choke(int frame) noexcept; // TRK-020: 2 ms fade of the sounding note, pending starts of this block dropped
    void stop() noexcept;           // TRK-002 (type change), a frozen track's STOP: its sounding note fades out (2 ms)
    // UNFREEZE while the transport plays (SourceBank::handOver): the print plays on as it is, its notes gone to the
    // track's plug-in, until the plug-in takes over at a pattern's top. The track's own sample and playback, as they
    // arrive meanwhile, wait until the print is silent: a print's head reads the track's region, which would move it.
    bool beginCarry() noexcept; // false: not a frozen track's playback, or no print loaded
    bool carrying() const noexcept { return carrying_; }
    // A pass's top before the plug-in is there: the print from its start, going on from its loop's end as a frozen
    // track's downbeat does.
    void restartCarry(int frame, double bpm) noexcept;
    // Block start, playing: a tempo change before the top stretches the print from where its head is, as a frozen
    // track's (Engine::stepProducers), so it keeps its pitch.
    void chaseCarryTempo(double bpm) noexcept;
    void endCarry(int frame) noexcept; // the plug-in takes over at `frame`: the print fades out there
    // STOP, another scene, plug-in or type: stop() as a frozen track's, then (once silent) what waited.
    void cancelCarry() noexcept;
    // Writes one block into l/r (overwritten). false = silent block (l/r untouched).
    bool render(float* l, float* r, voice::LayerRead* layer = nullptr) noexcept;

    // ---- state ----
    bool hasSample() const noexcept { return voice_.sample() != nullptr; }
    bool sounding() const noexcept { return voice_.active(); }
    // Note starts queued for this block's render (the track sounds from this block on, though not active yet).
    bool hasPendingStarts() const noexcept { return numStarts_ != 0 || pending_.frame >= 0; }
    // True only when render would leave all state alone, including the envelope lane and print handoff.
    bool renderIdle() const noexcept
    {
        return ! voice_.active() && ! voice_.hasPendingEvents() && ! hasPendingStarts() && ! closing_ &&
               ! voice_.scratchEngaged() && rising_ == 0 && ! printFading_ && printMuteFrames_ == 0 &&
               (bank_ == nullptr || bank_->finished(lane_));
    }
    float playPosition() const noexcept { return voice_.playPosition(); } // PlayheadFeed (PLY-045)
    voice::TrackVoice& voice() noexcept { return voice_; }
    const voice::TrackVoice& voice() const noexcept { return voice_; }
    // The pitch (cents) the track's notes play before modulation: the stored pitch or the last trigger's step lock
    // (the mod matrix's base for playback.pitch, FX-084: "the stored or locked value").
    float basePitchCents() const noexcept { return basePitch_; }
    // The track's stored pitch (cents), and the pitch its notes are heard at: the base above with the mod matrix's
    // pitch modulation applied (LFO, ENV, AT, the strip, motion lanes; one clamp to ±24 st), the UI's live PITCH.
    float storedPitchCents() const noexcept { return base_.pitchCents; }
    float heardPitchCents() const noexcept;
    // The MASTER TEMPO note starts this block's render will ask the stretcher bank to prime (the block's pending
    // starts and the voice's deferred one): the engine grants them in track order before the render.
    int masterTempoStarts() const noexcept;

private:
    struct RegionModulation
    {
        mod::ModValue start, length;
        static bool active(const mod::ModValue& value) noexcept { return value.hasOverride || value.offset01 != 0.0f; }
        bool active() const noexcept { return active(start) || active(length); }
    };

    struct Start
    {
        std::uint8_t frame;
        float cents; // the note's transposition and its slice's PITCH
        voice::PlaybackParams params;
        std::int8_t slice; // −1 = the track's region
        bool rejoin = false; // a printed phrase started off its own loop (a locate, a switch): the old one fades
        bool rise = false;   // the raw loop taking over from its stretched head on its downbeat: it fades in
        std::int32_t noteId = 0;
        std::uint64_t regionLocks = 0; // explicit Revert frame locks captured at onset
        unsigned envelopeStart = 0;
        voice::SliceSound sound {};
    };

    struct PendingStart
    {
        Start start{};
        notes::NoteEvent event{};
        std::array<float, model::kLockSlotCount> lockValues{};
        std::uint64_t lockMask = 0, lockMaskHi = 0;
        int frame = -1;
    };
    void queueStart(notes::NoteEvent, const Start&) noexcept;
    void applyTune(voice::PlaybackParams&) const noexcept;
    mod::Mode2000Note mode2000Note(const voice::PlaybackParams&) const noexcept;
    void startPendingThrough(int frame) noexcept;
    void releasePending(std::int32_t noteId) noexcept;

    int resolveSlice(const notes::NoteEvent& e, std::uint64_t mask, const float* values,
                     const std::uint8_t* change) noexcept;
    // Keep the sounding numbered slice, frame locks and modulation through unrelated edits.
    voice::PlaybackParams withNoteRegion(voice::PlaybackParams p, std::uint64_t mask) const noexcept;
    voice::Region modulatedRegion(voice::Region region, int slice, const RegionModulation& modulation) const noexcept;
    // The slice's region, read in the direction its sound gives it. False: there is no such slice.
    bool applySlice(voice::PlaybackParams& p, int slice, const voice::SliceSound& sound) const noexcept;
    std::int64_t sampleFrames() const noexcept { return hasSample() ? voice_.sample()->frames : 0; }
    void followSliceEdit() noexcept;
    void recordScaleHit(const notes::NoteEvent& e, float relativeCents) noexcept;

    // The pending frame and the flags checked by render stay together, ahead of the voice and event arrays.
    PendingStart pending_;
    mod::AmpEnvelopeBank* bank_ = nullptr;
    int lane_ = 0;
    int numStarts_ = 0;
    unsigned envelopeStarts_ = 0; // unique IDs within the queued gain events for the current block
    float pitchStepCents_ = 0.0f; // the pitch pitchStep_ is for (2000 MODE's envelope)
    std::int32_t pitchStep_ = model::ampenv2000::kUnityPitch;
    // A STOP STEPS mute or a choke gates the playing print while its read head follows the transport: it fades out
    // over the choke fade (printClosing_: its frames so far) and stays silent until the next real hit opens the gate
    // at its exact frame, including a ratchet.
    std::uint64_t printMuteFrames_ = 0;
    int printClosing_ = 0;
    int printStart_ = -1, printLength_ = 0;
    bool stretchedPrint_ = false;
    float printTempo_ = 0;
    bool playingPrint_ = false;
    // The track stopped playing the print while its head still sounds: until that head ends or a note takes over
    // from it, the track's amp envelope (idle: it shaped no note) does not apply to it.
    bool printFading_ = false;
    int rising_ = 0; // frames of the raw loop's fade-in still to play (Start::rise)
    // The carried print (beginCarry), then its fade (closing_): what setSample / setPlayback gave meanwhile.
    bool carrying_ = false, closing_ = false;
    bool sliceEdited_ = false; // the slice table was edited: the sounding slice still has to take it on

    voice::TrackVoice voice_;
    voice::PlaybackLocks locks_;
    voice::PlaybackParams base_ {};
    float basePitch_ = 0.0f;
    std::array<Start, kMaxStarts + 1> starts_; // written before read; the last is where a full block fills in one more
    int onsetFrames_ = 44;
    bool carryHasSample_ = false, carryKeepVoice_ = false, carryHasPlayback_ = false;
    const voice::SampleBuffer* carrySample_ = nullptr; // one reference while held
    voice::PlaybackParams carryPlayback_ {};
    bool waits() const noexcept { return carrying_ || closing_; }
    void applyCarried() noexcept;
    void mutePrint(int frame, bool mute) noexcept;
    void gatePrint(float* l, float* r, std::uint64_t muted) noexcept;
    void leavePrint() noexcept;
    void fadeIn(float* l, float* r, int from, int to) noexcept;
    std::span<const std::int8_t> scalePads_ {};
    std::uint16_t scalePadHits_ = 0;
    const voice::SliceMap* sliceMap_ = nullptr;
    int heldSlice_ = -1, liveSlice_ = -1, noteSlice_ = -1; // Hold lock, last pad slice (REPEAT hits), sounding
    voice::SliceSound noteSound_ {};                       // what the sounding slice plays with
    voice::Region noteRegion_ {};
    std::uint64_t noteRegionLocks_ = 0;
    RegionModulation regionMod_ {}, noteRegionMod_ {};
    alignas(16) float gain_[kBlockFrames] {};
    alignas(16) float tailL_[kBlockFrames] {};
    alignas(16) float tailR_[kBlockFrames] {};
};
} // namespace engine::sources
