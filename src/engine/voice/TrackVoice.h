// The sample player of one Sample track (PLY-001…046; audio-engine.md "Polyphony": one voice per track + a
// release-tail voice for click-free retrigger). Real-time: everything but prepare() is
// noexcept, allocation-free and lock-free; state is fixed-size members.
//
// Per block (the caller is the track's sample source):
//   1  setSample(slot content)            the track's SampleBuffer (its swap slot); a change fades out the
//                                         sounding note (2 ms) and plays later triggers from the new buffer
//   2  update(params) / setModCents(…)    knob changes and modulation for the sounding note (pitch: once per block)
//   3  start(…) / stop(…) per event       queued at their frame (0–63), applied in frame order by render()
//   4  render(dst, tail)                  dst = 64 frames of the main voice, pre-envelope (overwritten);
//                                         tail += the faded release tails, post-envelope (their gain is frozen)
//   5  position() / playPosition()        PLY-045, for PlayheadFeed
//
// Retrigger (PLY-042): the sounding voice moves to the tail with gain `tailGain` (the envelope's gain of the old note
// at the trigger frame) and fades out linearly over 2 ms; the new note starts sample-accurately at its frame. A tail
// still fading when the next retrigger comes is cut with a 64-frame fade. stop() fades the main voice in place (the
// envelope keeps applying), so a choke or a hard stop is click-free too. Bypass (PLY-044) silences the track (2 ms
// fade-out) and starts no new notes; the parameters are kept.
//
// Pitch (PLY-020/022): cents = note pitch (params, with locks) + start()'s modCents (pad scale / MIDI note, a slice's
// own PITCH) + the setModCents sources; rate = 2^(cents/1200) · bufferRate/engineRate, recalculated when the pitch
// changes.
//
// TIME STRETCH (PLY-030…034; engine/voice/stretch/VoiceStretch.h), fixed per note: OFF as
// above; RESAMPLE plays at projectBpm / sampleBpm (PITCH ignored, PLY-032); MASTER TEMPO reads the head at unity into
// the voice's lane of the engine's StretcherBank (timeRatio = sampleBpm / projectBpm, pitch ±12 st). Without a lane
// (no bank, backend "none") or while the governor holds new MASTER TEMPO notes, MASTER TEMPO plays as RESAMPLE; a
// start beyond the block's priming budget waits for the next block. A stretched note's retrigger fade is rendered
// ahead into the stretch tail (the stretcher cannot be shared with a tail head). GRAIN (engine/voice/ResynthStage.h)
// moves the main head at the note's rate (as OFF) without reading it and renders a grain cloud of the region; WAVE
// leaves the head where the note began (LOOP, REVERSE and the region's end do not apply: the envelope or a stop ends
// the note) and plays the track's wavetable (setWaveTable) at the note's rate. Their retrigger fade is rendered ahead
// into the stage's tail the same way.
#pragma once

#include "dsp/stretch/ScratchScrubber.h"
#include "engine/Block.h"
#include "engine/mod/ModValue.h"
#include "engine/voice/ResynthStage.h"
#include "engine/voice/VoiceHead.h"
#include "engine/voice/stretch/VoiceStretch.h"

#include <array>
#include <cstdint>
#include <memory>

namespace engine::voice
{
enum class ModSource : std::uint8_t // PLY-022 contributions, added in cents
{
    Note,      // pad scale / MIDI note offset + the slice's own PITCH (start()'s modCents)
    Transpose, // sequencer transpose
    Strip,     // touch strip in PITCH mode
    Lfo,       // LFO → pitch
    Count
};

class TrackVoice
{
public:
    static constexpr int kMaxEventsPerBlock = 8; // further events of one block replace the last one
    static constexpr float kFadeMs = 2.0f;       // PLY-042
    static constexpr float kMaxTotalCents = 4800.0f; // note pitch ±2400 + modulation, bounded so the step stays sane

    TrackVoice() = default;
    ~TrackVoice();
    TrackVoice(const TrackVoice&) = delete;
    TrackVoice& operator= (const TrackVoice&) = delete;

