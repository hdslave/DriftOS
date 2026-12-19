#include "engine/mix/StereoImage.h"

#include "base/Limits.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace engine::mix
{
namespace
{
using base::simd::F32x4;
constexpr float kWholeFloor = 1e-6f, kBandFloor = 1e-7f; // mean squares: −60 and −70 dBFS RMS

struct Biquad
{
    double b0 = 1, b1 = 0, a1 = 0, a2 = 0;
};
// Second-order Butterworth; two in a row are the 24 dB / octave Linkwitz–Riley section.
Biquad butterworth(double hz, double fs, bool high) noexcept
{
    const double w = 2.0 * std::numbers::pi * std::min(hz, 0.45 * fs) / fs, c = std::cos(w);
    const double alpha = std::sin(w) / std::numbers::sqrt2, a0 = 1.0 + alpha;
    const double edge = high ? 1.0 + c : 1.0 - c;
    return {0.5 * edge / a0, (high ? -edge : edge) / a0, -2.0 * c / a0, (1.0 - alpha) / a0};
}
F32x4 pairs(double a, double b) noexcept
{
    const auto x = static_cast<float>(a), y = static_cast<float>(b);
    return F32x4::set(x, x, y, y);
}
std::int16_t packed(float v) noexcept
{
    return static_cast<std::int16_t>(std::clamp(v, -1.99f, 1.99f) * StereoImage::kPointFull);
}
} // namespace

float stereoWidth(float mid, float side) noexcept
{
    const float sum = mid + side;
    return sum > 0.0f ? 200.0f * side / sum : 0.0f;
}
float monoChangeDb(float mid, float side) noexcept
{
    const float all = mid * mid + side * side;
    return all <= 0.0f ? 0.0f : 10.0f * std::log10(std::max(mid * mid / all, 1e-10f));
}

void StereoImage::prepare(double sampleRate) noexcept // rt-ok: message thread
{
    const double fs = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    settleFrames_ = static_cast<int>(std::lround(fs * kSettleSeconds));
    perFrame_ = static_cast<float>(1.0 / (kSeconds * fs));
    alphaBlock_ = 1.0f - std::exp(-perFrame_ * static_cast<float>(base::kBlockFrames));
    // Band k: above edge k − 1 and below edge k; the outermost two take their one edge twice.
    const auto edge = [](int k) { return static_cast<double>(StereoImageFeed::kBandEdgesHz[k]); };
    const auto stage = [&](int band, int s) {
        if (band == 0)
            return butterworth(edge(0), fs, false);
        if (band == kBands - 1)
            return butterworth(edge(kBands - 2), fs, true);
        return s == 0 ? butterworth(edge(band - 1), fs, true) : butterworth(edge(band), fs, false);
    };
    for (int q = 0; q < kBands / 2; ++q)
        for (int s = 0; s < 2; ++s)
        {
            const auto a = stage(2 * q, s), b = stage(2 * q + 1, s);
            auto& f = filters_[static_cast<std::size_t>(q)][static_cast<std::size_t>(s)];
            f.b0 = pairs(a.b0, b.b0);
            f.b1 = pairs(a.b1, b.b1);
            f.a1 = pairs(a.a1, b.a1);
            f.a2 = pairs(a.a2, b.a2);
        }
    active_ = false;
    points_.releaseOwnership(); // another audio thread may follow
    clearProgram();
    start();
}

void StereoImage::start() noexcept
{
    for (auto& q : filters_)
        for (auto& s : q)
            s.s1 = s.s2 = F32x4::zero();
    sums_ = {};
    settled_ = 0;
    phase_ = 0;
}

void StereoImage::setActive(bool on) noexcept
{
    if (on && ! active_)
        start();
    active_ = on;
}

void StereoImage::setTap(int tap) noexcept
{
    if (tap == tap_)
        return;
    tap_ = tap;
    restart();
}

void StereoImage::restart() noexcept
{
    start();
    clearProgram();
}

void StereoImage::clearProgram() noexcept
{
    settled_ = 0;
    programValid_ = false;
    correlationMin_ = 1.0f;
    widthMax_ = 0.0f;
    monoWorstDb_ = 0.0f;
}

void StereoImage::process(const float* l, const float* r, int frames, bool counts, bool emitPoints) noexcept
{
    if (! active_ || frames <= 0 || frames > base::kBlockFrames || l == nullptr || r == nullptr)
        return;
    std::array<Sums, kSignals> block {};
    // Run the two band pairs side by side. Each stage has b2 == b0, so its outer taps share a product.
    const auto filter = [](Stage& f, F32x4 x) {
        const auto edge = f.b0 * x;
        const auto y = edge + f.s1;
        f.s1 = f.b1 * x - f.a1 * y + f.s2;
        f.s2 = edge - f.a2 * y;
        return y;
    };
    auto filters = filters_;
    auto full = F32x4::zero();
    std::array<F32x4, kBands / 2> squares {}, products {};
    for (int i = 0; i < frames; ++i)
    {
        const auto x = F32x4::set(l[i], r[i], l[i], r[i]);
        // LL, RR and LR in sample order, including on a short block.
        full = full + x * F32x4::set(l[i], r[i], r[i], l[i]);
        for (std::size_t q = 0; q < filters.size(); ++q)
        {
            const auto y = filter(filters[q][0], x);
            const auto z = filter(filters[q][1], y);
            squares[q] = squares[q] + z * z;
            products[q] = products[q] + z * swapPairs(z);
        }
    }
    block[0] = {full.lane(0), full.lane(1), full.lane(2)};
    filters_ = filters;
    for (std::size_t q = 0; q < filters.size(); ++q)
    {
        block[1 + 2 * q] = {squares[q].lane(0), squares[q].lane(1), products[q].lane(0)};
        block[2 + 2 * q] = {squares[q].lane(2), squares[q].lane(3), products[q].lane(2)};
    }
    const float alpha =
        frames == base::kBlockFrames ? alphaBlock_ : 1.0f - std::exp(-perFrame_ * static_cast<float>(frames));
    const float scale = 1.0f / static_cast<float>(frames);
    for (std::size_t s = 0; s < block.size(); ++s)
    {
        auto& m = sums_[s];
        m.ll += alpha * (block[s].ll * scale - m.ll);
        m.rr += alpha * (block[s].rr * scale - m.rr);
        m.lr += alpha * (block[s].lr * scale - m.lr);
    }
    // PHASE needs only the measurements. Keep the same sampling grid even across omitted pictures.
    if (emitPoints)
        for (int i = phase_; i < frames; i += kPointFrames)
            points_.push({packed(l[i]), packed(r[i])});
    phase_ = (phase_ + kPointFrames - frames % kPointFrames) % kPointFrames;
    settled_ = counts ? std::min(settled_ + frames, settleFrames_) : 0;
    if (settled_ == settleFrames_)
        program();
}

float StereoImage::correlationOf(int s, float floor, bool& valid) const noexcept
{
    const auto& m = sums_[static_cast<std::size_t>(s)];
    valid = m.ll > floor && m.rr > floor;
    return valid ? std::clamp(m.lr / std::sqrt(m.ll * m.rr), -1.0f, 1.0f) : 0.0f;
}

void StereoImage::program() noexcept
{
    bool valid = false;
    const float c = correlationOf(0, kWholeFloor, valid);
    if (! valid)
        return;
    const float mid = midOf(), side = sideOf();
    programValid_ = true;
    correlationMin_ = std::min(correlationMin_, c);
    widthMax_ = std::max(widthMax_, stereoWidth(mid, side));
    monoWorstDb_ = std::min(monoWorstDb_, monoChangeDb(mid, side));
}
float StereoImage::midOf() const noexcept
{
    const auto& w = sums_[0];
    return std::sqrt(std::max(0.5f * (w.ll + w.rr) + w.lr, 0.0f));
}
float StereoImage::sideOf() const noexcept
{
    const auto& w = sums_[0];
    return std::sqrt(std::max(0.5f * (w.ll + w.rr) - w.lr, 0.0f));
}

void StereoImage::publish(StereoImageFeed& f) const noexcept
{
    f.active = active_;
    f.tap = static_cast<std::uint8_t>(tap_);
    f.valid = 0;
    for (int s = 0; s < kSignals; ++s)
    {
        bool valid = false;
        f.correlation[s] = correlationOf(s, s == 0 ? kWholeFloor : kBandFloor, valid);
        f.valid = static_cast<std::uint8_t>(f.valid | (valid ? 1u << s : 0u));
        const auto& m = sums_[static_cast<std::size_t>(s)];
        f.level[s] = std::sqrt(0.5f * (m.ll + m.rr));
    }
    f.left = std::sqrt(sums_[0].ll);
    f.right = std::sqrt(sums_[0].rr);
    f.mid = midOf();
    f.side = sideOf();
    f.programValid = programValid_;
    f.correlationMin = correlationMin_;
    f.widthMax = widthMax_;
    f.monoWorstDb = monoWorstDb_;
}
} // namespace engine::mix
