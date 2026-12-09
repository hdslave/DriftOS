// A finite, rising stereo impulse response. Each feed-forward stage doubles the reflections by adding a
// louder, delayed copy. Eight stages yield up to 256 reflection times with eight delay reads per half-rate
// frame. Short all-passes spread each reflection without the long decay of a feedback reverb tank.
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

// Near-binary spacing distributes the combinations across TIME. The irregular spacing breaks up the time grid.
constexpr std::array kShares{0.006f, 0.011f, 0.020f, 0.038f, 0.073f, 0.134f, 0.257f, 0.461f};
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
        // Compute the RMS normalization at compile time. Power is in [1, 256].
        float rms = 1.0f;
        for (int i = 0; i < 8; ++i)
            rms = 0.5f * (rms + power / rms);
        table[step].mid = 0.25f / rms; // includes the input half-band's 0.5 normalization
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

APP_ALWAYS_INLINE Stereo diffuseFrame(Stereo in, Stereo old, Stereo& write) noexcept
{
    const Stereo out{old.l - kDiffusionGain * in.l, old.r + kDiffusionGain * in.r};
    write = {in.l + kDiffusionGain * out.l, in.r - kDiffusionGain * out.r};
    return out;
}

enum class Motion
{
    None,
    Shape,
    Time,
    TimeAndShape
};

struct Delay
{
    std::uint32_t offset = 0, mask = 0;
    std::uint32_t age = 0, targetAge = 0;
    float early = 0.0f, targetEarly = 0.0f;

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
#endif
    template <bool Moving, bool MidMoving = false, bool ToneMoving = Moving>
    void upsample(const Block& wet, float* l, float* r) noexcept;
    APP_NOINLINE void upsampleWithTransition(const Block& wet, float* l, float* r) noexcept;
    template <bool Rotate> void renderStage(Block& wet, Delay& delay, float fade, bool reshape, bool retiming) noexcept;
    template <bool Rotate, Motion Change, bool Starting>
    void reflect(Block& wet, const Delay& delay, float fade) noexcept;
    template <bool Starting> void diffuse(Block& wet, const Delay& delay) noexcept;
    APP_NOINLINE void renderTransitionStages(Block& wet) noexcept;

    std::array<Delay, kShares.size()> stages_{};
    std::array<Delay, kDiffusionMs.size()> diffusion_{};
    std::vector<Stereo> history_;
    std::uint32_t cursor_ = 0, valid_ = 0, maxAge_ = 0;
    int fadeBlock_ = 0, fadeBlocks_ = 1;
    std::size_t fadeStage_ = 0;
    int shapeBlocks_ = 0;
    float fadeStep_ = 1.0f, framesPerMs_ = 22.05f;
    float time_ = 0.375f, lastTime_ = -1.0f;
    float shape_ = 0.65f, lastShape_ = -1.0f;
    float tone_ = 0.64f, lastTone_ = -1.0f, toneCoef_ = 0.0f;
    float width_ = 0.85f, usedToneCoef_ = 0.0f;
    float midGain_ = 0.5f, usedMid_ = 0.5f, usedSide_ = 0.0f;
    std::array<AllPass, 3> inputPhases_{};
    std::array<AllPass, 2> outputPhases_{};
    float toneMaxHz_ = 0.0f, toneRateScale_ = 0.0f;
    Stereo toneState_{};
};

