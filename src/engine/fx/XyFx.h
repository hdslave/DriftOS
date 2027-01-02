// XY FX: one live X/Y effect on the master before its fader, or on an individual output before headphone cue and trim.
//
// It sounds while it is played: a finger on the pad (Touch), the touch strip in XY mode (Strip on; position 0–127 = X
// and Y together along the diagonal, contact = touch), or for kNudgeSeconds after X or Y changed without a touch (a
// knob). Released, it fades out to the dry bus over RELEASE (0 = kFadeSeconds; the effect keeps running meanwhile, so a
// reverb or a delay rings out) — unless HOLD is on: then the last position keeps sounding until HOLD goes off (the
// touch strip's own HOLD key does the same for a lift of the strip, apart from this HOLD). Engaging is a kFadeSeconds
// crossfade from the dry bus; DRY / WET (Mix) scales the effect's share on top of the effect's own MIX knob. The
// effects' options (FILTER TYPE / SLOPE, DELAY SYNC) arrive as XyField::Option. Silent and settled, the effect is
// disabled (no processing, its tails dropped) and the hook only measures the bus.
// MARBLE carries a pad flick through the wet fade. GRAVITY adds a downward pull, ZERO sustains a straight
// throw without HOLD until caught or switched off. With HOLD on, changing the effect keeps a rolling marble
// in motion; without HOLD the change catches it and releases.
//
// XY FX's own effects (LOOPER here; NOISE SWEEP, SWEEP, BEAT REPEAT, GATE, TAPE STOP, ECHO OUT, SPIRAL and PING-PONG in
// XyOwn.h) run without a library processor; BEAT REPEAT and TAPE STOP read the LOOPER's ring.
//
// The safety limiter (LIMITER, on by default) watches the wet signal: a zero-latency stereo peak limiter
// (dsp/kernels/xy_limiter_kernels.h: instant attack, a 50 ms release, a fixed −0.3 dBFS ceiling, NEON on the unit),
// so a runaway effect — a resonant filter sweep, a self-oscillating feedback — cannot blow out the bus. Under the
// ceiling at unity gain it is bit-transparent; off, the wet signal passes untouched.
//
// A pair (FILTER / REVERB, FILTER / DELAY) runs two effects in series on two Master processors: knobs 0–5 are the
// first's, 6–11 the second's (kXyKnobs); by default X sweeps the filter and Y the second effect's MIX.
//
// Effects start from their Master-slot defaults, with full-wet MIX where marked and a slower PHASER on the master
// pad (see build()). X and Y override the knobs named by XParam / YParam (−1 = the effect's kx / ky, kXyAxisOff
// = the axis moves nothing). The fields arrive as ControlId::Xy
// (bridge, block start), the strip stream through onStrip (ControlId::RibbonStrip while Strip is on, instead of the
// ribbon).
//
// Real-time: process() and the setters allocate nothing; build() / prepare() run on the message thread.
#pragma once

#include "base/IntMath.h"
#include "base/Limits.h"
#include "base/XyGravity.h"
#include "base/XyTracks.h"
#include "engine/BlockContext.h"
#include "engine/fx/XyOwn.h"
#include "engine/mix/Mixer.h"
#include "fx/FxProcessor.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace fx
{
class EffectRegistry;
}

