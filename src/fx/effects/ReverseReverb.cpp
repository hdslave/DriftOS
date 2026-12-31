// Finite reverse swell. Split each reflection into a sum and a difference so constructive
// interference on one side is paired with cancellation on the other. Only the difference
// needs a delay line. Attenuating the earlier branch makes the echoes rise toward TIME.
#include "fx/effects/Effects.h"

#include "base/simd/F32x4.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <vector>

namespace fx
{
namespace
{
constexpr int kWetFrames = base::kBlockFrames / 2;
static_assert(std::has_single_bit(static_cast<unsigned>(kWetFrames)));
constexpr float kMaxMs = 1200.0f;
constexpr float kMinMs = 80.0f;

// Fraction of TIME in each stage, summing to one. Keep the longest delays together
// inside the network, with short stages at both ends to spread the stereo energy.
// Twelve splits give up to 4096 paths without a feedback tank.
constexpr std::array kShares{0.0027f, 0.0051f, 0.0111f, 0.0349f, 0.1179f, 0.4473f,
                             0.2421f, 0.0617f, 0.0461f, 0.0191f, 0.0083f, 0.0037f};
constexpr std::size_t kFadeGroup = 3; // four successive 5 ms crossfades, as before
static_assert(kShares.size() % kFadeGroup == 0);
constexpr float kLowCutHz = 235.0f;
// Short, uneven all-passes keep the energy spread around the crest of the swell.
constexpr std::array kDiffusionMs{3.1f, 5.8f};
constexpr float kDiffusionGain = 0.60f;

// Interpolate the SHAPE coefficients at control rate. Spacing the table by 1/32 keeps
// interpolation within 0.07% even on the longest tap, while leaving LFO values continuous.
constexpr std::size_t kShapeSteps = 32;
struct ShapeGains
{
    std::array<float, kShares.size()> ratios{};
    float mid = 0.0f;
};
constexpr auto kShapeGains = []
{
    std::array<ShapeGains, kShapeSteps + 1> table{};
    for (std::size_t step = 0; step <= kShapeSteps; ++step)
    {
        const float shape = static_cast<float>(step) / kShapeSteps;
        const float rise = (-0.25f * std::numbers::ln2_v<float>)*(1.7f + 4.9f * shape);
        float power = 1.0f;
        for (std::size_t i = 0; i < kShares.size(); ++i)
        {
            // exp at one quarter of the exponent, squared twice. Here x is in [-0.53, 0].
            const float x = rise * kShares[i];
            const float quarter = 1.0f + x * (1.0f + x * (0.5f + x * (1.0f / 6 + x * (1.0f / 24 + x / 120))));
            const float half = quarter * quarter;
            const float ratio = half * half;
            table[step].ratios[i] = ratio;
            power *= 1.0f + ratio * ratio;
        }
        // Compute the RMS normalization at compile time. Power is in [1, 4096].
        float rms = 64.0f;
        for (int i = 0; i < 8; ++i)
            rms = 0.5f * (rms + power / rms);
        // Half-band and mid/side each contribute a factor of 1/2. Trim for the brighter passband.
        table[step].mid = (0.25f * 0.90f) / rms;
    }
    return table;
}();

struct alignas(8) Stereo
{
    float l, r;
};

#if APP_SIMD_NEON
static_assert(sizeof(float32x4_t) == 2 * sizeof(Stereo));

APP_ALWAYS_INLINE float32x4_t loadStereoPair(const Stereo* source) noexcept
{
    float32x4_t pair;
    std::memcpy(&pair, source, sizeof(pair));
    return pair;
}

APP_ALWAYS_INLINE void storeStereoPair(Stereo* dest, float32x4_t pair) noexcept
{
    std::memcpy(dest, &pair, sizeof(pair));
}
#endif

// Used in both polyphase half-band filters. The two input phases reject the opposing band
// by at least 57 dB above 0.32 times the sample rate. The output phases reject it by 40 dB.
struct AllPass
{
#if APP_SIMD_NEON_64
    float32x2_t previousInput{}, previousOutput{};

    APP_ALWAYS_INLINE float32x2_t run(float32x2_t in, float32x2_t coefficient) noexcept
    {
        const auto out = vadd_f32(previousInput, vmul_f32(coefficient, vsub_f32(in, previousOutput)));
        previousInput = in;
        previousOutput = out;
        return out;
    }
#else
    Stereo previousInput{}, previousOutput{};