void ReverseReverb::prepare(double fs, int)
{
    framesPerMs_ = static_cast<float>(fs * 0.0005);
    toneMaxHz_ = framesPerMs_ * 440.0f;
    toneRateScale_ = -0.25f * std::numbers::pi_v<float> / (1000.0f * framesPerMs_);
    fadeBlocks_ = std::max(1, static_cast<int>(fs * 0.005 / base::kBlockFrames + 0.5));
    fadeStep_ = 1.0f / static_cast<float>(fadeBlocks_ * kWetFrames);
    std::uint32_t size = 0;
    maxAge_ = 0;
    for (std::size_t i = 0; i < stages_.size(); ++i)
    {
        const auto age = Delay::frames(kMaxMs * kShares[i], framesPerMs_);
        stages_[i].layout(size, age);
        maxAge_ = std::max(maxAge_, age);
    }
    for (std::size_t i = 0; i < diffusion_.size(); ++i)
    {
        auto& delay = diffusion_[i];
        delay.age = Delay::frames(kDiffusionMs[i], framesPerMs_);
        delay.layout(size, delay.age);
        maxAge_ = std::max(maxAge_, delay.age);
    }
    history_.resize(size); // rt-ok: prepare on the message thread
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
    shapeBlocks_ = 0;
    updateAges();
    if (shape_ != lastShape_)
        updateShape();
    for (auto& delay : stages_)
    {
        delay.age = delay.targetAge;
        delay.early = delay.targetEarly;
    }
    lastTone_ = -1.0f;
    usedMid_ = midGain_;
    usedSide_ = midGain_ * width_;
    inputPhases_ = {};
    outputPhases_ = {};
    toneState_ = {};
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

template <bool Rotate, Motion Change, bool Starting>
void ReverseReverb::reflect(Block& wet, const Delay& delay, float fade) noexcept
{
    Stereo* const ring = history_.data() + delay.offset;
    Stereo* const write = ring + (cursor_ & delay.mask);
    float early = delay.early;
    constexpr bool retime = Change == Motion::Time || Change == Motion::TimeAndShape;
    constexpr bool reshape = Change == Motion::Shape || Change == Motion::TimeAndShape;
    const float earlyStep = (delay.targetEarly - early) / kWetFrames;
#if APP_SIMD_NEON
    if constexpr (Change == Motion::None && ! Starting)
    {
        const auto start = (cursor_ - delay.age) & delay.mask;
        const auto size = delay.mask + 1;
        // A vector reads two frames before either write. The two distances also guard
        // against overlap across the circular edge.
        if (start + kWetFrames <= size && delay.age >= 2u && size - delay.age >= 2u)
        {
            const auto* read = ring + start;
            const auto gain = vdupq_n_f32(early);
            constexpr uint32x4_t negateRight{0u, 0x80000000u, 0u, 0x80000000u};
#if ! APP_SIMD_NEON_64
#pragma GCC unroll 2
#endif
            for (int i = 0; i < kWetFrames; i += 2)
            {
                const auto input = loadStereoPair(wet.data() + i);
                auto tap = vrev64q_f32(loadStereoPair(read + i));
                if constexpr (Rotate)
                    tap = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(tap), negateRight));
                storeStereoPair(write + i, input);
                storeStereoPair(wet.data() + i, vaddq_f32(vmulq_f32(gain, input), tap));
            }
            return;
        }
    }
#endif
    if constexpr (Starting)
    {
        const auto firstTapAge = retime ? std::min(delay.age, delay.targetAge) : delay.age;
        if (valid_ + kWetFrames <= firstTapAge)
        {
            for (std::uint32_t i = 0; i < wet.size(); ++i)
            {
                const Stereo in = wet[i];
                write[i] = in;
                wet[i] = {early * in.l, early * in.r};
                if constexpr (reshape)
                    early += earlyStep;
            }
            return;
        }
    }
    for (std::uint32_t i = 0; i < wet.size(); ++i)
    {
        const auto pos = cursor_ + i;
        const auto read = [&](std::uint32_t age) noexcept
        {
            if (Starting && valid_ + i < age)
                return Stereo{};
            return ring[(pos - age) & delay.mask];
        };
        Stereo tap = read(delay.age);
        if constexpr (retime)
        {
            const Stereo next = read(delay.targetAge);
            tap.l += fade * (next.l - tap.l);
            tap.r += fade * (next.r - tap.r);
            fade += fadeStep_;
        }
        const Stereo in = wet[i];
        write[i] = in;
        wet[i] = {early * in.l + tap.r, early * in.r + (Rotate ? -tap.l : tap.l)};
        if constexpr (reshape)
            early += earlyStep;
    }
}