namespace engine::fxbank
{
// The XY FX effects, in the effect list's order: the knob X / Y move by default (0–5 the effect's, 6–11 a pair's
// second effect's); fullWet = the effect's own MIX knob (5) at 100 % (its Master default is a blend that would halve
// the play); second = a pair's second effect, after the first in series (its own Master defaults); looper = XY FX's
// own LOOPER (no effect library processor; knob 0 = LENGTH, 1 = DIRECTION, 2 = SPEED); own = another of XY FX's own
// effects (XyOwn.h: the transition effects, no library processor either).
struct XyFxEffect
{
    std::string_view id, label;
    std::int8_t kx, ky;
    bool fullWet, looper = false;
    std::string_view second {};
    XyOwn own = XyOwn::None;
};
inline constexpr int kXyKnobs = 2 * base::kKnobs; // a pair's two effects' knobs
inline constexpr int kXyAxisOff = -2;             // XParam / YParam: the axis moves nothing
// LOOPER's knobs (below): LENGTH, DIRECTION, SPEED.
inline constexpr int kLooperLength = 0, kLooperDirection = 1, kLooperSpeed = 2;
inline constexpr XyFxEffect kXyFxEffects[] = {
    {"filter", "FILTER", 0, 2, true},
    {"delayBus", "DELAY", 0, 1, false},
    {"reverb", "REVERB", 2, 3, false},
    {"flanger", "FLANGER", 3, 4, true},
    {"phaser", "PHASER", 3, 4, true},
    {"lofi", "LO-FI", 1, 2, true},
    {"distortion", "DISTORTION", 0, 2, true},
    {"chorus", "CHORUS", 0, 1, true},
    {"vpitch", "VINTAGE PITCH", 0, 3, true},
    {"looper", "LOOPER", kLooperLength, kLooperDirection, false, true},
    {"filter", "FILTER / REVERB", 0, 11, true, false, "reverb"},
    {"filter", "FILTER / DELAY", 0, 6, true, false, "delayBus"}, // Y: the delay's TIME
    // XY FX's own transition effects (XyOwn.h), after the pairs.
    {"noiseSweep", "NOISE SWEEP", 0, 1, false, false, {}, XyOwn::NoiseSweep},
    {"synth", "SYNTH SWEEP", 0, 1, false, false, {}, XyOwn::Synth},
    {"repeat", "BEAT REPEAT", 0, 1, false, false, {}, XyOwn::Repeat},
    {"gate", "GATE", 0, 1, false, false, {}, XyOwn::Gate},
    {"tapeStop", "TAPE STOP", 0, 1, false, false, {}, XyOwn::TapeStop},
    {"echoOut", "ECHO OUT", 0, 1, false, false, {}, XyOwn::EchoOut},
    {"spiral", "SPIRAL", 0, 1, false, false, {}, XyOwn::Spiral},
    {"pingPong", "PING-PONG", 0, 1, false, false, {}, XyOwn::PingPong},
    {"freqshift", "FREQ SHIFTER", 0, 1, true},
    {"resonator", "RESONATOR", 0, 2, true},
};
inline constexpr int kXyFxCount = static_cast<int>(std::size(kXyFxEffects));
// An effect's place in the list by its label (−1 = none).
inline constexpr int xyIndexOf(std::string_view label) noexcept
{
    for (int i = 0; i < kXyFxCount; ++i)
        if (kXyFxEffects[i].label == label)
            return i;
    return -1;
}
inline constexpr float kXyReleaseMaxMs = 4000.0f; // RELEASE: 0 (the 10 ms fade) … 4 s

// LOOPER (KP3+ style): a touch loops the master from the nearest beat (the transport's grid; stopped: the touch) and
// repeats it while played. Its knobs: 0 = LENGTH, eight steps (1/32 … 4 bars, in beats below); 1 = DIRECTION, the
// lower half forward, the upper half backwards (looperReverse); 2 = SPEED −2× … 1× (the centre ±3 %: exactly 1×) …
// 2×, the pitch following as on tape. X = LENGTH and Y = DIRECTION by default (a clean repeat either way); SPEED only
// when an axis is set to it (X / Y PARAM), else 1×. REVERSE (the screen's button, XyField::Reverse) plays backwards
// too. A turn plays backwards at the same speed from where the head is, so the loop turns around without a jump.
// The ring holds kLooperSeconds: a loop longer than that at a slow tempo is halved until it fits.
inline constexpr float kLooperDefaultLength = 0.4f; // 1/4 when no axis sets LENGTH
inline constexpr double kLooperBeats[] = {0.125, 0.25, 0.5, 1, 2, 4, 8, 16};
inline constexpr std::string_view kLooperLabels[] = {"1/32", "1/16", "1/8", "1/4", "1/2", "1 BAR", "2 BARS", "4 BARS"};
inline constexpr int kLooperSteps = static_cast<int>(std::size(kLooperBeats));
inline constexpr double kLooperSeconds = 10.0;
inline constexpr int looperStep(float x) noexcept
{
    const int i = static_cast<int>(x * static_cast<float>(kLooperSteps));
    return i < 0 ? 0 : (i >= kLooperSteps ? kLooperSteps - 1 : i);
}
inline constexpr bool looperReverse(float v) noexcept
{
    return v >= 0.5f;
}
inline constexpr float looperSpeed(float y) noexcept
{
    if (y > 0.47f && y < 0.53f)
        return 1.0f;
    return y < 0.5f ? -2.0f + 3.0f * (y / 0.47f > 1.0f ? 1.0f : y / 0.47f)
                    : 1.0f + ((y - 0.53f) / 0.47f > 1.0f ? 1.0f : (y - 0.53f) / 0.47f);
}

// ControlId::Xy's `a`.
enum class XyField : std::uint8_t
{
    Effect, // index into kXyFxEffects
    X,      // 0–1
    Y,      // 0–1
    Touch,  // 0 / 1: a finger on the pad
    Hold,   // 0 / 1
    Mix,    // 0–100 %
    XParam, // −1 = the effect's kx, kXyAxisOff = nothing, else the knob 0–11 (6–11: a pair's second effect)
    YParam, // −1 = the effect's ky, kXyAxisOff = nothing, else the knob 0–11
    Strip,   // 0 / 1: the touch strip plays XY FX
    Release, // ms, 0 … kXyReleaseMaxMs: how long the effect rings out after the release (global)
    Option,  // b = effect × 16 + which (0–7: the first effect's descriptor option, 8–15: a pair's second's), value
    Reverse, // 0 / 1: LOOPER plays backwards
    Output,  // OutputAssign index: 0 MASTER, 1–4 stereo pairs, 5–12 single jacks
    Limiter, // 0 / 1: the safety limiter on the wet signal (on by default)
    Tracks,  // base::xy selection, shared by all effects
    Marble,  // 0 / 1: allow pad throws
    Gravity, // base::xy::Gravity: OFF / ON / ZERO
    Throw,   // after a pad lift, signed pad spans per second (b = 0 for X, 1 for Y)
    Count
};

class XyFx final : public mix::BusInsert
{
public:
    static constexpr double kFadeSeconds = 0.010, kNudgeSeconds = 0.6;
    static constexpr int kOptions = 16; // 0–7 the effect's own, 8–15 a pair's second effect's

