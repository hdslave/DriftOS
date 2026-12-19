// A transport-locked gain sequencer. Split the block only at note and width
// boundaries. Swing moves the boundary inside each pair, never the next pair.
#include "fx/effects/TranceGate.h"

#include "base/NearMath.h"
#include "dsp/Vec.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace fx::trance
{
namespace
{
using base::simd::F32x4;
using base::trance::kGroups;
using base::trance::kSteps;
constexpr int kFrames = base::kBlockFrames;
constexpr std::string_view kOptions[] = {"fx.trancegate.type1", "fx.trancegate.type2"};

// A held, linked step uses one constant gain for a whole block. The two
// interleaves let ARM load and store eight samples per transfer.
APP_NOINLINE void scaleBlock(float* x, float gain) noexcept
{
#if APP_SIMD_NEON
    static_assert(kFrames % 8 == 0);
    const auto g = vdupq_n_f32(gain);
    for (int i = 0; i < kFrames; i += 8)
    {
        auto pair = vld2q_f32(x + i);
        pair.val[0] = vmulq_f32(pair.val[0], g);
        pair.val[1] = vmulq_f32(pair.val[1], g);
        vst2q_f32(x + i, pair);
    }
#else
    dsp::vec::mul(x, gain, kFrames);
#endif
}

// Compute the reciprocal on time edits. Each active ramp keeps the duration
// and reciprocal it started with, even if the next edge has a different time.
struct Edge
{
    int frames = 1;
    float inverse = 1;
    void set(int count) noexcept
    {
        frames = count;
        inverse = 1.0f / static_cast<float>(count);
    }
};

// Finite cubic with zero slope at both ends. New targets start at the
// previous sample gain, including when a pulse interrupts another fade.
struct Envelope
{
    float from = 0, to = 0, inverse = 0;
    int elapsed = 0, duration = 0;

    float value(int i) const noexcept
    {
        if (i >= duration)
            return to;
        // Evaluate both directions from the quiet end. Subtracting a near-unity
        // smoothstep from 1 quantises the tail of a long release to zero early.
        const float t = static_cast<float>(to < from ? duration - i : i) * inverse;
        return std::min(from, to) + std::abs(to - from) * (t * t * (3 - 2 * t));
    }

    void aim(float target, const Edge& attack, const Edge& release) noexcept
    {
        if (to == target)
            return;
        from = value(elapsed);
        to = target;
        const auto& edge = to > from ? attack : release;
        duration = edge.frames;
        inverse = edge.inverse;
        elapsed = 0;
    }

    void skip(int n) noexcept { elapsed += std::min(n, duration - elapsed); }

    // Stereo offsets often close both channels together. A coincident
    // full-block ramp can share the cubic and depth without sharing levels.
    bool matches(const Envelope& other) const noexcept
    {
        return duration - elapsed >= kFrames && elapsed == other.elapsed && duration == other.duration &&
               (to < from) == (other.to < other.from);
    }

    APP_NOINLINE void applyPair(float* l, float* r, Envelope& other, float depth, float delta) noexcept
    {
        const bool down = to < from;
        const auto origin = F32x4::splat(static_cast<float>(elapsed - (down ? duration : 0)));
        const auto slope = F32x4::splat(down ? -inverse : inverse);
        const auto loL = F32x4::splat(std::min(from, to)), loR = F32x4::splat(std::min(other.from, other.to));
        const auto spanL = F32x4::splat(std::abs(to - from)), spanR = F32x4::splat(std::abs(other.to - other.from));
        auto j = F32x4::set(1, 2, 3, 4);
        for (int i = 0; i < kFrames; i += 4)
        {
            const auto t = (origin + j) * slope;
            const auto s = t * t * (F32x4::splat(3) - (t + t));
            auto gainL = loL + spanL * s;
            auto gainR = loR + spanR * s;
            if (depth != 1 || delta != 0)
            {
                const auto d = F32x4::splat(depth) + j * delta;
                const auto dry = F32x4::splat(1) - d;
                gainL = dry + d * gainL;
                gainR = dry + d * gainR;
            }
            (F32x4::load(l + i) * gainL).store(l + i);
            (F32x4::load(r + i) * gainR).store(r + i);
            j = j + F32x4::splat(4);
        }
        elapsed += kFrames;
        other.elapsed += kFrames;
    }

    // A single gain vector serves both channels in LINK. Scale the *gain*
    // by depth, never mix a second copy of the signal into the audio.
    void apply(float* x, float* linked, int n, float depth, float delta, int pos) noexcept
    {
        const int ramp = std::min(n, duration - elapsed);
        const auto scale4 = [&](int i, F32x4 gain)
        {
            (F32x4::load(x + i) * gain).store(x + i);
            if (linked)
                (F32x4::load(linked + i) * gain).store(linked + i);
        };
        const auto scale1 = [&](int i, float gain)
        {
            x[i] *= gain;
            if (linked)
                linked[i] *= gain;
        };
        // Reference depth to the block, even when a pulse splits the block.
        // Keep the quiet wet term separate from the dry floor at full depth.
        const auto one = F32x4::splat(1);
        const auto depthAt = [&](int i) { return depth + delta * static_cast<float>(pos + i + 1); };
        int i = 0;
        if (ramp > 0)
        {
            auto j = F32x4::set(1, 2, 3, 4) + F32x4::splat(static_cast<float>(pos));
            const int origin = elapsed - pos - (to < from ? duration : 0);
            const auto offset = F32x4::splat(static_cast<float>(origin));
            const float slope = to < from ? -inverse : inverse;
            const auto first = F32x4::splat(std::min(from, to)), range = F32x4::splat(std::abs(to - from));
            const auto cubic = [&](F32x4 phase)
            {
                const auto t = phase * slope;
                return first + range * (t * t * (F32x4::splat(3) - (t + t)));
            };
            if (depth == 1 && delta == 0)
            {
                auto phase = offset + j;
                for (; i + 4 <= ramp; i += 4)
                {
                    scale4(i, cubic(phase));
                    phase = phase + F32x4::splat(4);
                }
            }
            else
            {
                for (; i + 4 <= ramp; i += 4)
                {
                    const auto d = F32x4::splat(depth) + j * delta;
                    scale4(i, (one - d) + d * cubic(offset + j));
                    j = j + F32x4::splat(4);
                }
            }
            for (; i < ramp; ++i)
            {
                const float d = depthAt(i);
                scale1(i, (1 - d) + d * value(elapsed + i + 1));
            }
            elapsed += ramp;
        }
        // Once settled, even a moving depth leaves a fully open step untouched.
        if (i == n || to == 1)
            return;
        if (delta == 0)
        {
            const float gain = (1 - depth) + depth * to;
            dsp::vec::mul(x + i, gain, n - i);
            if (linked)
                dsp::vec::mul(linked + i, gain, n - i);
            return;
        }
        auto j = F32x4::set(1, 2, 3, 4) + F32x4::splat(static_cast<float>(pos + i));
        for (; i + 4 <= n; i += 4)
        {
            const auto d = F32x4::splat(depth) + j * delta;
            scale4(i, (one - d) + d * to);
            j = j + F32x4::splat(4);
        }
        for (; i < n; ++i)
        {
            const float d = depthAt(i);
            scale1(i, (1 - d) + d * to);
        }
    }
};

class TranceGate final : public EffectBase
{
public:
    void prepare(double sampleRate, int) override
    {
        rate_ = sampleRate;
        beatScale_ = 1 / (60 * rate_);
        for (const auto& d : kTranceGateParamSet.params)
            setParam(d.k, d.defInsert);
        reset();
    }

    void reset() noexcept override
    {
        left_ = right_ = {};
        linked_ = true;
        ppq_ = 0;
        tempo_ = std::numeric_limits<double>::quiet_NaN();
        beatPerFrame_ = 2 / rate_;
        depth_ = targetDepth_;
        cursor_[0] = cursor_[1] = 0;
        validFrom_ = validUntil_ = 0;
        slept_ = 0;
    }

    void setParam(int index, float v) noexcept override
    {
        v = v > 0 ? std::min(v, 1.0f) : 0.0f;
        // Attack, release and depth edits leave the current step and targets intact.
        if (index < 3 || index >= base::kKnobs + kGroups)
            validUntil_ = validFrom_;
        switch (index)
        {
        case 0:
            speed_ = kDivisions[stepIndex(v, kDiv)].stepsPerBeat;
            break;
        case 1:
            length_ = stepIndex(v, kLength);
            break;
        case 2:
            width_ = static_cast<double>(stepIndex(v, kWidth)) * 0.01;
            break;
        case 3:
            attack_.set(frames(stepIndex(v, kAttack)));
            break;
        case 4:
            release_.set(frames(stepIndex(v, kRelease)));
            break;
        case 5:
            targetDepth_ = v;
            break;
        case 10:
            swing_ = static_cast<double>(stepIndex(v, kSwing)) * 0.02;
            break;
        case 11:
            rotate_ = stepIndex(v, kRotate);
            break;
        default:
            if (index >= base::kKnobs && index < base::kKnobs + kGroups)
            {
                const int group = index - base::kKnobs;
                pattern_[group] = base::trance::word(v);
                if ((cursor_[0] - 1) / base::trance::kGroupSize == group ||
                    (cursor_[1] - 1) / base::trance::kGroupSize == group)
                    validUntil_ = validFrom_;
            }
            break;
        }
    }

    void setOption(int which, int v) noexcept override
    {
        validUntil_ = validFrom_;
        if (which == 0)
            stereo_ = std::clamp(v, 0, static_cast<int>(std::size(kStereo)) - 1);
        else if (which == 1)
            setMode(std::clamp(v, 0, static_cast<int>(std::size(kModes)) - 1));
        else if (which == kClearState && v)
            reset();
    }

    void advance(std::int64_t frames) noexcept override
    {
        if (frames <= 0)
            return;
        ppq_ += static_cast<double>(frames) * beatPerFrame_;
        // Only a short envelope history is needed, even after hours of silence.
        const int cap = static_cast<int>(rate_) + 1;
        slept_ += static_cast<int>(std::min<std::int64_t>(frames, cap - slept_));
    }

    float telemetry(int which) const noexcept override
    {
        return which == 1 ? base::trance::encodePlayheads(cursor_[0], cursor_[1]) : 0;
    }

    void process(float* l, float* r, const ProcessContext& c) noexcept override
    {
        if (c.bpm != tempo_)
        {
            tempo_ = c.bpm;
            beatPerFrame_ = (tempo_ > 0 ? std::clamp(tempo_, 1.0, 999.0) : 120.0) * beatScale_;
        }
        if (c.transportRunning && std::abs(c.ppqStart) < 1.0e12)
            ppq_ = c.ppqStart;
        const double stepPerFrame = beatPerFrame_ * speed_;
        double start = ppq_ * speed_;
        ppq_ += kFrames * beatPerFrame_; // free run from the last position while stopped
        int pos = 0;
        bool prime = false;
        if (slept_ > 0)
        {
            // Reconstruct the attack/release at wake rather than jumping to its
            // target. Skip by edges, never by samples. Bound the work by eight
            // steps and three of the longer ramps for dense, interrupted gates.
            const int horizon = std::min(3 * std::max(attack_.frames, release_.frames),
                                         static_cast<int>(base::ceilExact(8 / stepPerFrame)));
            prime = slept_ > horizon;
            pos = -std::min(slept_, horizon);
            slept_ = 0;
            depth_ = targetDepth_;
            // An even number of pattern cycles preserves odd-length swing.
            start = std::fmod(start, 2.0 * length_);
        }
        const float delta = (targetDepth_ - depth_) / kFrames;
        while (pos < kFrames)
        {
            // Compare both ends in step units, so tempo edits, seeks and loop
            // wraps need no clock reset. Never reuse a span for sleep history.
            // The tiny frame bias holds exact edges in place after PPQ rounding.
            const double now = start + (pos + 1.0e-6) * stepPerFrame;
            int count = pos < 0 ? -pos : kFrames - pos;
            if (pos != 0 || now < validFrom_ || start + kFrames * stepPerFrame >= validUntil_)
            {
                count = selectSpan(now, stepPerFrame, count, prime);
                prime = false;
            }
            else if (linked_ && left_.elapsed == left_.duration && depth_ == targetDepth_)
            {
                if (depth_ != 0 && left_.to != 1)
                {
                    const float gain = (1 - depth_) + depth_ * left_.to;
                    scaleBlock(l, gain);
                    scaleBlock(r, gain);
                }
                return;
            }
            if (pos < 0 || (depth_ == 0 && targetDepth_ == 0))
            {
                left_.skip(count);
                if (! linked_)
                    right_.skip(count);
            }
            else if (! linked_ && count == kFrames && left_.matches(right_))
                left_.applyPair(l, r, right_, depth_, delta);
            else
            {
                left_.apply(l + pos, linked_ ? r + pos : nullptr, count, depth_, delta, pos);
                if (! linked_)
                    right_.apply(r + pos, nullptr, count, depth_, delta, pos);
            }
            pos += count;
        }
        depth_ = targetDepth_;
    }

private:
    int selectSpan(double now, double stepPerFrame, int count, bool prime) noexcept
    {
        // The even integer below the position starts this swing pair.
        const double pair = now >= 0 && now < 2147483648.0 ? static_cast<double>(static_cast<int>(now) & ~1)
                                                           : 2 * base::floorExact(now * 0.5);
        const double phase = now - pair;
        const bool odd = phase >= swing_;
        const double begin = odd ? swing_ : 0;
        const double end = odd ? 2 : swing_;
        const double close = begin + (end - begin) * width_;
        const bool open = phase < close;
        validFrom_ = now;
        validUntil_ = pair + (open ? close : end);
        const double until = (open ? close : end) - phase;
        if (until < count * stepPerFrame)
        {
            // Only an edge inside this span needs division. Its distance
            // is positive and bounded by count, so ceil fits in an int.
            const double n = until / stepPerFrame;
            const int whole = static_cast<int>(n);
            count = std::clamp(whole + (n > whole), 1, count);
        }

        const double index = pair + (odd ? 1 : 0) + rotate_;
        // Power-of-two patterns wrap with a mask, including during pre-roll.
        // Keep long song positions in double when the index no longer fits in int.
        const int mask = length_ - 1;
        const int step = (length_ & mask) == 0 && std::abs(index) < 2147483648.0
                             ? (static_cast<int>(index) & mask)
                             : static_cast<int>(index - length_ * base::floorExact(index / length_));
        const int right = rightStep(step);
        cursor_[0] = step + 1;
        cursor_[1] = right + 1;
        const float a = gain(step, open);
        const float b = stereo_ == 5 ? 1 - a : (step == right ? a : gain(right, open));
        if (prime)
        {
            left_ = {a, a};
            right_ = {b, b};
            linked_ = a == b;
        }
        // Split only when the targets diverge. After a stereo edit, wait for
        // both envelopes to settle before joining them again.
        if (linked_ && a != b)
        {
            right_ = left_;
            linked_ = false;
        }
        else if (! linked_ && left_.to == right_.to && left_.elapsed == left_.duration &&
                 right_.elapsed == right_.duration && a == b)
            linked_ = true;

        left_.aim(a, attack_, release_);
        if (! linked_)
        {
            // In SPLIT the opposing edge must take exactly as long as the
            // left edge, or the summed signal swells at every handoff.
            if (stereo_ == 5)
                right_.aim(b, release_, attack_);
            else
                right_.aim(b, attack_, release_);
        }
        return count;
    }

    int frames(int ms) const noexcept { return std::max(1, static_cast<int>(rate_ * ms * 0.001 + 0.5)); }

    int rightStep(int step) const noexcept
    {
        if (stereo_ == 4)
            return length_ - 1 - step;
        if (stereo_ < 1 || stereo_ > 3)
            return step;
        int i = step - (1 << (stereo_ - 1));
        while (i < 0)
            i += length_;
        return i;
    }

    // Linear gain for each step level. WIDE gives -30/-10 dB and SOFT -6/-2 dB.
    static constexpr std::array<float, 4> kLevels[] = {
        {0, 1.0f / 3, 2.0f / 3, 1},
        {0, 0.0316227766f, 0.316227766f, 1},
        {0, 0.501187234f, 0.794328235f, 1},
    };
    static_assert(std::size(kLevels) * 2 == std::size(kModes));

    void setMode(int mode) noexcept
    {
        gains_ = kLevels[mode / 2];
        if (mode & 1)
            std::reverse(gains_.begin(), gains_.end());
    }

    float gain(int step, bool open) const noexcept
    {
        const int level = open ? base::trance::level(pattern_, step) : 0;
        return gains_[level];
    }

    // Step positions bounding the most recently evaluated open or closed span.
    // An empty range forces selection after a reset or an edit.
    double validFrom_ = 0, validUntil_ = 0;
    double rate_ = base::kEngineRate, ppq_ = 0, beatPerFrame_ = 0;
    double tempo_ = std::numeric_limits<double>::quiet_NaN();
    double beatScale_ = 1 / (60 * rate_);
    double speed_ = 4, swing_ = 1, width_ = 0.6;
    int length_ = kSteps, rotate_ = 0, stereo_ = 0;
    Edge attack_, release_;
    int slept_ = 0;
    std::array<float, 4> gains_ = kLevels[0];
    bool linked_ = true;
    base::trance::Pattern pattern_{};
    int cursor_[2]{};
    float depth_ = 1, targetDepth_ = 1;
    Envelope left_, right_;
};
} // namespace
} // namespace fx::trance

const fx::EffectDescriptor fx::effects::kTranceGateEffect{
    .id = "trancegate",
    .name = "TRANCE GATE",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.trancegate.division", "fx.trancegate.length", "fx.trancegate.width", "fx.trancegate.attack",
               "fx.trancegate.release", "fx.trancegate.mix", "fx.trancegate.a", "fx.trancegate.b", "fx.trancegate.c",
               "fx.trancegate.d", "fx.trancegate.swing", "fx.trancegate.rotate"},
    .options = fx::trance::kOptions,
    .visual = "gateGrid",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::trance::TranceGate>,
    .featureFlag = {}};