template <bool Rotate>
void ReverseReverb::renderStage(Block& wet, Delay& delay, float fade, bool reshape, bool retiming) noexcept
{
    if (retiming && delay.age != delay.targetAge)
    {
        const bool ready = valid_ >= std::max(delay.age, delay.targetAge);
        if (reshape)
        {
            if (ready)
                reflect<Rotate, Motion::TimeAndShape, false>(wet, delay, fade);
            else
                reflect<Rotate, Motion::TimeAndShape, true>(wet, delay, fade);
        }
        else if (ready)
            reflect<Rotate, Motion::Time, false>(wet, delay, fade);
        else
            reflect<Rotate, Motion::Time, true>(wet, delay, fade);
    }
    else if (reshape)
    {
        if (valid_ >= delay.age)
            reflect<Rotate, Motion::Shape, false>(wet, delay, fade);
        else
            reflect<Rotate, Motion::Shape, true>(wet, delay, fade);
    }
    else if (valid_ >= delay.age)
        reflect<Rotate, Motion::None, false>(wet, delay, fade);
    else
        reflect<Rotate, Motion::None, true>(wet, delay, fade);
    if (reshape)
        delay.early = delay.targetEarly;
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
        const auto other = vrev64_f32(state);
        const auto mid = vmul_f32(midGain, vadd_f32(state, other));
        const auto side = vmul_f32(sideGainPacked, vsub_f32(state, other));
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
#else
    for (int i = 0; i < kWetFrames; ++i)
    {
        filtered.l += tone * (wet[i].l - filtered.l);
        filtered.r += tone * (wet[i].r - filtered.r);
        const float mid = midScale * (filtered.l + filtered.r);
        const float side = sideScale * (filtered.l - filtered.r);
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
}

// Keep the startup and parameter transition loops out of the steady block's instruction path.
void ReverseReverb::renderTransitionStages(Block& wet) noexcept
{
    // Crossfade one pair's tap ages at a time to preserve the wash during TIME sweeps. A SHAPE
    // update ramps the swaps in one block and the rotations in the next to spread out the work.
    const float fade = static_cast<float>((fadeBlock_ - 1) * kWetFrames) * fadeStep_;
    const bool shapeSwaps = (cursor_ & kWetFrames) == 0;
    for (std::size_t i = 0; i < stages_.size(); i += 2)
    {
        const bool retiming = fadeBlock_ != 0 && i == fadeStage_;
        auto& swap = stages_[i];
        auto& rotate = stages_[i + 1];
        renderStage<false>(wet, swap, fade, shapeSwaps && swap.early != swap.targetEarly, retiming);
        renderStage<true>(wet, rotate, fade, ! shapeSwaps && rotate.early != rotate.targetEarly, retiming);
    }
    if (shapeBlocks_ != 0)
        --shapeBlocks_;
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
    if (shape_ != lastShape_)
    {
        updateShape();
        shapeBlocks_ = 2;
    }
    if (tone_ != lastTone_)
    {
        const float hz = std::min(1100.0f + 6700.0f * tone_ * tone_, toneMaxHz_);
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
    if (valid_ >= diffusion_.back().age)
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

    // Alternate swaps and rotations to break the common stereo mode that reinforces narrow bands.
    if (fadeBlock_ == 0 && shapeBlocks_ == 0 && valid_ >= stages_.back().age)
    {
        for (std::size_t i = 0; i < stages_.size(); i += 2)
        {
            reflect<false, Motion::None, false>(wet, stages_[i], 0.0f);
            reflect<true, Motion::None, false>(wet, stages_[i + 1], 0.0f);
        }
    }
    else
        renderTransitionStages(wet);

    if (fadeBlock_ != 0 && ++fadeBlock_ > fadeBlocks_)
    {
        stages_[fadeStage_].age = stages_[fadeStage_].targetAge;
        stages_[fadeStage_ + 1].age = stages_[fadeStage_ + 1].targetAge;
        fadeStage_ += 2;
        fadeBlock_ = fadeStage_ < stages_.size() ? 1 : 0;
    }
    cursor_ += kWetFrames;
    valid_ = std::min(maxAge_, valid_ + kWetFrames);
    if (usedMid_ != midGain_ || usedToneCoef_ != toneCoef_ || usedSide_ != midGain_ * width_)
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