    enum class Pad { Master, Deck };
    // Message thread: the effects' Master processors and the defaults for this pad.
    void build(const ::fx::EffectRegistry& registry, Pad pad = Pad::Master);
    bool prepare(double sampleRate, int maxBlock);

    // Audio thread, block start.
    void onField(XyField field, float value, int b = 0) noexcept;
    void onStrip(int position, bool contact) noexcept; // the strip stream while it plays XY FX (STRIP, USER2 XY FX)
    void setStripHold(bool on) noexcept;               // the strip's HOLD key: a lift plays on until it goes off
    void releaseStrip() noexcept;                      // the strip plays something else now: its HOLD keeps nothing
    void stop() noexcept; // hard STOP: fade to dry and release the current gesture (GATE PLAY's: only when not held)
    // Held on: a finger on the pad or on the strip, or a HOLD's latch (not a release ringing out, nor a knob's moment).
    bool held() const noexcept { return touch_ || stripTouch_ || latched(); }
    void routeOutput(std::uint16_t available, std::uint16_t groupB) noexcept; // before the strips are summed
    int routedTracks() const noexcept { return routedTracks_; } // resolved mask or base::xy::kOutput
    int output() const noexcept { return output_; }
    int routedOutput() const noexcept { return routedOutput_; } // −1: the selected output is unavailable
    void skipOutputBlock() noexcept { frame_ += kBlockFrames; }
    bool stripEnabled() const noexcept { return strip_; }
    void setContext(const ::fx::ProcessContext* ctx) noexcept { ctx_ = ctx; }
    void setBlock(const BlockContext* block) noexcept { block_ = block; } // the transport's grid (LOOPER)
    void setReverse(bool on) noexcept { reverse_ = on; } // LOOPER: REVERSE
    bool reversed() const noexcept { return reverse_; }
    double loopHead() const noexcept { return head_; } // LOOPER: frames into the loop (tests)

