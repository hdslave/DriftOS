// XFADER (freesp16): a DJ-style crossfader between two groups of tracks of the pattern that plays — both groups play
// all the time and the fader sets how much of each is heard (xfadeGains: no dip — both at full level in the middle,
// each side fading out over its half with a quarter cosine). Each track is in group A or B per pattern (model::Pattern::xfadeB, installed with the scene image:
// setGroups); a pattern switch moves the tracks with it. Each group has its own high-pass (HP A / HP B, 0 = off), a
// 12 dB/oct Butterworth per track. AUTO moves the fader by itself to the other side over 1, 2, 4 or 8 lengths of the
// pattern that plays, counted on the transport's position (stopped: in time at the tempo); a fader move stops it.
//
// The mixer calls process(track, l, r) on every sounding track after its insert FX, before its fader, pan and send
// (mix::Hooks::xfader), so the sends follow the crossfader too. The position arrives as XfField::Pos, from the touch
// strip as onStrip while Strip is on (instead of the ribbon), or from AUTO. Gains ramp over the block.
//
// Engaged: until the user takes the XFADER in hand (Engage: the screen opened, the fader moved, AUTO started, the
// touch strip used as the fader) it passes every track untouched — a project plays as it always did, and an offline
// render (its own engine) is never crossfaded. Engaged, the fader starts at A.
//
// Real-time: everything here runs on the audio thread except prepare(); nothing allocates.
#pragma once

#include "base/Compiler.h"
#include "engine/Block.h"
#include "engine/BlockContext.h"
#include "engine/mix/XfaderKernels.h"

#include <array>
#include <cstdint>

namespace engine::mix
{
inline constexpr std::uint16_t kXfadeDefaultB = 0xFF00;  // a pattern never set: tracks 9–16 in B
inline constexpr int kXfadeAutoLengths[] = {1, 2, 4, 8}; // AUTO LENGTH: pattern lengths
inline constexpr float kXfadeHpMinHz = 20.0f, kXfadeHpMaxHz = 4000.0f;
// The HP knob 0–100: 0 = off, 1–100 = kXfadeHpMinHz … kXfadeHpMaxHz exponentially.
float xfadeHpHz(float knob) noexcept;
// The two groups' gains at a fader position 0 (A) … 1 (B): A at 1 up to the middle, then cos down to 0 at B; B the
// mirror. Both 0 dB in the centre (an equal-power curve's −3 dB dip was too audible).
void xfadeGains(float pos, float& a, float& b) noexcept;
// The RES knob 0–100: the high-pass's Q, 1/√2 (no peak, Butterworth) … kXfadeMaxQ exponentially.
inline constexpr float kXfadeMaxQ = 5.0f;
float xfadeResQ(float knob) noexcept;

// ControlId::Xfade's `a`.
enum class XfField : std::uint8_t
{
    Pos,     // 0–1: A … B (stops AUTO)
    HpA,     // knob 0–100 (xfadeHpHz)
    HpB,     // knob 0–100
    AutoLen, // 0–3: kXfadeAutoLengths
    Auto,    // 1 = start towards the far side, 0 = stop
    Strip,   // 0 / 1: the touch strip moves the fader
    Engage,  // 1: the crossfader acts from now on (until the engine restarts)
    Enable,  // 0 / 1: XFADER ON / OFF (a preference): OFF passes every track untouched, AUTO and the strip stop
    ResA,    // knob 0–100: group A's high-pass resonance (xfadeResQ)
    ResB,    // knob 0–100
    Count
};

class Xfader
{
public:
    void prepare(double sampleRate) noexcept;
    void setGroups(int scene, int pattern, std::uint16_t groupB) noexcept; // message thread via the scene install
    void onField(XfField field, float value) noexcept;
    void onStrip(int position, bool contact) noexcept;
    bool stripEnabled() const noexcept { return strip_ && enabled_; }
    bool engaged() const noexcept { return engaged_; }
    bool enabled() const noexcept { return enabled_; }
    bool active() const noexcept { return engaged_ && enabled_; } // the crossfader shapes the tracks

    // A disengaged track may still have its last gain ramp back to unity.
    bool bypassed(std::size_t track) const noexcept
    {
        return ! active() && tracks_[track & (kTracks - 1)].gain == 1.0f;
    }

    // Block start: the scene / pattern that play, the transport, and the pattern's length in quarters (AUTO).
    void beginBlock(int scene, int pattern, const BlockContext& ctx, double patternQuarters) noexcept;
    // One track's 64 frames, in place (after its insert FX).
    void process(int track, float* l, float* r) noexcept;
    // Two tracks at once: what process() gives each of them, with their high-passes run together when both have
    // one (xfk::highPassPair). The two tracks must be on the calling thread.
    void processPair(int trackA, float* la, float* ra, int trackB, float* lb, float* rb) noexcept;
    // A group's high-pass can run this block: taking the tracks in pairs is worth it.
    bool filters() const noexcept { return active() && (hpHz_[0] > 0.0f || hpHz_[1] > 0.0f); }
    // This track's group has its high-pass on this block.
    bool filters(int track) const noexcept
    {
        return active() && hpHz_[(groupB_ >> (track & (kTracks - 1))) & 1u] > 0.0f;
    }

    float position() const noexcept { return pos_; }
    bool autoRunning() const noexcept { return auto_; }
    float autoProgress() const noexcept { return autoProgress_; } // 0–1 of the current AUTO
    std::uint16_t groupB() const noexcept { return groupB_; }     // this block's group B
    // The track's crossfade gain now (1 until engaged, and while OFF).
    float gain(int track) const noexcept
    {
        if (! active())
            return 1.0f;
        return ((groupB_ >> (track & (kTracks - 1))) & 1u) != 0 ? gainB_ : gainA_;
    }

private:
    using Biquad = xfk::Biquad;
    using State = xfk::State;
    static Biquad highPass(float hz, float res, double sampleRate) noexcept;
    struct Pass // how a track goes through this block: untouched, or its high-pass (when one runs) and its gain
    {
        bool touched = false;
        const Biquad* hp = nullptr;
    };
    Pass begin(std::size_t t) noexcept;
    void finish(std::size_t t, float* l, float* r) noexcept;
    void updateHp(int group) noexcept;
    void setPos(float p) noexcept;
    void advanceAuto(const BlockContext& ctx, double patternQuarters) noexcept;

    double sampleRate_ = 48000.0; // lint-ok: until prepare
    std::array<std::array<std::uint16_t, base::kPatterns>, base::kScenes> groups_{};
    std::uint16_t groupB_ = kXfadeDefaultB;
    float pos_ = 0.0f, gainA_ = 1.0f, gainB_ = 0.0f;
    float hpKnob_[2]{}, hpHz_[2]{}, resQ_[2]{0.70710678f, 0.70710678f};
    Biquad hp_[2]{};
    // Per-track state written during the fork-join parallel pass, isolated to its own cache line.
    struct alignas(kCacheLine) TrackState
    {
        State state {};
        float gain = 1.0f;      // track's gain at the end of the last block (the ramps' start)
        bool filtering = false;
        bool processed = false; // process() ran for it since the last beginBlock (else: no ramp)
    };
    std::array<TrackState, kTracks> tracks_ {};
    bool strip_ = false, stripTouch_ = false, engaged_ = false, enabled_ = true;
    // AUTO
    bool auto_ = false;
    int autoLen_ = 1; // index into kXfadeAutoLengths
    float autoFrom_ = 0.0f, autoTo_ = 1.0f, autoProgress_ = 0.0f;
};
} // namespace engine::mix