    Stereo run(Stereo in, float coefficient) noexcept
    {
        const Stereo out{previousInput.l + coefficient * (in.l - previousOutput.l),
                         previousInput.r + coefficient * (in.r - previousOutput.r)};
        previousInput = in;
        previousOutput = out;
        return out;
    }
#endif
};

#if ! APP_SIMD_NEON_64
APP_ALWAYS_INLINE Stereo downsampleFrame(std::array<AllPass, 3>& filter, const float* l, const float* r) noexcept
{
    const Stereo even = filter[0].run({l[0], r[0]}, 0.38034586f);
    const Stereo oddIn = filter[1].run({l[1], r[1]}, 0.10636234f);
    const Stereo odd = filter[2].run(oddIn, 0.75898221f);
    return {even.l + odd.l, even.r + odd.r};
}
#endif

#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
// ARMv7 NEON always rounds to nearest and flushes denormals to zero, while VFP follows the FPSCR. The paired loops
// below repeat the scalar arithmetic lane by lane, so they give the same bits only in that mode: FZ set and round to
// nearest, as on every DSP thread. In any other mode the downsample, diffusers and upsample keep their per-frame
// loops.
APP_ALWAYS_INLINE bool neonMatchesVfp() noexcept
{
    unsigned fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    constexpr unsigned kFlushToZero = 1u << 24, kRoundingMode = 3u << 22;
    return (fpscr & (kFlushToZero | kRoundingMode)) == kFlushToZero;
}

APP_ALWAYS_INLINE float32x2_t withRightNegated(float32x2_t v) noexcept
{
    constexpr uint32x2_t sign{0u, 0x80000000u};
    return vreinterpret_f32_u32(veor_u32(vreinterpret_u32_f32(v), sign));
}

// One all-pass for both channels, the left in lane 0 and the right in lane 1.
struct PairedAllPass
{
    float32x2_t previousInput, previousOutput;

    explicit PairedAllPass(const AllPass& filter) noexcept
        : previousInput(std::bit_cast<float32x2_t>(filter.previousInput)),
          previousOutput(std::bit_cast<float32x2_t>(filter.previousOutput))
    {
    }

    APP_ALWAYS_INLINE float32x2_t run(float32x2_t in, float32x2_t coefficient) noexcept
    {
        const auto out = vadd_f32(previousInput, vmul_f32(coefficient, vsub_f32(in, previousOutput)));
        previousInput = in;
        previousOutput = out;
        return out;
    }

    void store(AllPass& filter) const noexcept
    {
        filter.previousInput = std::bit_cast<Stereo>(previousInput);
        filter.previousOutput = std::bit_cast<Stereo>(previousOutput);
    }
};

// The first even and odd sections are independent. Run both stereo phases in
// one register, keeping the same subtract, multiply and add in each lane.
struct PhasePair
{
    float32x4_t previousInput, previousOutput;

    PhasePair(const AllPass& even, const AllPass& odd) noexcept
        : previousInput(vcombine_f32(std::bit_cast<float32x2_t>(even.previousInput),
                                     std::bit_cast<float32x2_t>(odd.previousInput))),
          previousOutput(vcombine_f32(std::bit_cast<float32x2_t>(even.previousOutput),
                                      std::bit_cast<float32x2_t>(odd.previousOutput)))
    {
    }

    APP_ALWAYS_INLINE float32x4_t run(float32x4_t in, float32x4_t coefficient) noexcept
    {
        const auto out = vaddq_f32(previousInput, vmulq_f32(coefficient, vsubq_f32(in, previousOutput)));
        previousInput = in;
        previousOutput = out;
        return out;
    }

    void store(AllPass& even, AllPass& odd) const noexcept
    {
        even.previousInput = std::bit_cast<Stereo>(vget_low_f32(previousInput));
        even.previousOutput = std::bit_cast<Stereo>(vget_low_f32(previousOutput));
        odd.previousInput = std::bit_cast<Stereo>(vget_high_f32(previousInput));
        odd.previousOutput = std::bit_cast<Stereo>(vget_high_f32(previousOutput));
    }
};
#endif

APP_ALWAYS_INLINE Stereo diffuseFrame(Stereo in, Stereo old, Stereo& write) noexcept
{
    const Stereo out{old.l - kDiffusionGain * in.l, old.r + kDiffusionGain * in.r};
    write = {in.l + kDiffusionGain * out.l, in.r - kDiffusionGain * out.r};
    return out;
}

struct Delay
{
    std::uint32_t offset = 0, mask = 0;
    std::uint32_t age = 0, targetAge = 0;
    float early = 0.0f, targetEarly = 0.0f;

    // Before a tap fills, cursor equals valid. Its first partial block can start
    // in the zero prefix and continue straight into the new history.
    int readStart(std::uint32_t cursor, std::uint32_t valid, std::uint32_t tapAge) const noexcept
    {
        if (valid >= tapAge)
            return static_cast<int>((cursor - tapAge) & mask);
        return -static_cast<int>(std::min(tapAge - valid, static_cast<std::uint32_t>(kWetFrames)));
    }

    static std::uint32_t frames(float ms, float framesPerMs) noexcept
    {
        return std::max(1u, static_cast<std::uint32_t>(ms * framesPerMs + 0.5f));
    }

