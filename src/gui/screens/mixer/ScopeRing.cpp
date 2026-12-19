#include "gui/screens/mixer/ScopeRing.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
namespace
{
constexpr float kDot = 1.0f; // pixels from dot to dot along the beam
constexpr int kMostSteps = 24;

std::uint32_t part(float f) noexcept
{
    return static_cast<std::uint32_t>(std::clamp(f, 0.0f, 1.0f) * 256.0f + 0.5f);
}
// How much of a pixel `d` pixels from the middle of a line a pixel wide is covered.
float cover(float d) noexcept
{
    return std::clamp(1.0f - std::abs(d), 0.0f, 1.0f);
}
} // namespace

void ScopeRing::setup(const Inks& inks, float scale)
{
    scale = std::clamp(scale, 0.25f, 1.0f);
    if (scale == scale_ && inks == inks_)
        return;
    if (scale != scale_)
        glow_.resize(static_cast<int>(std::lround(kSide * scale)), true);
    scale_ = scale;
    inks_ = inks;
    const int side = glow_.side();
    const float c = 0.5f * static_cast<float>(side), radius = kReach * c;
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
        {
            const float dx = static_cast<float>(x) + 0.5f - c, dy = static_cast<float>(y) + 0.5f - c;
            const float out = std::max(std::abs(dx), std::abs(dy));
            const float axis = std::min(std::abs(dx), std::abs(dy)), circle = std::sqrt(dx * dx + dy * dy) - radius;
            const float grid = std::max({0.55f * cover(out - (c - 0.5f)), 0.45f * cover(axis), 0.45f * cover(circle)});
            glow_.ground(x, y) = blendedPixel(inks_.face | 0xFF000000u, inks_.grid, part(grid));
        }
    glow_.settle(inks_.light, inks_.face | 0xFF000000u, inks_.beam | 0xFF000000u);
}

ScopeRing::Peaks ScopeRing::take(const ScopeView& v) noexcept
{
    count_ = 0;
    if (v.capacity <= 0 || v.traces[0].samples == nullptr || v.traces[1].samples == nullptr)
        return {};
    const auto most = static_cast<std::uint64_t>(std::min(kMostSamples, v.capacity / 2));
    if (next_ > v.total) // another view
        next_ = 0;
    next_ = std::max({next_, v.first + 1, v.total > most ? v.total - most : 0}); // the curve needs one before it
    if (v.total < next_ + 3)
        return {};
    count_ = static_cast<int>(v.total - 2 - next_); // … and two after it
    const auto mask = static_cast<std::uint32_t>(v.capacity) - 1u;
    Peaks p;
    for (int i = 0; i < count_; ++i)
    {
        const auto at = (static_cast<std::uint32_t>(next_) + static_cast<std::uint32_t>(i)) & mask;
        p.x = std::max(p.x, std::abs(v.traces[0].samples[at]));
        p.y = std::max(p.y, std::abs(v.traces[1].samples[at]));
    }
    return p;
}

void ScopeRing::draw(const ScopeView& v, Peaks gain, float seconds, float trailSeconds) noexcept
{
    if (glow_.side() == 0)
        return;
    glow_.fade(seconds, trailSeconds);
    const float c = 0.5f * static_cast<float>(glow_.side());
    const auto mask = static_cast<std::uint32_t>(v.capacity) - 1u;
    const float light = 6500.0f * std::pow(std::clamp(0.5f / trailSeconds, 0.1f, 4.0f), 0.6f);
    int dots = 0;
    for (int i = count_ - 1; i >= 0 && dots < kMostDots; --i) // the newest first, as far as the dots go
    {
        const auto n = static_cast<std::uint32_t>(next_) + static_cast<std::uint32_t>(i);
        float a[2], b[2], p[2], q[2], r[2]; // the samples at either end, and the cubic from a to b
        for (int t = 0; t < 2; ++t)
        {
            const float* x = v.traces[static_cast<std::size_t>(t)].samples;
            const float k = (t == 0 ? gain.x : -gain.y) * c; // up is less
            const float before = x[(n - 1) & mask] * k, after = x[(n + 2) & mask] * k;
            a[t] = x[n & mask] * k;
            b[t] = x[(n + 1) & mask] * k;
            p[t] = 0.5f * (b[t] - before);
            q[t] = 0.5f * (2 * before - 5 * a[t] + 4 * b[t] - after);
            r[t] = 0.5f * (3 * (a[t] - b[t]) + after - before);
        }
        const float dx = b[0] - a[0], dy = b[1] - a[1], way = std::sqrt(dx * dx + dy * dy);
        if (way < 0.01f) // it rests: no light, or silence would burn a spot
            continue;
        const int steps = std::clamp(static_cast<int>(way / kDot) + 1, 1, kMostSteps);
        const float each = light * std::min(way / (kDot * static_cast<float>(steps)), 1.0f),
                    step = 1.0f / static_cast<float>(steps);
        for (int s = 0; s < steps; ++s)
        {
            const float t = static_cast<float>(s) * step;
            glow_.add(c - 0.5f + a[0] + t * (p[0] + t * (q[0] + t * r[0])),
                      c - 0.5f + a[1] + t * (p[1] + t * (q[1] + t * r[1])), each);
        }
        dots += steps;
    }
    next_ += static_cast<std::uint64_t>(count_);
    count_ = 0;
    glow_.render();
}
} // namespace gui::screens
