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
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
};
// Second-order Butterworth; two in a row are the 24 dB / octave Linkwitz–Riley section.
Biquad butterworth(double hz, double fs, bool high) noexcept
{
    const double w = 2.0 * std::numbers::pi * std::min(hz, 0.45 * fs) / fs, c = std::cos(w);
    const double alpha = std::sin(w) / std::numbers::sqrt2, a0 = 1.0 + alpha;
    const double edge = high ? 1.0 + c : 1.0 - c;
    return {0.5 * edge / a0, (high ? -edge : edge) / a0, 0.5 * edge / a0, -2.0 * c / a0, (1.0 - alpha) / a0};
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
            f.b2 = pairs(a.b2, b.b2);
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
    std::array<float, 4 * static_cast<std::size_t>(base::kBlockFrames)> both; // {L R L R} a frame: two bands at once
    for (int i = 0; i < frames; ++i)
    {
        const auto at = 4 * static_cast<std::size_t>(i);
        both[at] = both[at + 2] = l[i];
        both[at + 1] = both[at + 3] = r[i];
        block[0].ll += l[i] * l[i];
        block[0].rr += r[i] * r[i];
        block[0].lr += l[i] * r[i];
    }
    for (int q = 0; q < kBands / 2; ++q)
    {
        auto f = filters_[static_cast<std::size_t>(q)][0], g = filters_[static_cast<std::size_t>(q)][1];
        auto squares = F32x4::zero(), products = F32x4::zero();
        for (int i = 0; i < frames; ++i)
        {
            const auto x = F32x4::load(both.data() + 4 * i);
            const auto y = f.b0 * x + f.s1;
            f.s1 = f.b1 * x - f.a1 * y + f.s2;
            f.s2 = f.b2 * x - f.a2 * y;
            const auto z = g.b0 * y + g.s1;
            g.s1 = g.b1 * y - g.a1 * z + g.s2;
            g.s2 = g.b2 * y - g.a2 * z;
            squares = squares + z * z;
            products = products + z * swapPairs(z);
        }
        filters_[static_cast<std::size_t>(q)][0] = f;
        filters_[static_cast<std::size_t>(q)][1] = g;
        float s[4], p[4];
        squares.store(s);
        products.store(p);
        block[static_cast<std::size_t>(1 + 2 * q)] = {s[0], s[1], p[0]};
        block[static_cast<std::size_t>(2 + 2 * q)] = {s[2], s[3], p[2]};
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
