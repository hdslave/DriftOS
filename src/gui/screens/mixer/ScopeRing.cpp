#include "gui/screens/mixer/ScopeRing.h"

#include "base/Limits.h"
#include "gui/screens/mixer/ScopePeak.h"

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
    if (scale != scale_ || inks.xy != inks_.xy)
    {
        glow_.resize(static_cast<int>(std::lround((inks.xy ? kArtSide : kSide) * scale)), true);
        next_ = 0;
    }
    scale_ = scale;
    inks_ = inks;
    const int side = glow_.side();
    const float c = 0.5f * static_cast<float>(side), radius = kReach * c;
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
        {
            if (inks.xy)
            {
                glow_.ground(x, y) = inks_.face | 0xFF000000u;
                continue;
            }
            const float dx = static_cast<float>(x) + 0.5f - c, dy = static_cast<float>(y) + 0.5f - c;
            const float out = std::max(std::abs(dx), std::abs(dy));
            const float axis = std::min(std::abs(dx), std::abs(dy)), circle = std::sqrt(dx * dx + dy * dy) - radius;
            const float grid = std::max({0.55f * cover(out - (c - 0.5f)), 0.45f * cover(axis), 0.45f * cover(circle)});
            glow_.ground(x, y) = blendedPixel(inks_.face | 0xFF000000u, inks_.grid, part(grid));
        }
    glow_.settle(inks_.light, inks_.face | 0xFF000000u, inks_.beam | 0xFF000000u);
}

ScopeRing::Peaks ScopeRing::take(const ScopeView& v, float trailSeconds) noexcept
{
    count_ = 0;
    if (v.capacity <= 0 || v.traces[0].samples == nullptr || v.traces[1].samples == nullptr)
        return {};
    // A stall or a held view change must not repaint a long backlog on a short trail. Audio arrives in blocks of
    // base::kBlockFrames, so one display frame's worth can exceed rate * trail by part of a block; keep a block of
    // slack so the newest window never skips those samples.
    const int limit = std::min(kMostSamples, v.capacity / 2);
    const double frames = v.rate * static_cast<double>(trailSeconds) + 2.0 + base::kBlockFrames;
    const auto most = static_cast<std::uint64_t>(std::clamp(frames, 0.0, static_cast<double>(limit)));
    if (next_ > v.total) // another view
        next_ = 0;
    next_ = std::max({next_, v.first + 1, v.total > most ? v.total - most : 0}); // the curve needs one before it
    if (v.total < next_ + 3)
        return {};
    count_ = static_cast<int>(v.total - 2 - next_); // … and two after it
    const auto mask = static_cast<std::uint32_t>(v.capacity) - 1u;
    const auto first = static_cast<std::uint32_t>(next_);
    return {scopePeak(v.traces[0].samples, mask, first, count_), scopePeak(v.traces[1].samples, mask, first, count_)};
}

void ScopeRing::draw(const ScopeView& v, Peaks gain, float seconds, float trailSeconds) noexcept
{
    if (glow_.side() == 0)
        return;
    // TRAIL is the visible lifetime. The brightest pixel is below one display level after ln(256) decay times.
    glow_.fade(seconds * 5.545177f, trailSeconds);
    if (count_ > 0)
    {
        if (inks_.xy)
            drawXY(v, gain);
        else
            drawPhase(v, gain, trailSeconds);
        next_ += static_cast<std::uint64_t>(count_);
        count_ = 0;
    }
    glow_.render();
}

void ScopeRing::drawPhase(const ScopeView& v, Peaks gain, float trailSeconds) noexcept
{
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
        if (way < 0.01f || ! std::isfinite(way)) // it rests: no light, or silence would burn a spot
            continue;
        const int steps = static_cast<int>(std::min(way / kDot + 1, static_cast<float>(kMostSteps)));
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
}

void ScopeRing::drawXY(const ScopeView& v, Peaks gain) noexcept
{
    // Sample pairs are coordinates. A cubic fit overshoots sharp corners and can draw loops at a reversal.
    // Reserve a point per pair even on a dense frame. Spend the extra points on the newest lines first.
    constexpr int kDots = 16384;
    static_assert(kDots >= kMostSamples);
    int budget = kDots;
    const float c = 0.5f * static_cast<float>(glow_.side() - 1);
    const auto mask = static_cast<std::uint32_t>(v.capacity) - 1u;
    const float radius = c - 0.5f; // leave the bilinear footprint inside the panel at full scale
    const auto point = [&](int i) {
        const auto n = (static_cast<std::uint32_t>(next_) + static_cast<std::uint32_t>(i)) & mask;
        return Peaks {c + radius * gain.x * v.traces[0].samples[n], c - radius * gain.y * v.traces[1].samples[n]};
    };
    auto to = point(count_);
    for (int i = count_ - 1; i >= 0; --i)
    {
        const auto from = point(i);
        const float dx = to.x - from.x, dy = to.y - from.y;
        to = from;
        const float distance = std::max(std::abs(dx), std::abs(dy));
        if (distance < 0.001f || ! std::isfinite(distance))
            continue;
        const int steps = std::min(budget - i, 1 + static_cast<int>(std::min(1.5f * distance, 63.0f)));
        const float step = 1.0f / static_cast<float>(steps);
        for (int j = 0; j < steps; ++j)
        {
            const float t = static_cast<float>(j) * step;
            glow_.stroke(from.x + dx * t, from.y + dy * t);
        }
        budget -= steps;
    }
}
} // namespace gui::screens