    // mix::BusInsert: one 64-frame block of the selected bus, in place.
    void process(float* l, float* r) noexcept override;

    // The selected bus before / after XY FX (linear peaks, both channels' max).
    float inPeak() const noexcept { return inPeak_; }
    float outPeak() const noexcept { return outPeak_; }

    // Inspection (tests).
    bool engaged() const noexcept;
    bool rolling() const noexcept { return rolling_; }
    std::uint32_t marbleSteps() const noexcept { return marbleSteps_; }
    float wetGain() const noexcept { return gain_; }
    bool running() const noexcept { return running_; }
    int effect() const noexcept { return effect_; }
    int knobX() const noexcept;
    int knobY() const noexcept;
    float x() const noexcept { return x_; }
    float y() const noexcept { return y_; }
    float knobDefault(int effect, int k) const noexcept { return defaults_[static_cast<std::size_t>(effect)].knobs[k]; }
    bool secondRunning() const noexcept { return running_ && pair() && ! procs_[1].disabled(); } // (tests)
    int option(int effect, int which) const noexcept
    {
        return defaults_[static_cast<std::size_t>(effect)].options[which];
    }
    float releaseMs() const noexcept { return releaseMs_; }
    bool limiter() const noexcept { return limiter_; } // the safety limiter on the wet signal
    float limiterGain() const noexcept { return limGain_; } // its current gain (tests)
    std::int64_t loopAnchor() const noexcept { return anchor_; } // LOOPER: the loop's first frame (absolute)
    int loopFrames() const noexcept { return loopLen_; }
    std::int64_t frame() const noexcept { return frame_; } // the next block's first frame (absolute)

private:
    struct Defaults
    {
        float knobs[kXyKnobs] {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f};
        int options[kOptions] {};
        int optionCount = 0;
    };
    void select(int effect) noexcept; // the type, its defaults, X and Y
    void pushXY() noexcept;
    void restoreKnob(int k) noexcept; // a knob X / Y no longer moves goes back to its default

    ::fx::FxProcessor& proc() noexcept { return procs_[0]; }
    int type() const noexcept { return type_[static_cast<std::size_t>(effect_)]; }
    int type2() const noexcept { return type2_[static_cast<std::size_t>(effect_)]; }
    bool pair() const noexcept { return ! kXyFxEffects[effect_].second.empty() && type2() >= 0; }
    void setKnob(int k, float v) noexcept; // 0–5 the first effect, 6–11 a pair's second
    void setDisabled(bool off) noexcept;   // both processors (the second idles unless a pair plays)
    void setContact(bool& contact, bool on) noexcept;
    void dropStripLatch() noexcept;
    bool latched() const noexcept { return (hold_ && latched_) || stripLatched_; }
    void roll() noexcept;
    void catchMarble() noexcept
    {
        rolling_ = false;
        dx_ = dy_ = 0.0f;
    }
    void setLaunchGain(float gain) noexcept;
    bool looper() const noexcept { return kXyFxEffects[effect_].looper; }
    XyOwn own() const noexcept { return kXyFxEffects[effect_].own; }
    bool processorless() const noexcept { return looper() || own() != XyOwn::None; } // XY FX's own effects
    bool playable() const noexcept { return processorless() || type() >= 0; }
    float ownKnob(int k) const noexcept; // an own effect's knob: the axis on it, else its default
    void startOwn() noexcept;            // a new play of an own effect (the loop's anchor, the states)
    float limitBlock(float* l, float* r) noexcept; // unchanged peak, or −1 if the limiter changed the block
    void tapeBlock(float* l, float* r) noexcept; // TAPE STOP
    void startLoop() noexcept;                    // the anchor: the nearest beat (or now)
    // The loop's output for this block (in place): LOOPER and BEAT REPEAT (decay: each repeat's gain falls by it).
    bool loopBlock(float* l, float* r, int len, float speed, float decay) noexcept;
    int loopLength(double beats) const noexcept; // a length in frames (halved to fit the ring)
    float looperAxis(int knob, float otherwise) const noexcept; // the axis on a LOOPER knob (X first)

