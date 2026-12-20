#include "dsp/MeterAnalysis.h"

#include "base/simd/F32x4.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace dsp
{
namespace
{
// At the limits a tone can land just outside the band due to the window's mirror lobe
// at low frequencies or float rounding (one step at 20 kHz is about 0.002 Hz).
constexpr float kEdgeHz = 0.002f;

float decibels(float power) noexcept
{
    return 10.0f * std::log10(std::max(power, 1e-12f));
}
} // namespace

MeterAnalysis::MeterAnalysis(double rate) : binHz_(static_cast<float>(rate / kSize))
{
    fft_.prepare(kSize);
    // Squared Hann, coherent gain 3/8. Scale a sine's positive-frequency component to its peak amplitude.
    for (std::size_t i = 0; i < window_.size(); ++i)
    {
        const double w = 1.0 - std::cos(2 * std::numbers::pi * static_cast<double>(i) / kSize);
        window_[i] = static_cast<float>(w * w * (4.0 / (3.0 * kSize)));
    }
}

MeterAnalysis::Partial MeterAnalysis::partial(int bin) const noexcept
{
    // For a squared Hann, the adjacent lobe samples relative to the centre are (2 ± d)/(3 ∓ d).
    // Solve for the fractional bin, then undo the window's attenuation there.
    const auto* p = power_.data() + bin;
    const float l = std::sqrt(p[-1]), m = std::sqrt(p[0]), r = std::sqrt(p[1]);
    const float d = 3 * (r - l) / (l + 2 * m + r);
    const float x = std::numbers::pi_v<float> * d;
    const float gain = std::abs(x) < 0.0001f ? 1.0f : x * (1 - d * d) * (1 - d * d / 4) / std::sin(x);
    return {(static_cast<float>(bin) + d) * binHz_, p[0] * gain * gain};
}

float MeterAnalysis::fundamental(Partial strongest, float total) const noexcept
{
    // Reject quiet input and broadband energy before looking for harmonics. A squared Hann spreads
    // a sinusoid's power over 35/18 bins. Keep the strongest partial's frequency precision even on bass.
    if (strongest.power < 1e-8f || strongest.power < 0.04f * total)
        return 0;
    float chosen = 0, best = 0;
    for (int divisor = 1; divisor <= 12; ++divisor)
    {
        const float hz = strongest.hz / static_cast<float>(divisor);
        if (hz < 25 - kEdgeHz)
            break;
        if (hz > 4200 + kEdgeHz)
            continue;
        float matched = 0;
        bool root = false, second = false, third = false;
        for (int h = 1; h <= 24; ++h)
        {
            if (h == 4 && ! root && ! (second && third))
                break; // no higher partial can establish this candidate
            const float want = hz * static_cast<float>(h);
            const int centre = static_cast<int>(std::lround(want / binHz_));
            if (centre < 3 || centre >= kSize / 2 - 1)
                break;
            const auto* p = power_.data() + centre;
            const int offset = p[-1] > p[0] ? -1 : p[1] > p[0] ? 1 : 0;
            p += offset;
            if (*p < 0.0004f * strongest.power || *p < p[-1] || *p < p[1])
                continue;
            const auto tone = partial(centre + offset);
            if (std::abs(tone.hz - want) > std::max(0.12f * binHz_, 0.002f * want))
                continue;
            matched += tone.power;
            // A weak spur (e.g. an alias on a bright square wave) should not suggest an octave below.
            if (h == 1)
                root = tone.power >= 0.008f * strongest.power;
            if (h == 2)
                second = tone.power >= 0.02f * strongest.power;
            if (h == 3)
                third = tone.power >= 0.02f * strongest.power;
        }
        // Do not explain a chord as a very low note. A missing root needs both the second and third.
        // Prefer the shorter period unless a longer one accounts for additional energy.
        if ((root || (second && third)) && matched > best + 0.006f * strongest.power)
        {
            chosen = std::clamp(hz, 25.0f, 4200.0f);
            best = matched;
        }
    }
    return best * (35.0f / 18) >= 0.80f * total ? chosen : 0.0f;
}

MeterAnalysis::Reading MeterAnalysis::measure(Samples left, Samples right) noexcept
{
    const auto constant = [](Samples x) {
        return std::all_of(x.begin(), x.end(), [first = x.front()](float v) { return v == first; });
    };
    silent_ = constant(left) && constant(right);
    if (silent_)
        return {};
    // One complex transform of L+iR. Summing the mirrored bins cancels the cross terms, including
    // for equal and opposite channels. DC and its two window neighbours are outside the search.
    using base::simd::F32x4;
    for (std::size_t i = 0; i < window_.size(); i += 4)
    {
        const auto w = F32x4::load(window_.data() + i);
        (F32x4::load(left.data() + i) * w).store(re_.data() + i);
        (F32x4::load(right.data() + i) * w).store(im_.data() + i);
    }
    fft_.forward(re_.data(), im_.data());
    const auto norm = [this](std::size_t i) {
        const auto re = F32x4::load(re_.data() + i), im = F32x4::load(im_.data() + i);
        return re * re + im * im;
    };
    auto sum = F32x4::zero();
    for (std::size_t i = 1; i < power_.size(); i += 4)
    {
        // The mirror of bins i…i+3 runs backwards, including Nyquist in the final group.
        const auto mirror = swapHalves(swapPairs(norm(kSize - i - 3)));
        const auto power = (norm(i) + mirror) * 0.25f;
        const auto clean = select(lessEqual(power, F32x4::splat(std::numeric_limits<float>::max())),
                                  power, F32x4::zero());
        clean.store(power_.data() + i);
        if (i > 1)
            sum = sum + clean;
    }
    // Ignore the windowed DC lobe without subtracting a potentially large DC value from the total.
    const float total = horizontalSum(sum) + power_[3] + power_[4];
    Partial strongest;
    int bin = 0;
    for (int k = 3; k < kSize / 2; ++k)
    {
        const auto* p = power_.data() + k;
        if (*p < 0.8f * strongest.power || *p <= 1e-12f || *p <= p[-1] || *p < p[1])
            continue;
        const auto tone = partial(k);
        if (tone.hz >= 20 - kEdgeHz && tone.hz <= 20000 + kEdgeHz && tone.power > strongest.power)
        {
            strongest = {std::clamp(tone.hz, 20.0f, 20000.0f), tone.power};
            bin = k;
        }
    }
    Reading result {strongest.hz, decibels(strongest.power), fundamental(strongest, total)};
    if (result.pitchHz > 0)
    {
        // Unpack L and R for this bin. Prefer the left unless the right is clearly stronger, so
        // near-equal channels do not alternate. At the window centre odd bins have turned half a cycle.
        const auto i = static_cast<std::size_t>(bin), j = kSize - i;
        const float lr = re_[i] + re_[j], li = im_[i] - im_[j];
        const float rr = im_[i] + im_[j], ri = re_[j] - re_[i];
        result.right = rr * rr + ri * ri > 2 * (lr * lr + li * li);
        const float angle = result.right ? std::atan2(ri, rr) : std::atan2(li, lr);
        result.phase = angle / (2 * std::numbers::pi_v<float>) + (bin % 2 ? 0.5f : 0.0f);
    }
    return result;
}

void MeterAnalysis::spectrum(std::span<float> db, float lowHz, float highHz) const noexcept
{
    if (db.size() < 2 || lowHz <= 0 || highHz <= lowHz)
        return;
    if (silent_)
    {
        std::fill(db.begin(), db.end(), -120.0f);
        return;
    }
    const float step = std::pow(highHz / lowHz, 1.0f / static_cast<float>(db.size() - 1));
    const float half = std::sqrt(step);
    float centre = lowHz / binHz_;
    for (auto& value : db)
    {
        const int index = static_cast<int>(centre);
        float power = 0;
        if (index >= 3 && index < kSize / 2)
        {
            const auto* p = power_.data() + index;
            power = std::lerp(p[0], p[1], centre - static_cast<float>(index));
            const int end = std::min(kSize / 2, static_cast<int>(centre * half));
            for (int i = static_cast<int>(std::ceil(centre / half)); i <= end; ++i)
                power = std::max(power, power_[static_cast<std::size_t>(i)]);
        }
        value = decibels(power);
        centre *= step;
    }
}
} // namespace dsp