    // Message thread (device stopped): sets the engine rate and silences the voice. Allocates nothing.
    void prepare(double sampleRate, int maxBlock);

    // ---- audio thread, block start ----
    void setSample(const SampleBuffer*, bool keepVoice = false) noexcept; // the sounding head owns its own buffer
    // Track exchange (SampleInstrument::exchange): the two voices swap everything they play and hold, references
    // included (nothing is retained or released); each keeps its stretcher lane (StretcherBank::exchangeLanes).
    void exchange(TrackVoice& o) noexcept;
    // FULL trigger at `frame` (0–63): the sounding voice moves to the tail with gain `tailGain` and fades out over
    // 2 ms; the main voice restarts at region.start (or the region end when reversed), at `level` (a slice's LEVEL).
    // Returns the parameters the note will start with, which may still be changed until the next event or render.
    PlaybackParams& start(const PlaybackParams&, float modCents, int frame, float tailGain, std::int32_t noteId = 0,
                          float level = 1.0f) noexcept;
    // Block start: a live edit of the slice the main note plays. Its level gets there over one block, its direction
    // turns where it reads. (The pitch: setModCents.)
    void setLevel(float level) noexcept { glideHead(main_, level); }
    void turnAround() noexcept;
    void stop(int frame, float fadeMs = kFadeMs) noexcept; // choke, hard stop, mode change
    bool hasChord(std::int32_t noteId) const noexcept
    {
        return harmony_.count && (! noteId || harmony_.owner == noteId);
    }
    void releaseChord(std::int32_t noteId, int frame) noexcept;
    // Block start, before new triggers: fades the main voice (loopsOnly: only a looping one) and drops a deferred
    // start (loopsOnly: only a looping one). True when it faded or dropped a note.
    bool stopPlayback(bool loopsOnly) noexcept;
    void setModCents(int source, float cents) noexcept;   // ModSource index
    void setPitchModulation(const mod::ModValue& modulation) noexcept
    {
        pitchModulation_ = modulation;
        checkPitch_ = true;
    }
    // The mod matrix's value for GRAIN knob `knob` (0–5: JITTER … SPREAD), applied where the note reads it.
    void setGrainModulation(int knob, const mod::ModValue& modulation) noexcept
    {
        resynth_.setModulation(knob, modulation);
    }
    // … for WAVE knob `knob` (0–5: POSITION … TONE; FRAME SIZE is never modulated).
    void setWaveModulation(int knob, const mod::ModValue& modulation) noexcept
    {
        resynth_.setWaveModulation(knob, modulation);
    }
    // The track's WAVE table in the current scene (null = none yet; the engine's, never freed while set here).
    void setWaveTable(const wave::WaveTable* table) noexcept { resynth_.setTable(table); }
    const mod::ModValue& pitchModulation() const noexcept { return pitchModulation_; } // the UI's heard PITCH
    float modCents(int source) const noexcept;
    float pitchForNote(float base, float transposition, bool printed) const noexcept;
    double resampleRate() noexcept { return stretch_.plan(StretchMode::Resample, 0.0f, sample_).rate; }
    // The track's current parameters for the sounding note: pitch, region and loop apply at once (position kept),
    // a live direction change keeps the read position except on the Master Tempo path. Bypass fades the note out.
    void update(const PlaybackParams&, bool changeDirection = false) noexcept;
    void setQuality(InterpolatorKind) noexcept; // hermite4 (default), sinc16 (render mode) or linear (2000 MODE);
                                                // from the next note
    void setStockPlayback(bool on) noexcept { stockPlayback_ = on; }
    bool stockProfile() const noexcept { return stockPlayback_ && quality_ != InterpolatorKind::Linear; }
    InterpolatorKind quality() const noexcept { return quality_; }
    // The engine's stretcher bank and this voice's lane (message thread, before the device starts),
    // and every block the transport tempo and the sample's BPM (0 = estimate from the loop or the full buffer).
    void attachStretch(stretch::StretcherBank* bank, int lane) noexcept { stretch_.attach(bank, lane); }
    void setTempo(double projectBpm, float sampleBpm, std::int64_t loopFrames = 0) noexcept
    {
        if (playMode_ == StretchMode::Resample && ! stretch_.sameTempo(projectBpm, sampleBpm))
            checkRate_ = true;
        stretch_.setTempo(projectBpm, sampleBpm, loopFrames);
    }
    // The MASTER TEMPO starts this block's queue (and a start deferred from the last block) will ask to prime, and
    // the engine's grant for them (block start, before the render; see StretcherBank::grantPrimes).
    int masterTempoStarts(bool upcomingStart = false) const noexcept;
    void grantPrimes(int n) noexcept { stretch_.setGrants(n); }
    bool hasSampleForStarts() const noexcept { return ! bypass_ && sample_ != nullptr; } // a start can sound