    void layout(std::uint32_t& total, std::uint32_t maxAge) noexcept
    {
        // The shared cursor advances by one wet block. A ring of at least one block makes each write contiguous.
        const auto size = std::max(std::bit_ceil(maxAge + 1), static_cast<std::uint32_t>(kWetFrames));
        offset = total;
        mask = size - 1;
        total += size;
    }
};

class ReverseReverb final : public EffectBase
{
public:
    void prepare(double fs, int) override;
    void reset() noexcept override;
    void setParam(int index, float v) noexcept override;
    void process(float* l, float* r, const ProcessContext&) noexcept override;

private:
    using Block = std::array<Stereo, kWetFrames>;
    void updateAges() noexcept;
    void updateShape() noexcept;
    void downsample(Block& wet, const float* l, const float* r) noexcept;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    void downsampleDiffused(Block& wet, const float* l, const float* r) noexcept;
    void downsampleDiffusedPaired(Block& wet, const float* l, const float* r) noexcept;
    template <bool Moving> void upsamplePaired(const Block& wet, float* l, float* r) noexcept;
#endif
    template <bool Moving, bool MidMoving = false, bool ToneMoving = Moving>
    void upsample(const Block& wet, float* l, float* r) noexcept;
    APP_NOINLINE void upsampleWithTransition(const Block& wet, float* l, float* r) noexcept;
    template <bool Starting> void diffuse(Block& wet, const Delay& delay) noexcept;
    template <bool Moving, bool Retime = Moving> APP_NOINLINE void reflect(Block& wet) noexcept;

