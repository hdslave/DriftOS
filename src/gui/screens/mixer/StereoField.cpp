#include "gui/screens/mixer/StereoField.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace gui::screens
{
namespace
{
constexpr float kPerRadian = 180.0f / 3.14159265f;
constexpr int kBell = 11; // directions either side of the bell's top
// exp(−d² / (2 · 3²)) at d = 0 … 11 degrees.
constexpr std::array<float, kBell + 1> kWeights {1.0f, 0.94595947f, 0.80073740f, 0.60653066f, 0.41111229f,
                                                 0.24935221f, 0.13533528f, 0.06572853f, 0.02856550f, 0.01110900f,
                                                 0.00386592f, 0.00120386f};
// 10 log10(x) for an ordinary x > 0, to 0.0001 dB (as directionOf, without the library's call, slow on the unit).
float decibels(float x) noexcept
{
    const auto bits = std::bit_cast<std::uint32_t>(x);
    auto exponent = static_cast<int>(bits >> 23) - 127;
    float m = std::bit_cast<float>((bits & 0x007FFFFFu) | 0x3F800000u); // 1 … 2
    if (m > 1.41421356f)
    {
        m *= 0.5f;
        ++exponent;
    }
    const float y = (m - 1.0f) / (m + 1.0f), q = y * y;
    const float ln = 2.0f * y * (1.0f + q * (0.33333333f + q * (0.2f + q * 0.14285714f)));
    return 3.01029996f * static_cast<float>(exponent) + 4.34294482f * ln;
}
std::size_t wrapped(int i) noexcept
{
    constexpr int n = StereoField::kDirections;
    return static_cast<std::size_t>(i < 0 ? i + n : i >= n ? i - n : i);
}
} // namespace

float StereoField::directionOf(float side, float mid) noexcept
{
    const float across = std::abs(side), more = std::max({across, mid, 1e-9f});
    const float t = std::min(across, mid) / more, q = t * t;
    const float turn =
        t * (0.9998660f + q * (-0.3302995f + q * (0.1801410f + q * (-0.0851330f + q * 0.0208351f)))) * kPerRadian;
    const float from = across > mid ? 90.0f - turn : turn;
    return side < 0.0f ? -from : from;
}

void StereoField::clear() noexcept
{
    held_ = filled();
    heldFor_ = {};
}

float StereoField::at(const Curve& c, float degrees) noexcept
{
    const float u = std::clamp(degrees, -90.0f, 90.0f) + 90.0f;
    const int i = static_cast<int>(u);
    const float a = c[wrapped(i)], b = c[wrapped(i + 1)];
    return a + (b - a) * (u - static_cast<float>(i));
}

void StereoField::step(const StereoImageView& v, double nowMs, float holdSeconds) noexcept
{
    const double elapsed = std::clamp(nowMs - lastMs_, 0.0, kGoneMs) * 0.001;
    if (nowMs == lastMs_)
        return; // the same frame again
    lastMs_ = nowMs;
    fresh_ = {};
    reach_ = 0.0f;
    if (v.pointTotal < total_) // another view
        total_ = 0;
    const auto capacity = static_cast<std::uint32_t>(std::max(v.pointCapacity, 0));
    const std::uint32_t count = v.points != nullptr ? std::min(v.pointTotal - total_, capacity) : 0;
    total_ = v.pointTotal;
    double seconds = 0.0; // of signal
    if (count > 0)
    {
        pointsAtMs_ = nowMs;
        const std::uint32_t first = (v.pointTotal - count) % capacity, run = std::min(count, capacity - first);
        fresh_[0] = {v.points + first, run};
        fresh_[1] = {v.points, count - run};
        std::array<float, kDirections> sum {};
        const float full = 0.5f / std::max(v.pointFull, 1.0f);
        for (const auto& part : fresh_)
            for (const auto& p : part)
            {
                const auto l = static_cast<float>(p.l) * full, r = static_cast<float>(p.r) * full;
                float side = r - l, mid = l + r;
                reach_ = std::max({reach_, std::abs(side), std::abs(mid)});
                const float energy = side * side + mid * mid; // (L² + R²) / 2
                if (energy <= 1e-12f)
                    continue;
                if (mid < 0.0f)
                {
                    mid = -mid;
                    side = -side;
                }
                // Shared by the two directions it lies between.
                const float u = std::clamp(directionOf(side, mid) + 90.0f, 0.0f, 180.0f);
                const int d = static_cast<int>(u);
                const float part1 = u - static_cast<float>(d);
                sum[wrapped(d)] += energy * (1.0f - part1);
                sum[wrapped(d + 1)] += energy * part1;
            }
        seconds = static_cast<double>(count) / static_cast<double>(std::max(v.pointsPerSecond, 1.0f));
        const auto keep = static_cast<float>(std::exp(-seconds / kSeconds));
        const float take = (1.0f - keep) / static_cast<float>(count);
        for (std::size_t i = 0; i < energy_.size(); ++i)
            energy_[i] = energy_[i] * keep + sum[i] * take;
    }
    else if (nowMs - pointsAtMs_ > kGoneMs)
    {
        seconds = elapsed;
        const auto keep = static_cast<float>(std::exp(-seconds / kSeconds));
        for (auto& e : energy_)
            e *= keep;
    }
    if (seconds <= 0.0)
        return;
    const auto fall = static_cast<float>(kFallDbPerSecond * seconds);
    // Extend both ends of the circle once so every bell reads a contiguous neighbourhood.
    std::array<float, kDirections + 2 * kBell> padded;
    std::copy_n(energy_.end() - kBell, kBell, padded.begin());
    std::copy(energy_.begin(), energy_.end(), padded.begin() + kBell);
    std::copy_n(energy_.begin(), kBell, padded.end() - kBell);
    moving_ = false;
    for (int i = 0; i < kDirections; ++i)
    {
        const auto at = static_cast<std::size_t>(i);
        const auto* centre = padded.data() + i + kBell;
        float e = *centre;
        for (int d = 1; d <= kBell; ++d)
            e += kWeights[static_cast<std::size_t>(d)] * (centre[-d] + centre[d]);
        const float db = e > 1e-12f ? decibels(e) : kFloorDb;
        level_[at] = db;
        if (db >= held_[at])
        {
            held_[at] = db;
            heldFor_[at] = 0.0f;
        }
        else if (holdSeconds > 0.0f)
        {
            heldFor_[at] += static_cast<float>(seconds);
            if (heldFor_[at] > holdSeconds)
                held_[at] = std::max(db, held_[at] - fall);
        }
        moving_ = moving_ || db > kFloorDb || (holdSeconds > 0.0f && held_[at] > kFloorDb);
    }
}
} // namespace gui::screens
