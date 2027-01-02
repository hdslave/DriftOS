// Velvet for master and deck XY pads. Effect slots keep their own filter.
#pragma once

#include "base/simd/StereoPair.h"
#include "dsp/Filters.h"
#include "dsp/kernels/dynamics_math.h"
#include "fx/EffectBase.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace engine::fxbank
{
class XyFilter final : public ::fx::EffectBase
{
public:
    static constexpr float defaultCutoff = 0.566f;

    // Time for the target to traverse all three decades of cutoff.
    static constexpr double glideSeconds(double value) noexcept { return 0.060 + 0.512 * value; }

    // Bass and treble get a gentler resonance contour. Band-pass keeps its
    // range throughout the sweep. Use the same mapping on the pad readout.
    static double resonance(double pos, double value, int mode) noexcept
    {
        const double middle = ease((pos - 0.19) / 0.24) * (1.0 - ease((pos - 0.76) / 0.22));
        const double top = mode == 2 ? 1.55 : 0.88 + 0.62 * middle;
        constexpr double neutral = 5.0 / 98.0;
        const double u = std::clamp((value - neutral) / (1.0 - neutral), 0.0, 1.0);
        return 0.52 + 0.18 * ease(value * 98.0 / 5.0) + (top - 0.70) * u * (0.65 + 0.35 * u);
    }

    void prepare(double sampleRate, int) override
    {
        seconds_ = frames / sampleRate;
        angle_ = std::numbers::pi * 20.0 / sampleRate;
        lag_ = 1.0 - std::exp(-1.0 / (smoothing * sampleRate));
        static_assert(frames % 4 == 0);
        double decay = 1;
        for (int i = 0; i < 4; ++i)
        {
            decay *= 1.0 - lag_;
            decay_[i] = static_cast<float>(decay);
        }
        blockDecay_ = std::pow(decay, frames / 4);
        dsp::Hpf1 post;
        post.prepare(sampleRate);
        dcIn_ = post.b0();
        dcStep_ = 1.0f + post.a1();
        reset();
    }

    void reset() noexcept override
    {
        fresh_ = true;
        path_ = Path {};
    }

    void setParam(int index, float v) noexcept override
    {
        constexpr double dbScale = std::numbers::log2e * std::numbers::ln10 / 20.0;
        const double value = static_cast<double>(v);
        switch (index)
        {
        case 0: cutoff_ = v; break;
        case 1: gain_ = dsp::dynamics::exp2Normal((45.0 * value - 30.0) * dbScale); break;
        case 2: resonance_ = v; break;
        case 3: glide_ = glideSeconds(value); break;
        }
    }

    void setOption(int which, int value) noexcept override
    {
        if (which == 0)
            mode_ = std::clamp(value, 0, 3);
        else if (which == 1)
            steep_ = value > 0;
        else if (which == ::fx::kClearState && value)
            reset();
    }

    void process(float* l, float* r, const ::fx::ProcessContext&) noexcept override
    {
        if (! fresh_ && (mode_ != active_ || steep_ != cascade_))
        {
            // Crossfade live TYPE and SLOPE edits over one block.
            alignas(16) float oldL[frames], oldR[frames];
            std::copy_n(l, frames, oldL);
            std::copy_n(r, frames, oldR);
            play(oldL, oldR);
            reset();
            active_ = mode_;
            cascade_ = steep_;
            play(l, r);
            // The 64 evenly spaced cubic weights are exact in float.
            auto x = Quad::set(1, 2, 3, 4) * (1.0f / frames);
            for (int j = 0; j < frames; j += 4)
            {
                const auto t = x * x * (Quad::splat(3.0f) - (x + x));
                const auto a = Quad::load(oldL + j), b = Quad::load(oldR + j);
                addProduct(a, Quad::load(l + j) - a, t).store(l + j);
                addProduct(b, Quad::load(r + j) - b, t).store(r + j);
                x = x + Quad::splat(4.0f / frames);
            }
            return;
        }
        active_ = mode_;
        cascade_ = steep_;
        play(l, r);
    }

private:
    static constexpr int frames = base::kBlockFrames;
    static constexpr double smoothing = 0.0026;
    static double ease(double x) noexcept
    {
        x = std::clamp(x, 0.0, 1.0);
        return x * x * (3.0 - 2.0 * x);
    }

    using Pair = base::simd::F32x2;
    using Quad = base::simd::F32x4;

    struct Coeff
    {
        Quad b, d, c, scale, wet, dry;
    };

    // The two trapezoidal integrators carry one state per channel. Compute
    // their increments independently to avoid a serial chain of dependencies.
    // Reading low-pass at the midpoint gives (old + new) / 2. Fold the 1/2
    // into the final level for each low-pass stage.
    struct Stage
    {
        Pair s1 {}, s2 {};

        template <int Mode, int J> APP_ALWAYS_INLINE Pair tick(Pair in, const Coeff& u) noexcept
        {
            using namespace base::simd;
            const Pair x = in - s2;
            const Pair d1 = plusLane<J>(mulLane<J>(x, u.b), s1, u.d);
            const Pair d2 = plusLane<J>(mulLane<J>(s1, u.b), x, u.c);
            const auto a = s1 + d1, b = s2 + d2;
            const Pair y = Mode == 0 ? s2 + b : Mode == 1 ? d1 : s1 + a;
            s1 = a;
            s2 = b;
            return Mode == 0 ? y : mulLane<J>(y, u.scale);
        }
    };

    struct Path
    {
        Stage a, b;
        Pair dc {};

        template <int Mode, bool Twice, int J>
        APP_ALWAYS_INLINE Pair tick(Pair in, const Coeff& u, Pair pole) noexcept
        {
            using namespace base::simd;
            Pair z = in;
            if constexpr (Mode != 3)
            {
                z = a.tick<Mode, J>(z, u);
                if constexpr (Twice)
                    z = b.tick<Mode, J>(z, u);
            }
            // Same 10 Hz blocker as the shell. Track the low-pass estimate
            // to avoid differencing nearly equal consecutive input samples.
            const Pair out = plusLane<J>(mulLane<J>(z, u.wet), in, u.dry) - dc;
            dc = addProduct(dc, out, pole);
            return out;
        }
    };

    // Double precision keeps the two 2.6 ms smoothers accurate across blocks.
    // Four successive values can be computed together. At sample n, with
    // d = (1 - lag)^n, the second smoother is target + d*a + n*lag*d*b.
    // a and b are the initial offsets of the second and first smoother.
    struct Controls
    {
        double g, k, trim, open;
        Quad pack() const noexcept
        {
            return Quad::set(static_cast<float>(g), static_cast<float>(k),
                             static_cast<float>(trim), static_cast<float>(open));
        }
        Controls operator-(const Controls& a) const noexcept
        {
            return {g - a.g, k - a.k, trim - a.trim, open - a.open};
        }
        Controls plus(const Controls& a, double w) const noexcept
        {
            return {g + a.g * w, k + a.k * w, trim + a.trim * w, open + a.open * w};
        }
    };

    struct Curve
    {
        Quad target, a, b;
        template <int J> APP_ALWAYS_INLINE Quad value(Quad d, Quad t) const noexcept
        {
            using namespace base::simd;
            return plusLane<J>(plusLane<J>(splatLane<J>(target), d, a), t, b);
        }
    };

    template <int Mode, bool Twice> struct Tick
    {
        Path& path;
        const Coeff& u;
        Pair pole;
        template <int J> APP_ALWAYS_INLINE Pair operator()(Pair in) noexcept
        {
            return path.tick<Mode, Twice, J>(in, u, pole);
        }
    };

    Controls design() const noexcept
    {
        const double q = resonance(position_, static_cast<double>(resonance_), active_);
        const double k = 1.0 / (cascade_ ? std::sqrt(q) : q);
        constexpr double octaves = 3.0 * std::numbers::log2e * std::numbers::ln10; // 20 Hz to 20 kHz
        const double angle = std::min(angle_ * dsp::dynamics::exp2Normal(position_ * octaves), 1.5);
        const double g = angle <= 1.44 ? dsp::dynamics::tanDoubleAngle(0.5 * angle) : std::tan(angle);
        const double trim = active_ >= 2 ? 1.0 : 1.0 / (1.0 + (cascade_ ? 0.69 : 0.58) * std::max(0.0, q - 0.71));
        // Blend to the input in the last 8.5% of travel at the open end.
        const double open = active_ == 0 ? ease((position_ - 0.915) / 0.085)
                                         : active_ == 1 ? ease((0.085 - position_) / 0.085) : 0.0;
        return {g, k, trim, open};
    }

    static APP_ALWAYS_INLINE Quad reciprocal(Quad x) noexcept
    {
        // A second Newton step brings the vector estimate to float precision.
        const auto a = inverse(x);
        return a * (Quad::splat(2.f) - x * a);
    }

    template <int Mode, bool Twice>
    static APP_ALWAYS_INLINE Coeff coefficients(Quad g, Quad k, Quad trim, Quad open, Quad level) noexcept
    {
        const auto one = Quad::splat(1.f);
        const auto b = (g + g) * reciprocal(addProduct(one, g, g + k));
        // Delta s1 = 2*g*high. The band output is the midpoint of s1
        // normalized by k. Scale each stage before feeding the next.
        const auto scale = Mode == 1 ? reciprocal(g + g) : k * 0.5f;
        const auto mix = Mode == 0 ? level * (Twice ? 0.25f : 0.5f) : level;
        return {b, b * (Quad::zero() - (g + k)), b * g, scale, (one - open) * trim * mix, level * open};
    }

    template <int Mode, bool Twice, bool Moving> APP_SCHEDULE_AFTER_RELOAD void run(float* l, float* r) noexcept
    {
        auto path = path_;
        const auto pole = Pair::splat(dcStep_);
        const auto level = Quad::splat(static_cast<float>(gain_ * static_cast<double>(dcIn_)));
        const auto end = target_;
        if constexpr (! Moving)
        {
            const auto u = coefficients<Mode, Twice>(
                Quad::splat(static_cast<float>(end.g)), Quad::splat(static_cast<float>(end.k)),
                Quad::splat(static_cast<float>(end.trim)), Quad::splat(static_cast<float>(end.open)), level);
            struct Step
            {
                Path& state;
                const Coeff& coeff;
                Pair pole;
                APP_ALWAYS_INLINE Pair operator()(Pair in) noexcept { return state.tick<Mode, Twice, 0>(in, coeff, pole); }
            };
            base::simd::processStereoPairs(l, r, frames, Step {path, u, pole});
        }
        else
        {
            const auto a = last_ - end;
            const auto b = first_ - end;
            const Curve curve {end.pack(), a.pack(), b.pack()};
            first_ = end.plus(b, blockDecay_);
            last_ = end.plus(a.plus(b, frames * lag_), blockDecay_);
            auto d = Quad::load(decay_);
            auto t = d * (Quad::set(1, 2, 3, 4) * static_cast<float>(lag_));
            const float group = decay_[3];
            const float step = static_cast<float>(4.0 * lag_) * group;
            for (int j = 0; j < frames; j += 4)
            {
                const auto u = coefficients<Mode, Twice>(curve.value<0>(d, t), curve.value<1>(d, t),
                                                         curve.value<2>(d, t), curve.value<3>(d, t), level);
                base::simd::processStereoFour(l + j, r + j, Tick<Mode, Twice> {path, u, pole});
                t = addProduct(t * group, d, Quad::splat(step));
                d = d * group;
            }
        }
        const auto tiny = Pair::splat(1e-20f);
        path.dc = zeroBelow(path.dc, tiny);
        path.a.s1 = zeroBelow(path.a.s1, tiny);
        path.a.s2 = zeroBelow(path.a.s2, tiny);
        if constexpr (Twice)
        {
            path.b.s1 = zeroBelow(path.b.s1, tiny);
            path.b.s2 = zeroBelow(path.b.s2, tiny);
        }
        path_ = path;
    }

    template <bool Moving> void render(float* l, float* r) noexcept
    {
        switch (active_)
        {
        case 0: return cascade_ ? run<0, true, Moving>(l, r) : run<0, false, Moving>(l, r);
        case 1: return cascade_ ? run<1, true, Moving>(l, r) : run<1, false, Moving>(l, r);
        case 2: return cascade_ ? run<2, true, Moving>(l, r) : run<2, false, Moving>(l, r);
        default: return run<3, false, Moving>(l, r);
        }
    }

    void play(float* l, float* r) noexcept
    {
        const double cutoff = static_cast<double>(cutoff_);
        if (fresh_ || cutoff != position_ || resonance_ != previousQ_)
        {
            const double delta = seconds_ / glide_;
            position_ = fresh_ ? cutoff : std::clamp(cutoff, position_ - delta, position_ + delta);
            previousQ_ = resonance_;
            target_ = design();
            if (fresh_)
            {
                first_ = last_ = target_;
                fresh_ = false;
                remaining_ = 0;
            }
            else
                remaining_ = 40 * smoothing; // Both stages have settled to double precision.
        }
        if (remaining_ > 0.0)
        {
            render<true>(l, r);
            remaining_ -= seconds_;
            if (remaining_ <= 0.0)
                first_ = last_ = target_;
        }
        else
            render<false>(l, r);
    }

    float decay_[4] {};
    double blockDecay_ = 0;
    Path path_ {};
    Controls first_ {}, last_ {}, target_ {};
    double seconds_ = 0, angle_ = 0, lag_ = 0;
    double gain_ = 1, glide_ = glideSeconds(0), position_ = 0, remaining_ = 0;
    float dcIn_ = 1, dcStep_ = 0;
    float cutoff_ = defaultCutoff, resonance_ = 5.0f / 98.0f, previousQ_ = 0;
    int mode_ = 0, active_ = 0;
    bool steep_ = false, cascade_ = false, fresh_ = true;
};
} // namespace engine::fxbank
