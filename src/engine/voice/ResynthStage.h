// The TIME STRETCH modes that resynthesise the sample instead of reading it start to end — GRAIN (grain/GrainCloud.h)
// — as one stage of a TrackVoice (behind its hooks, like stretch/VoiceStretch.h). TrackVoice owns one and calls it for
// its main note when that note's mode is GRAIN:
//
//   begin(mode, head)          note start: the head has begun at the region start with the note's rate (PITCH and
//                              its modulation, as TIME STRETCH OFF); a fresh cloud
//   render(head, note, out, n) n ≤ 64 output frames: the head only moves (skipHead: LOOP, REVERSE and the region's end
//                              as any note, no sample read) and the cloud renders at its rate; true once a non-looping
//                              note reached the region's edge (it fades out over its last 256 frames before)
//   handOff(head, …, gain, f)  retrigger: the old note's next f output frames are rendered now, faded linearly from
//                              `gain` to 0, into the stage's tail (summed with a tail still sounding)
//   addTail(tail, n)           adds and advances that tail
//   setModulation(knob, mod)   the mod matrix's value for a GRAIN knob (LFO, envelope, aftertouch, strip)
//
// The knobs a note plays with: the track's values, the step's locks on top (PlaybackLocks: PlaybackParams::grain),
// then the modulation (ModValue on the knob's whole range), rounded to whole knob values. Unused (no GRAIN note), the
// stage costs one branch per block. Real-time: everything is noexcept and allocation-free; plain values only.
#pragma once

#include "engine/mod/ModValue.h"
#include "engine/voice/VoiceHead.h"
#include "engine/voice/grain/GrainCloud.h"

#include <array>
#include <cstdint>

namespace engine::voice
{
// One track's GRAIN marks for the waveform (engine UI feed): positions as 0–1 of the sample.
struct ResynthMarks
{
    static constexpr int kGrains = grain::kGrains;
    float head = -1.0f;              // the cloud's position; < 0 = no GRAIN note sounds
    std::uint8_t count = 0;          // live grains
    std::array<float, kGrains> pos {}, level {}; // their read positions and windows (0–1)
};

class ResynthStage
{
public:
    static constexpr int kMaxTail = 256; // ≥ 2 ms at 96 kHz (PLY-042)

    void prepare(double engineRate) noexcept;
    void exchange(ResynthStage& o) noexcept; // track exchange: everything (plain values)

    void begin(StretchMode mode, const Head& head) noexcept;
    bool active() const noexcept { return mode_ != StretchMode::Off; } // the main note is GRAIN
    StretchMode mode() const noexcept { return mode_; }
    void end() noexcept { mode_ = StretchMode::Off; }

    bool render(Head& head, const PlaybackParams& note, float* const out[2], int n) noexcept;
    void handOff(Head& head, const PlaybackParams& note, float gain, int fadeFrames) noexcept;
    void addTail(float* const tail[2], int n) noexcept;
    bool tailActive() const noexcept { return tailPos_ < tailLen_; }

    void setModulation(int knob, const mod::ModValue& v) noexcept;
    grain::Knobs grainKnobs(const PlaybackParams& note) const noexcept; // locks and modulation applied

    // The waveform's marks of the sounding GRAIN note (engine UI feed): the cloud's position (frames, −1 = none) and
    // its live grains (frames, window 0 … 1); returns the grain count.
    double markHead() const noexcept { return mode_ == StretchMode::Grain ? cloud_.head() : -1.0; }
    int markGrains(float* pos, float* alpha, int max) const noexcept;
    // Both, as 0–1 of a sample of `frames` frames (the UI feed's form).
    void marks(ResynthMarks& out, std::int64_t frames) const noexcept;

private:
    StretchMode mode_ = StretchMode::Off;
    float rate_ = 44100.0f;
    std::uint32_t notes_ = 0; // seeds each note's random stream
    std::array<mod::ModValue, kGrainKnobs> mod_ {};
    bool modulated_ = false;
    grain::GrainCloud cloud_;

    alignas(16) float tail_[2][kMaxTail] {};
    int tailLen_ = 0, tailPos_ = 0;
};
} // namespace engine::voice
