// The stretch stage of one TrackVoice (behind the TrackVoice hooks). TrackVoice owns one and
// calls it for its main note when TIME STRETCH is RESAMPLE or MASTER TEMPO:
//
//   attach(bank, lane)        message thread: the engine's StretcherBank and this voice's lane (no bank = no
//                             stretcher: MASTER TEMPO plays as RESAMPLE)
//   setTempo(project, sample, loopFrames) audio thread, every block: the transport BPM and the sample's BPM
//                             (0 = estimate from the played loop or the full buffer at the project tempo)
//   plan(mode, cents, buffer) the StretchPlan of the note (StretchMode.h)
//   begin(plan) / active()    MASTER TEMPO note start: resets the lane and sets its ratios (Start below)
//   render(head, out, n)      n ≤ 64 output frames: pulls framesNeeded(n) frames from the head (64-frame chunks into
//                             the bank's shared scratch) through the stretcher; true once a non-looping region has
//                             played out completely. Only the feed cursor advances into the lookahead.
//   handOff(head, gain, fade) retrigger of a stretched note: the next `fade` output frames of the old note are
//                             rendered now, faded linearly from `gain` to 0, into the stretch tail (the stretcher is
//                             reset by the next note); a tail still sounding is kept and summed (no cut)
//   addTail(tail, n)          adds and advances the stretch tail
// Real-time: everything but attach() is noexcept and allocation-free.
#pragma once

#include "base/NearMath.h"
#include "engine/voice/VoiceHead.h"
#include "engine/voice/stretch/StockTempo.h"
#include "engine/voice/stretch/StretchMode.h"

#include <cstdint>
#include <utility>

namespace dsp::stretch
{
class TimeStretcher;
}

namespace engine::voice::stretch
{
class StretcherBank;

class VoiceStretch
{
public:
    static constexpr int kMaxTail = 256; // ≥ 2 ms at 96 kHz (PLY-042)
    // A stretched note's first frames are faded in (≈ 0.7 ms at 44.1 kHz): the grains around output frame 0
    // read the input around it (at R ≠ 1 not exactly frame 0), so the first output frame is not the sample's first
    // frame and would click on a retrigger.
    static constexpr int kFadeIn = 32;

    void attach(StretcherBank* bank, int lane) noexcept
    {
        bank_ = bank;
        lane_ = lane;
    }
    void prepare() noexcept;
    // Track exchange (TrackVoice::exchange): everything but the bank lane each voice uses (the bank exchanges the
    // lanes' stretchers, StretcherBank::exchangeLanes).
    void exchange(VoiceStretch& o) noexcept
    {
        auto* bank = bank_;
        const int lane = lane_;
        auto* otherBank = o.bank_;
        const int otherLane = o.lane_;
        std::swap(*this, o); // plain values only (no owned resource)
        attach(bank, lane);
        o.attach(otherBank, otherLane);
    }
    void setTempo(double projectBpm, float sampleBpm, std::int64_t loopFrames) noexcept
    {
        projectBpm_ = projectBpm;
        sampleBpm_ = sampleBpm;
        loopFrames_ = loopFrames;
    }
    bool sameTempo(double projectBpm, float sampleBpm) const noexcept
    {
        return sampleBpm > 0.0f && sampleBpm == sampleBpm_ && projectBpm == projectBpm_;
    }
    double projectBpm() const noexcept { return projectBpm_; }
    double sampleBpm(const SampleBuffer* b, bool stock = false) noexcept; // known or estimated (0 without a buffer)
    StretchPlan plan(StretchMode mode, float cents, const SampleBuffer* b, bool stock = false) noexcept;

    enum class Start : std::uint8_t { Stretched, Resample, Deferred };
    // Resample: no lane ("none" backend, no bank) or the governor holds new MASTER TEMPO notes; Deferred: this
    // block's priming budget is spent (try again at the next block).
    Start begin(const StretchPlan& p, bool stock = false) noexcept;
    // Every block of a stretched note: the ratios (tempo, pitch), the governor's player count; a backend swap
    // since begin() resets the new lane (the note continues from the head's position).
    void blockStart(const StretchPlan& p) noexcept;
    bool active() const noexcept { return active_; }
    // A note using the NONE fallback may rejoin a newly installed time stretcher.
    bool backendReturned() const noexcept;
    // The engine's grant of primed MASTER TEMPO starts for this block (≥ 0), given before the render; −1 = none given
    // (single-threaded use: begin() asks the bank).
    void setGrants(int n) noexcept { grants_ = n; }
    void end() noexcept { active_ = false; }

    bool render(Head& h, float* const out[2], int n, float* const scratch[2]) noexcept;
    void handOff(Head& h, float gain, int fadeFrames, float* const scratch[2]) noexcept;
    void addTail(float* const tail[2], int n) noexcept;
    bool tailActive() const noexcept { return tailPos_ < tailLen_; }

private:
    dsp::stretch::TimeStretcher* stretcher() const noexcept;

    StretcherBank* bank_ = nullptr;
    int lane_ = 0;
    int grants_ = -1; // primed starts granted this block (−1 = take them from the bank, StretcherBank::tryPrime)
    double projectBpm_ = kDefaultBpm;
    bool active_ = false, feeding_ = false, twoBand_ = false, stock_ = false;
    float sampleBpm_ = 0.0f;
    int tailLen_ = 0, tailPos_ = 0;
    struct PlanKey // everything planFor() is given
    {
        StretchMode mode = StretchMode::Off;
        double projectBpm = 0.0, sampleBpm = 0.0;
        float cents = 0.0f;
        bool stock = false;
        friend bool operator== (const PlanKey&, const PlanKey&) = default;
    };
    base::Memo<PlanKey, StretchPlan> plan_;
    std::int64_t loopFrames_ = 0, estimatedFrames_ = 0;
    const SampleBuffer* estimatedFor_ = nullptr;
    double estimatedBpm_ = 0.0;
    bool estimatedStock_ = false;

    StockTempo stockTempo_;
    int fadeIn_ = kFadeIn; // frames of the fade-in played
    std::uint32_t generation_ = 0;
    double timeRatio_ = 1.0, pitch_ = 1.0;
    Fixed feedD_ = 0;          // direction-normalised lookahead position, valid once feeding_
    double remainder_ = 0.0;  // fractional input frame at the audible playhead

    alignas(16) float tail_[2][kMaxTail] {};
};
} // namespace engine::voice::stretch