    std::array<Delay, kShares.size()> stages_{};
    std::array<Delay, kDiffusionMs.size()> diffusion_{};
    std::vector<Stereo> history_;
    std::vector<float> reflections_;
    std::uint32_t cursor_ = 0, valid_ = 0, maxAge_ = 0;
    int fadeBlock_ = 0, fadeBlocks_ = 1;
    std::size_t fadeStage_ = 0;
    float fadeStep_ = 1.0f, framesPerMs_ = 22.05f;
    float time_ = 0.375f, lastTime_ = -1.0f;
    float shape_ = 0.65f, lastShape_ = -1.0f;
    float tone_ = 0.64f, lastTone_ = -1.0f, toneCoef_ = 0.0f;
    float width_ = 0.85f, usedToneCoef_ = 0.0f;
    float midGain_ = 0.5f, usedMid_ = 0.5f, usedSide_ = 0.0f;
    std::array<AllPass, 3> inputPhases_{};
    std::array<AllPass, 2> outputPhases_{};
    float toneMaxHz_ = 0.0f, toneRateScale_ = 0.0f;
    float lowCutCoef_ = 0.0f;
    Stereo toneState_{}, bassState_{};
};

void ReverseReverb::prepare(double fs, int)
{
    framesPerMs_ = static_cast<float>(fs * 0.0005);
    lowCutCoef_ = 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * kLowCutHz / (1000.0f * framesPerMs_));
    toneMaxHz_ = framesPerMs_ * 440.0f;
    toneRateScale_ = -0.25f * std::numbers::pi_v<float> / (1000.0f * framesPerMs_);
    fadeBlocks_ = std::max(1, static_cast<int>(fs * 0.005 / base::kBlockFrames + 0.5));
    fadeStep_ = 1.0f / static_cast<float>(fadeBlocks_ * kWetFrames);
    std::uint32_t size = 0;
    maxAge_ = 0;
    for (std::size_t i = 0; i < stages_.size(); ++i)
    {
        const auto age = Delay::frames(kMaxMs * kShares[i], framesPerMs_);
        // Write a complete block before reading either tap. Reserve that much headroom
        // and mirror the first block after the ring for contiguous reads across wrap.
        // One silent block before each ring covers taps that straddle a reset.
        size += kWetFrames;
        stages_[i].layout(size, age + kWetFrames - 1);
        size += kWetFrames;
        maxAge_ = std::max(maxAge_, age);
    }
    reflections_.assign(size, 0.0f); // rt-ok: prepare on the message thread
    size = 0;
    for (std::size_t i = 0; i < diffusion_.size(); ++i)
    {
        auto& delay = diffusion_[i];
        delay.age = Delay::frames(kDiffusionMs[i], framesPerMs_);
        size += kWetFrames; // Silent lead-in for a contiguous first read after reset.
        delay.layout(size, delay.age);
        maxAge_ = std::max(maxAge_, delay.age);
    }
    history_.assign(size, Stereo{}); // rt-ok: prepare on the message thread
    lastTime_ = lastTone_ = -1.0f;   // Ages and tone depend on the sample rate.
    reset();
}

void ReverseReverb::updateAges() noexcept
{
    const float ms = kMinMs + time_ * (kMaxMs - kMinMs);
    for (std::size_t i = 0; i < stages_.size(); ++i)
        stages_[i].targetAge = Delay::frames(ms * kShares[i], framesPerMs_);
    lastTime_ = time_;
}

void ReverseReverb::updateShape() noexcept
{
    const float position = shape_ * kShapeSteps;
    const auto row = std::min(static_cast<std::size_t>(position), kShapeSteps - 1);
    const float fraction = position - static_cast<float>(row);
    const auto& low = kShapeGains[row];
    const auto& high = kShapeGains[row + 1];
    for (std::size_t i = 0; i < stages_.size(); ++i)
    {
        const float ratio = low.ratios[i] + fraction * (high.ratios[i] - low.ratios[i]);
        stages_[i].targetEarly = (i & 1u) != 0 ? -ratio : ratio;
    }
    midGain_ = low.mid + fraction * (high.mid - low.mid);
    lastShape_ = shape_;
}

void ReverseReverb::reset() noexcept
{
    // History before the reset is logically zero. No bulk clear on slot changes, RING throws or STOP.
    cursor_ = valid_ = 0;
    fadeBlock_ = 0;
    if (time_ != lastTime_)
        updateAges();
    if (shape_ != lastShape_)
        updateShape();
    for (auto& delay : stages_)
    {
        delay.age = delay.targetAge;
        delay.early = delay.targetEarly;
    }
    // With unchanged TONE, reuse its coefficient. A change before the first
    // block still snaps to the new value in process().
    usedToneCoef_ = toneCoef_;
    usedMid_ = midGain_;
    usedSide_ = midGain_ * width_;
    inputPhases_ = {};
    outputPhases_ = {};
    toneState_ = {};
    bassState_ = {};
}

void ReverseReverb::setParam(int index, float v) noexcept
{
    v = v >= 0.0f ? std::min(v, 1.0f) : 0.0f;
    switch (index)
    {
    case 0:
        time_ = v;
        break;
    case 1:
        shape_ = v;
        break;
    case 2:
        tone_ = v;
        break;
    case 4:
        width_ = v;
        break;
    default:
        break; // MIX belongs to the shell
    }
}

void ReverseReverb::downsample(Block& wet, const float* l, const float* r) noexcept
{
    auto filter = inputPhases_;
#if APP_SIMD_NEON_64
    const auto evenCoeff = vdup_n_f32(0.38034586f);
    const auto oddFirstCoeff = vdup_n_f32(0.10636234f);
    const auto oddLastCoeff = vdup_n_f32(0.75898221f);
    for (int i = 0; i < kWetFrames; ++i)
    {
        const auto input = vtrn_f32(vld1_f32(l + 2 * i), vld1_f32(r + 2 * i));
        const auto even = filter[0].run(input.val[0], evenCoeff);
        const auto oddIn = filter[1].run(input.val[1], oddFirstCoeff);
        const auto odd = filter[2].run(oddIn, oddLastCoeff);
        const auto wetFrame = vadd_f32(even, odd);
        std::memcpy(&wet[i], &wetFrame, sizeof(wetFrame));
    }
#else
    for (int i = 0; i < kWetFrames; ++i)
        wet[i] = downsampleFrame(filter, l + 2 * i, r + 2 * i);
#endif
    inputPhases_ = filter;
}

#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
void ReverseReverb::downsampleDiffused(Block& wet, const float* l, const float* r) noexcept
{
    auto filter = inputPhases_;
    const auto& first = diffusion_[0];
    const auto& second = diffusion_[1];
    auto* const firstRing = history_.data() + first.offset;
    auto* const secondRing = history_.data() + second.offset;
    auto* const firstWrite = firstRing + (cursor_ & first.mask);
    auto* const secondWrite = secondRing + (cursor_ & second.mask);
    const auto firstRead = cursor_ - first.age;
    const auto secondRead = cursor_ - second.age;

    // Each diffuser has its own history. Pass the current frame directly between them
    // so the loop writes only the final result to the wet block.
    for (std::uint32_t i = 0; i < wet.size(); ++i)
    {
        const Stereo input = downsampleFrame(filter, l + 2 * i, r + 2 * i);
        const Stereo spread = diffuseFrame(input, firstRing[(firstRead + i) & first.mask], firstWrite[i]);
        wet[i] = diffuseFrame(spread, secondRing[(secondRead + i) & second.mask], secondWrite[i]);
    }
    inputPhases_ = filter;
}

void ReverseReverb::downsampleDiffusedPaired(Block& wet, const float* l, const float* r) noexcept
{
    PhasePair phases(inputPhases_[0], inputPhases_[1]);
    PairedAllPass oddLast(inputPhases_[2]);
    constexpr float32x4_t coeff{0.38034586f, 0.38034586f, 0.10636234f, 0.10636234f};
    const auto oddLastCoeff = vdup_n_f32(0.75898221f);
    // diffuseFrame with the right lane's gain negated: old - (-g * x) is old + g * x, bit for bit.
    constexpr float32x2_t gain{kDiffusionGain, -kDiffusionGain};
    const auto& first = diffusion_[0];
    const auto& second = diffusion_[1];
    auto* const firstRing = history_.data() + first.offset;
    auto* const secondRing = history_.data() + second.offset;
    auto* firstWrite = firstRing + (cursor_ & first.mask);
    auto* secondWrite = secondRing + (cursor_ & second.mask);
    const int firstStart = first.readStart(cursor_, valid_, first.age);
    const int secondStart = second.readStart(cursor_, valid_, second.age);
    const Stereo* firstRead = firstRing + firstStart;
    const Stereo* secondRead = secondRing + secondStart;
    const auto firstWrap = static_cast<unsigned>(static_cast<int>(first.mask + 1) - firstStart);
    const auto secondWrap = static_cast<unsigned>(static_cast<int>(second.mask + 1) - secondStart);
    Stereo* out = wet.data();
    std::uint32_t i = 0;
    while (i < wet.size())
    {
        auto end = static_cast<std::uint32_t>(wet.size());
        if (firstWrap > i)
            end = std::min(end, firstWrap);
        if (secondWrap > i)
            end = std::min(end, secondWrap);
        if (i == firstWrap)
            firstRead = firstRing;
        if (i == secondWrap)
            secondRead = secondRing;
#pragma GCC unroll 2
        for (; i < end; ++i)
        {
            const auto input = vtrn_f32(vld1_f32(l), vld1_f32(r));
            l += 2;
            r += 2;
            const auto pair = phases.run(vcombine_f32(input.val[0], input.val[1]), coeff);
            const auto odd = oddLast.run(vget_high_f32(pair), oddLastCoeff);
            const auto in = vadd_f32(vget_low_f32(pair), odd);
            const auto spread = vsub_f32(std::bit_cast<float32x2_t>(*firstRead++), vmul_f32(gain, in));
            const auto back = vmul_f32(gain, spread);
            *firstWrite++ = std::bit_cast<Stereo>(vadd_f32(in, back));
            const auto diffused = vsub_f32(std::bit_cast<float32x2_t>(*secondRead++), back);
            *secondWrite++ = std::bit_cast<Stereo>(vadd_f32(spread, vmul_f32(gain, diffused)));
            *out++ = std::bit_cast<Stereo>(diffused);
        }
    }
    phases.store(inputPhases_[0], inputPhases_[1]);
    oddLast.store(inputPhases_[2]);
}

template <bool Moving> void ReverseReverb::upsamplePaired(const Block& wet, float* l, float* r) noexcept
{
    const float sideGain = midGain_ * width_;
    PhasePair phases(outputPhases_[0], outputPhases_[1]);
    auto state = std::bit_cast<float32x2_t>(toneState_);
    auto bass = std::bit_cast<float32x2_t>(bassState_);
    const auto lowCut = vdup_n_f32(lowCutCoef_);
    auto tone = vdup_n_f32(Moving ? usedToneCoef_ : toneCoef_);
    float32x2_t gains{Moving ? usedMid_ : midGain_, Moving ? usedSide_ : sideGain};
    const auto toneStep = vdup_n_f32((toneCoef_ - usedToneCoef_) / kWetFrames);
    const float32x2_t gainStep{(midGain_ - usedMid_) / kWetFrames, (sideGain - usedSide_) / kWetFrames};
    constexpr float32x4_t coeff{0.19476760f, 0.19476760f, 0.66785631f, 0.66785631f};
#pragma GCC unroll 2
    for (int i = 0; i < kWetFrames; ++i)
    {
        state = vadd_f32(state, vmul_f32(tone, vsub_f32(vld1_f32(&wet[i].l), state)));
        const auto band = vsub_f32(state, bass);
        bass = vadd_f32(bass, vmul_f32(lowCut, band));
        // Pairwise sums keep the scalar's operands: (l + r, l + -r) scaled to (mid, side), then
        // (mid + side, mid + -side). Subtracting (r - l) instead would turn some -0 results into +0.
        const auto midSide = vmul_f32(gains, vpadd_f32(band, withRightNegated(band)));
        const auto out = vpadd_f32(midSide, withRightNegated(midSide));
        const auto pair = phases.run(vcombine_f32(out, out), coeff);
        const auto planar = vtrn_f32(vget_low_f32(pair), vget_high_f32(pair));
        vst1_f32(l + 2 * i, planar.val[0]);
        vst1_f32(r + 2 * i, planar.val[1]);
        if constexpr (Moving)
        {
            tone = vadd_f32(tone, toneStep);
            gains = vadd_f32(gains, gainStep);
        }
    }
    phases.store(outputPhases_[0], outputPhases_[1]);
    usedToneCoef_ = toneCoef_;
    usedMid_ = midGain_;
    usedSide_ = sideGain;
    bassState_ = std::bit_cast<Stereo>(bass);
    auto filtered = std::bit_cast<Stereo>(state);
    if (std::abs(filtered.l) < 1.e-20f)
        filtered.l = 0.0f;
    if (std::abs(filtered.r) < 1.e-20f)
        filtered.r = 0.0f;
    toneState_ = filtered;
    if (std::abs(bassState_.l) < 1.e-20f)
        bassState_.l = 0.0f;
    if (std::abs(bassState_.r) < 1.e-20f)
        bassState_.r = 0.0f;
}

#endif

template <bool Starting> void ReverseReverb::diffuse(Block& wet, const Delay& delay) noexcept
{
    Stereo* const ring = history_.data() + delay.offset;
    Stereo* const write = ring + (cursor_ & delay.mask);
#if APP_SIMD_NEON_64
    if constexpr (! Starting)
    {
        const auto start = (cursor_ - delay.age) & delay.mask;
        const auto size = delay.mask + 1;
        if (start + kWetFrames <= size && delay.age >= 2u && size - delay.age >= 2u)
        {
            const auto* read = ring + start;
            constexpr float32x4_t gain{kDiffusionGain, -kDiffusionGain, kDiffusionGain, -kDiffusionGain};
            for (int i = 0; i < kWetFrames; i += 2)
            {
                const auto in = loadStereoPair(wet.data() + i);
                const auto old = loadStereoPair(read + i);
                const auto out = vsubq_f32(old, vmulq_f32(gain, in));
                storeStereoPair(write + i, vaddq_f32(in, vmulq_f32(gain, out)));
                storeStereoPair(wet.data() + i, out);
            }
            return;
        }
    }
#endif
    for (std::uint32_t i = 0; i < wet.size(); ++i)
    {
        const auto pos = cursor_ + i;
        const Stereo in = wet[i];
        Stereo old{};
        if (! Starting || valid_ + i >= delay.age)
            old = ring[(pos - delay.age) & delay.mask];
        wet[i] = diffuseFrame(in, old, write[i]);
    }
}

template <bool Moving, bool Retime> void ReverseReverb::reflect(Block& wet) noexcept
{
    using base::simd::F32x4;
    alignas(16) float difference[kWetFrames];
    float* ring = reflections_.data() + stages_.front().offset;
    float* write = ring + (cursor_ & stages_.front().mask);
    // Keep the undelayed branch in vectors between stages.
    std::array<F32x4, kWetFrames / 4> direct;
#if APP_SIMD_NEON
    for (std::size_t i = 0; i < direct.size(); ++i)
    {
        const auto pair = vld2q_f32(&wet[4 * i].l);
        direct[i].v = pair.val[0];
        vst1q_f32(write + 4 * i, pair.val[1]);
    }
#else
    alignas(16) float sum[kWetFrames];
    for (int i = 0; i < kWetFrames; ++i)
    {
        sum[i] = wet[i].l;
        write[i] = wet[i].r;
    }
    for (std::size_t i = 0; i < direct.size(); ++i)
        direct[i] = F32x4::load(sum + 4 * i);
#endif
    const auto cursor = cursor_;
    const auto valid = valid_;
    auto* const storage = reflections_.data();
    for (std::size_t stage = 0; stage < stages_.size(); ++stage)
    {
        auto& delay = stages_[stage];
        // Until the first wrap, reads start in the silent prefix or behind the write cursor.
        if (write == ring && valid != 0)
        {
            float* const mirror = ring + delay.mask + 1;
            for (int i = 0; i < kWetFrames; i += 4)
                F32x4::load(ring + i).store(mirror + i);
        }

        alignas(16) float crossfade[kWetFrames];
        const float* tap = ring + delay.readStart(cursor, valid, delay.age);
        if (Retime && fadeBlock_ != 0 && stage >= fadeStage_ && stage < fadeStage_ + kFadeGroup &&
            delay.age != delay.targetAge)
        {
            const float* target = ring + delay.readStart(cursor, valid, delay.targetAge);
            auto fade =
                (F32x4::splat(static_cast<float>((fadeBlock_ - 1) * kWetFrames)) + F32x4::set(0, 1, 2, 3)) * fadeStep_;
            const auto advance = F32x4::splat(4.0f * fadeStep_);
            for (int i = 0; i < kWetFrames; i += 4)
            {
                const auto old = F32x4::load(tap + i);
                (old + fade * (F32x4::load(target + i) - old)).store(crossfade + i);
                fade = fade + advance;
            }
            tap = crossfade;
        }

        // Send the difference straight to the next stage's delay line.
        if (stage + 1 < stages_.size())
        {
            const auto& next = stages_[stage + 1];
            ring = storage + next.offset;
            write = ring + (cursor & next.mask);
        }
        else
            write = difference;

        // |a+b|² + |a-b|² = 2(|a|² + |b|²). The sum and difference have
        // the same combined power for any phase between the two inputs.
        const float step = Moving ? (delay.targetEarly - delay.early) / kWetFrames : 0.0f;
        auto gain = F32x4::splat(delay.early);
        if constexpr (Moving)
            gain = gain + F32x4::set(0, 1, 2, 3) * step;
        const auto advance = F32x4::splat(4.0f * step);
        for (std::size_t i = 0; i < direct.size(); ++i)
        {
            const auto early = direct[i] * gain;
            const auto late = F32x4::load(tap + 4 * i);
            direct[i] = early + late;
            (early - late).store(write + 4 * i);
            if constexpr (Moving)
                gain = gain + advance;
        }
        if constexpr (Moving)
            delay.early = delay.targetEarly;
    }
#if APP_SIMD_NEON
    for (std::size_t i = 0; i < direct.size(); ++i)
    {
        const float32x4x2_t pair{{direct[i].v, vld1q_f32(difference + 4 * i)}};
        vst2q_f32(&wet[4 * i].l, pair);
    }
#else
    for (std::size_t i = 0; i < direct.size(); ++i)
        direct[i].store(sum + 4 * i);
    for (int i = 0; i < kWetFrames; ++i)
        wet[i] = {sum[i], difference[i]};
#endif
}

template <bool Moving, bool MidMoving, bool ToneMoving>
void ReverseReverb::upsample(const Block& wet, float* l, float* r) noexcept
{
    const float sideGain = midGain_ * width_;
    float tone = ToneMoving ? usedToneCoef_ : toneCoef_;
    float midScale = MidMoving ? usedMid_ : midGain_;
    float sideScale = Moving ? usedSide_ : sideGain;
    const float toneStep = (toneCoef_ - tone) / kWetFrames;
    const float midStep = (midGain_ - midScale) / kWetFrames;
    const float sideStep = (sideGain - sideScale) / kWetFrames;
    Stereo filtered = toneState_;
    auto filter = outputPhases_;
#if APP_SIMD_NEON_64
    auto state = std::bit_cast<float32x2_t>(filtered);
    auto bass = std::bit_cast<float32x2_t>(bassState_);
    const auto lowCut = vdup_n_f32(lowCutCoef_);
    auto toneGain = vdup_n_f32(tone);
    auto midGain = vdup_n_f32(midScale);
    auto sideGainPacked = vdup_n_f32(sideScale);
    const auto addTone = vdup_n_f32(toneStep);
    const auto addMid = vdup_n_f32(midStep);
    const auto addSide = vdup_n_f32(sideStep);
    const auto evenCoeff = vdup_n_f32(0.19476760f);
    const auto oddCoeff = vdup_n_f32(0.66785631f);
    for (int i = 0; i < kWetFrames; ++i)
    {
        float32x2_t in;
        std::memcpy(&in, &wet[i], sizeof(in));
        state = vadd_f32(state, vmul_f32(toneGain, vsub_f32(in, state)));
        const auto band = vsub_f32(state, bass);
        bass = vadd_f32(bass, vmul_f32(lowCut, band));
        const auto other = vrev64_f32(band);
        const auto mid = vmul_f32(midGain, vadd_f32(band, other));
        const auto side = vmul_f32(sideGainPacked, vsub_f32(band, other));
        const auto out = vadd_f32(mid, side);
        const auto even = filter[0].run(out, evenCoeff);
        const auto odd = filter[1].run(out, oddCoeff);
        const auto planar = vtrn_f32(even, odd);
        vst1_f32(l + 2 * i, planar.val[0]);
        vst1_f32(r + 2 * i, planar.val[1]);
        if constexpr (ToneMoving)
            toneGain = vadd_f32(toneGain, addTone);
        if constexpr (Moving)
            sideGainPacked = vadd_f32(sideGainPacked, addSide);
        if constexpr (MidMoving)
            midGain = vadd_f32(midGain, addMid);
    }
    filtered = std::bit_cast<Stereo>(state);
    bassState_ = std::bit_cast<Stereo>(bass);
#else
    for (int i = 0; i < kWetFrames; ++i)
    {
        filtered.l += tone * (wet[i].l - filtered.l);
        filtered.r += tone * (wet[i].r - filtered.r);
        const Stereo band{filtered.l - bassState_.l, filtered.r - bassState_.r};
        bassState_.l += lowCutCoef_ * band.l;
        bassState_.r += lowCutCoef_ * band.r;
        const float mid = midScale * (band.l + band.r);
        const float side = sideScale * (band.l - band.r);
        const Stereo out{mid + side, mid - side};
        const Stereo even = filter[0].run(out, 0.19476760f);
        const Stereo odd = filter[1].run(out, 0.66785631f);
        l[2 * i] = even.l;
        r[2 * i] = even.r;
        l[2 * i + 1] = odd.l;
        r[2 * i + 1] = odd.r;
        if constexpr (ToneMoving)
            tone += toneStep;
        if constexpr (Moving)
            sideScale += sideStep;
        if constexpr (MidMoving)
            midScale += midStep;
    }
#endif
    outputPhases_ = filter;
    usedToneCoef_ = toneCoef_;
    usedMid_ = midGain_;
    usedSide_ = sideGain;
    if (std::abs(filtered.l) < 1.e-20f)
        filtered.l = 0.0f;
    if (std::abs(filtered.r) < 1.e-20f)
        filtered.r = 0.0f;
    toneState_ = filtered;
    if (std::abs(bassState_.l) < 1.e-20f)
        bassState_.l = 0.0f;
    if (std::abs(bassState_.r) < 1.e-20f)
        bassState_.r = 0.0f;
}

void ReverseReverb::upsampleWithTransition(const Block& wet, float* l, float* r) noexcept
{
    if (usedMid_ != midGain_)
    {
        if (usedToneCoef_ != toneCoef_)
            upsample<true, true>(wet, l, r);
        else
            upsample<true, true, false>(wet, l, r);
    }
    else
        upsample<true>(wet, l, r);
}

void ReverseReverb::process(float* l, float* r, const ProcessContext&) noexcept
{
    const bool reshape = shape_ != lastShape_;
    if (reshape)
        updateShape();
    if (tone_ != lastTone_)
    {
        // Keep the dark and bright endpoints, with more upper mids at the default TONE.
        const float hz = std::min(1100.0f + 6700.0f * tone_, toneMaxHz_);
        // One eighth of the exponential's argument is in [-0.346, 0]. The polynomial,
        // squared three times, approximates exp without a library call during a TONE sweep.
        const float x = toneRateScale_ * hz;
        const float eighth = 1.0f + x * (1.0f + x * (0.5f + x * (1.0f / 6 + x * (1.0f / 24 + x / 120))));
        const float quarter = eighth * eighth;
        const float half = quarter * quarter;
        toneCoef_ = 1.0f - half * half;
        if (valid_ == 0)
            usedToneCoef_ = toneCoef_;
        lastTone_ = tone_;
    }
    if (fadeBlock_ == 0 && time_ != lastTime_)
    {
        updateAges();
        fadeStage_ = 0;
        fadeBlock_ = 1;
    }

    alignas(16) Block wet;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    const bool paired = neonMatchesVfp();
    if (paired)
        downsampleDiffusedPaired(wet, l, r);
    else if (valid_ >= diffusion_.back().age)
        downsampleDiffused(wet, l, r);
    else
#endif
    {
        downsample(wet, l, r);
        for (const auto& delay : diffusion_)
        {
            if (valid_ >= delay.age)
                diffuse<false>(wet, delay);
            else
                diffuse<true>(wet, delay);
        }
    }

    // A TIME edit crossfades taps but leaves the SHAPE gains fixed.
    if (reshape)
        reflect<true>(wet);
    else if (fadeBlock_ != 0)
        reflect<false, true>(wet);
    else
        reflect<false>(wet);
    if (fadeBlock_ != 0 && ++fadeBlock_ > fadeBlocks_)
    {
        for (std::size_t i = fadeStage_; i < fadeStage_ + kFadeGroup; ++i)
            stages_[i].age = stages_[i].targetAge;
        fadeStage_ += kFadeGroup;
        fadeBlock_ = fadeStage_ < stages_.size() ? 1 : 0;
    }
    cursor_ += kWetFrames;
    valid_ = std::min(maxAge_, valid_ + kWetFrames);
    const bool moving = usedMid_ != midGain_ || usedToneCoef_ != toneCoef_ || usedSide_ != midGain_ * width_;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    if (paired)
    {
        if (moving)
            upsamplePaired<true>(wet, l, r);
        else
            upsamplePaired<false>(wet, l, r);
        return;
    }
#endif
    if (moving)
        upsampleWithTransition(wet, l, r);
    else
        upsample<false>(wet, l, r);
}
} // namespace

const EffectDescriptor effects::kReverseReverbEffect{
    .id = "reversereverb",
    .name = "REVERSE REVERB",
    .slots = kAllSlotKinds,
    .params = {"fx.reversereverb.time", "fx.reversereverb.shape", "fx.reversereverb.tone", "", "fx.reversereverb.width",
               "fx.reversereverb.mix"},
    .options = {},
    .visual = "reverseCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(MixLaw::ReverbPiecewise),
              .wetHighPass = true,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &make<ReverseReverb>,
    .quietWindowMs = 1350, // max TIME plus the short diffusion tail
};
} // namespace fx