    ::fx::FxProcessor procs_[2];           // both Master kind: 0 = the effect, 1 = a pair's second effect
    std::array<int, kXyFxCount> type_ {};  // kXyFxEffects index → processor 0's type (−1 = not registered)
    std::array<int, kXyFxCount> type2_ {}; // → processor 1's type of a pair's second effect (−1 = none)
    std::array<Defaults, kXyFxCount> defaults_ {};
    const ::fx::ProcessContext* ctx_ = nullptr;
    double sampleRate_ = 48000.0; // lint-ok: until prepare
    int effect_ = 0, xParam_ = -1, yParam_ = -1;
    int output_ = 0, routedOutput_ = 0;
    int tracks_ = base::xy::kOutput, routedTracks_ = base::xy::kOutput;
    bool changingTracks_ = false;
    int appliedKx_ = -1, appliedKy_ = -1;
    float x_ = 0.5f, y_ = 0.5f, mix_ = 1.0f;
    base::xy::Gravity gravity_ = base::xy::Gravity::Off;
    bool marble_ = false, rolling_ = false;
    float dx_ = 0.0f, dy_ = 0.0f, floorSpeed_ = 0.0f; // pad spans per second
    float coast_ = 1.0f; // remaining motion with HOLD and gravity OFF
    float blockSeconds_ = 0.0f, launchGain_ = 1.0f, releaseSeconds_ = 0.0f;
    std::uint32_t marbleSteps_ = 0;
    bool touch_ = false, stripTouch_ = false, hold_ = false, latched_ = false, strip_ = false;
    bool stripHold_ = false, stripLatched_ = false; // the strip's HOLD key, and the lift it keeps
    int nudgeFrames_ = 0, nudgeLength_ = 28800;    // lint-ok: kNudgeSeconds at 48 kHz until prepare
    float gain_ = 0.0f, gainStep_ = 1.0f / 480.0f; // the wet share's ramp (0 = dry), per frame
    float releaseMs_ = 0.0f, releaseStep_ = 1.0f / 480.0f; // RELEASE and its fall per frame (full share → dry)
    bool running_ = false;                          // the effect processes (enabled); off once silent and settled
    bool hardStopping_ = false;                    // until the effect fades out and the current touches lift
    float inPeak_ = 0.0f, outPeak_ = 0.0f;
    // LOOPER: the current route's history, held before the write head would overwrite an active loop.
    std::vector<float> ringL_, ringR_; // rt-ok: sized in prepare()
    std::int64_t frame_ = 0, anchor_ = 0; // absolute frames: the block start, the loop's first frame
    std::int64_t historyStart_ = 0;      // samples before the latest output change belong to the old bus
    base::SteppedRemainder ringPlace_;    // frame_ % the ring's size, a block on from the last block written
    double head_ = 0.0;                    // frames into the loop
    int loopLen_ = 0, preRoll_ = 0;
    float lastWetL_ = 0.0f, lastWetR_ = 0.0f; // bridge a division change or a new play during RELEASE
    const BlockContext* block_ = nullptr;
    bool wasOn_ = false, reverse_ = false;
    float repeatGain_ = 1.0f;                  // BEAT REPEAT: the current repeat's gain (DECAY)
    float tapeGain_ = 1.0f;
    std::int64_t tapeElapsed_ = 0;             // TAPE STOP: frames since the touch
    XyOwnFx own_;                              // NOISE SWEEP, SWEEP, GATE, ECHO OUT, SPIRAL, PING-PONG
    bool limiter_ = true;                      // the safety limiter on the wet signal (on by default)
    float limGain_ = 1.0f;                      // its current gain (1 = transparent)
    float limRel_ = 0.97368574f; // lint-ok: one block of the 50 ms release at 48 kHz until prepare
    alignas(16) float dryL_[kBlockFrames] {};
    alignas(16) float dryR_[kBlockFrames] {};
};
} // namespace engine::fxbank
