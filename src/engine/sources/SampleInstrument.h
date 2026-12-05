// The source of a SAMPLE track (plan §5.2; ported from v1 engine/trigger/TrackSource, its sample half): TrackVoice ×
// the track's lane of the engine's AmpEnvelopeBank. Real-time: everything but prepare()/attach() is noexcept,
// allocation-free and lock-free; one per track, a plain member array of the SourceBank.
//
// Per block (the NoteRouter pushes in frame order, then the bank renders):
//   On        envelope trigger (gate as the router resolved it) + voice start at the event frame with the step's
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
#include "engine/sources/FrozenNotes.h"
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
    void setSample(const voice::SampleBuffer* b) noexcept
    {
        // A frozen track's recordings being heard fade out from the old buffer (still valid here). The print they
        // replaced held nothing to hear, so it stops at once instead of fading out with the sounding note.
        if (b != voice_.sample() && frozenNotes_.fadeOut(0))
            voice_.stop(0, 0.0f);
        voice_.setSample(b);
    }
    bool needsPrintStretch(double bpm) const noexcept;
    FrozenNotes& frozenNotes() noexcept { return frozenNotes_; }
    void startPrint(int start, int length, int offset, int frame, bool stepsMuted, float recordedBpm,
                    double transportBpm, bool wrap) noexcept;
    float playbackTempo(float sampleBpm) const noexcept { return playingPrint_ ? printTempo_ : sampleBpm; }
    void setPlayback(const voice::PlaybackParams& p) noexcept; // the track's current playback parameters
    // The track's installed slice table (null = the default grid). An On with a slice lock (SLICE pad mode, a
    // sequencer step) plays [start, next start) of that slice with the track's envelope, pitch, loop and FX
    // (SLC-004; the loop runs inside the slice); a slice the grid lacks is silent.
    void setSliceMap(const voice::SliceMap* map) noexcept { sliceMap_ = map; }
    int playingSlice() const noexcept { return voice_.mainActive() ? noteSlice_ : -1; } // −1 = whole region / idle
    void push(const notes::NoteEvent&) noexcept override;
    void allNotesOff(int frame) noexcept override;
    // Collect sequenced pad flashes during NoteRouter::process, using the selected SAMPLE track's scale.
    void beginScalePadHits(std::span<const std::int8_t> pads) noexcept;
    std::uint16_t endScalePadHits() noexcept;
    void stopPlayback(bool loopsOnly) noexcept { voice_.stopPlayback(loopsOnly); }
    void choke(int frame) noexcept; // TRK-020: 2 ms fade of the sounding note, pending starts of this block dropped
    void stop() noexcept;           // TRK-002 (type change): the sounding note fades out over 2 ms
    void releasePrint() noexcept;   // a soft STOP or PAUSE of a frozen track: its notes' recordings ring out
    // Writes one block into l/r (overwritten). false = silent block (l/r untouched).
    bool render(float* l, float* r) noexcept;

    // ---- state ----
    bool hasSample() const noexcept { return voice_.sample() != nullptr; }
    bool sounding() const noexcept { return voice_.active(); }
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
    struct Start
    {
        std::uint8_t frame;
        float cents;
        voice::PlaybackParams params;
        std::int8_t slice; // −1 = the track's region
        bool rejoin = false; // a printed phrase started off its own loop (a locate, a switch): the old one fades
        bool rise = false;   // the raw loop taking over from its stretched head on its downbeat: it fades in
    };

    int resolveSlice(const notes::NoteEvent& e, std::uint64_t mask, const float* values,
                     const std::uint8_t* change) noexcept;
    voice::PlaybackParams withNoteSlice(voice::PlaybackParams p) const noexcept; // the sounding slice's region
    bool applySlice(voice::PlaybackParams& p, int slice) const noexcept;
    void recordScaleHit(const notes::NoteEvent& e, float relativeCents) noexcept;

    mod::AmpEnvelopeBank* bank_ = nullptr;
    int lane_ = 0;
    voice::TrackVoice voice_;
    voice::PlaybackLocks locks_;
    voice::PlaybackParams base_ {};
    float basePitch_ = 0.0f;
    std::array<Start, kMaxStarts> starts_; // written before read
    int numStarts_ = 0;
    // Sequenced chokes gate the playing print while its read head follows the transport.
    // The next real hit opens the gate at its exact frame, including a ratchet.
    std::uint64_t printMuteFrames_ = 0;
    FrozenNotes frozenNotes_;
    int printStart_ = -1, printLength_ = 0;
    bool stretchedPrint_ = false;
    float printTempo_ = 0;
    bool playingPrint_ = false;
    // The track stopped playing the print while its head still sounds: until that head ends or a note takes over
    // from it, the track's amp envelope (idle: it shaped no note) does not apply to it.
    bool printFading_ = false;
    int rising_ = 0; // frames of the raw loop's fade-in still to play (Start::rise)
    void mutePrint(int frame, bool mute) noexcept;
    void leavePrint() noexcept;
    void fadeIn(float* l, float* r, int from, int to) noexcept;
    std::span<const std::int8_t> scalePads_ {};
    std::uint16_t scalePadHits_ = 0;
    const voice::SliceMap* sliceMap_ = nullptr;
    int heldSlice_ = -1, liveSlice_ = -1, noteSlice_ = -1; // Hold lock, last pad slice (REPEAT hits), sounding
    alignas(16) float gain_[kBlockFrames] {};
    alignas(16) float tailL_[kBlockFrames] {};
    alignas(16) float tailR_[kBlockFrames] {};
};
} // namespace engine::sources