    // Writes 64 frames of the main voice (pre-envelope) to dst, adds the faded tails into tail.
    void render(float* dstL, float* dstR, float* tailL, float* tailR, LayerRead* layer = nullptr) noexcept;
    bool scratchEngaged() const noexcept { return scratchInput_.active; }
    void setScratch(bool active, float pos01, bool contact, bool hold, bool direct) noexcept;

    // ---- state ----
    bool active() const noexcept { return main_.active || tailsActive(); }
    bool tailsActive() const noexcept
    {
        return tail_.head.active || cut_.head.active || stretch_.tailActive() || resynth_.tailActive();
    }
    bool hasPendingEvents() const noexcept { return numEvents_ != 0 || deferred_; }
    // A pending transport/scratch handoff can need priming even without a new note.
    bool mayNeedPrime() const noexcept { return resumeStretch_ || hasPendingEvents() || rejoinStretch(); }
    // A hint for the layer cache. The reader still checks the exact cursor, step and format after events.
    bool mayShareRead(const TrackVoice& other) const noexcept
    {
        return sample_ == other.sample_ &&
               (! main_.active || ! other.main_.active || main_.step == other.main_.step);
    }
    bool mainActive() const noexcept { return main_.active; }
    bool deferred() const noexcept { return deferred_; } // a MASTER TEMPO start waits for this block's render
    bool stretching() const noexcept { return stretch_.active(); }            // the main note runs a stretcher
    StretchMode playMode() const noexcept { return playMode_; }               // the main note's effective mode
    bool ended() const noexcept { return ended_; } // the non-looping region of the last note finished
    std::int64_t position() const noexcept;        // main voice frame, −1 when idle (PLY-045)
    float playPosition() const noexcept;           // position / sample frames (0–1), −1 when idle (PlayheadFeed)
    const SampleBuffer* sample() const noexcept { return sample_; }
    const ResynthStage& resynth() const noexcept { return resynth_; } // the GRAIN / WAVE note (waveform marks)
    int fadeFrames() const noexcept { return fadeFrames_; } // 2 ms at the engine rate

private:
    struct Event
    {
        enum Kind : std::uint8_t { Start, Stop, ReleaseChord } kind;
        std::uint8_t frame;
        int fadeFrames;
        float tailGain, modCents;
        PlaybackParams params;
        int late; // output frames a deferred start waited past its frame (a printed phrase catches up by them)
        std::int32_t noteId = 0;
        float level = 1.0f;
    };

    Event& place(std::uint8_t frame) noexcept; // the queue's slot for an event at `frame`, after those before it
    void queue(const Event& e) noexcept { place(e.frame) = e; }
    void apply(const Event& e) noexcept;
    void handOffToTail(float gainScale) noexcept;
    void renderRange(float* const dst[2], float* const tail[2], int from, int to, LayerRead* layer) noexcept;
    Fixed stepFor(float noteCents) noexcept;
    Fixed stepForRate(double rate) const noexcept; // rate × bufferRate / engineRate
    bool usesStockPlayback(StretchMode mode) const noexcept;
    bool usesStockTempo(StretchMode mode) const noexcept;
    void setHeadStep(Fixed step) noexcept;
    void updateScratch() noexcept;
    bool rejoinStretch() const noexcept
    {
        return playMode_ == StretchMode::Resample && note_.stretch == StretchMode::MasterTempo &&
               main_.active && main_.loop && ! main_.fading() && ! scratchInput_.active && ! note_.printed &&
               ! hasPendingEvents() && stretch_.backendReturned();
    }
    void updateRate() noexcept;                    // block start: the main note's step / stretcher ratios
    float matrixPitchOffset(float base, bool printed) const noexcept;
    float totalCents() const noexcept;

    double engineRate_ = 44100.0;
    struct Step // what stepFor last worked out, at engineRate_
    {
        float cents = 0.0f;
        double bufferRate = -1.0; // 0: no buffer, or none given; −1: nothing worked out yet
        Fixed step = 0;
    } lastStep_;
    int fadeFrames_ = 88;
    InterpolatorKind quality_ = InterpolatorKind::Hermite4;
    bool stockPlayback_ = false;
    const SampleBuffer* sample_ = nullptr; // the track's buffer (one reference)

    struct ScratchFade
    {
        std::array<float, 2> from {};
        int remaining = 0;
        void start(const std::array<float, 2>& sample) noexcept;
        void apply(float* const out[2], int frames) noexcept;
    };
    struct Tail
    {
        Head head;
        dsp::stretch::ScratchScrubber scrubber;
        ScratchFade scratchFade;
    };
    // The continuing head checks these fields every block, even with no events or tails.
    struct ScratchInput
    {
        float position = 0;
        bool active = false, contact = false, hold = false, direct = false;
    } scratchInput_;
    std::array<float, 2> lastMainSample_ {};
    ScratchFade scratchFade_;
    int numEvents_ = 0;
    bool resumeStretch_ = false;
    bool stockTempo_ = false;                 // the MASTER TEMPO backend latched for this note
    StretchMode playMode_ = StretchMode::Off;  // the main note's effective mode
    bool checkPitch_ = true;                 // OFF: note, modulation or tuning rules changed
    bool checkRate_ = true;
    double appliedRate_ = 0.0;                 // RESAMPLE: the rate of main_.step
    bool deferred_ = false;                    // a MASTER TEMPO start waits for the next block's priming budget

    std::unique_ptr<ReplayWindow> window_;
    Head main_;
    // Pitched samples use the same region, amp envelope, track processing and
    // choke as the main head. No extra stretch engines or sample copies.
    struct Harmony
    {
        std::array<Head, base::kMidiNotesPerStep - 1> heads{};
        std::array<int, base::kMidiNotesPerStep> wait{};
        decltype(PlaybackParams::Chord::intervals) intervals{};
        std::size_t count = 0;
        float gain = 1.0f;
        std::int32_t owner = 0;
    } harmony_;
    void endHarmony() noexcept;
    void cancelChordAttacks() noexcept;
    void renderHarmony(float* const out[2], int frames, float* const scratch[2]) noexcept;
    Tail tail_, cut_;
    StockPlayback stockCarry_ {};
    PlaybackParams note_ {};  // the sounding note's parameters (with its locks)
    std::array<float, static_cast<int>(ModSource::Count)> mod_ {};
    mod::ModValue pitchModulation_ {};
    float appliedCents_ = 0.0f;
    bool bypass_ = false, ended_ = false;

    std::array<Event, kMaxEventsPerBlock> events_ {};

    stretch::VoiceStretch stretch_;
    ResynthStage resynth_;                     // GRAIN, WAVE
    dsp::stretch::ScratchScrubber scrubber_;
    Event deferredEvent_ {};

    // A lookup accelerator, independent of the head state exchanged between tracks.
    [[no_unique_address]] kernels::HermiteCycle cycle_;
    alignas(16) float scratchA_[2][kBlockFrames] {};
    alignas(16) float scratchB_[2][kBlockFrames] {};
};
} // namespace engine::voice
