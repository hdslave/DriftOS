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
// A turn of more than 60 degrees, a zero-length step or a very uneven pair of steps is a corner, not a curve.
// On a smooth turn the chord's central difference is short of the true tangent by theta / sin(theta); the
// polynomial below (asin(sin) / sin) restores it, so a full-tilt circle does not pull inside its radius.
struct Turn
{
    bool smooth = false;
    float scale = 1.0f;
};
Turn turnOf(float ax, float ay, float bx, float by) noexcept
{
    const float la = ax * ax + ay * ay, lb = bx * bx + by * by, dot = ax * bx + ay * by;
    const float cross = ax * by - ay * bx;
    if (! (la > 1e-4f && lb > 1e-4f && dot > 0.0f && dot * dot > 0.25f * la * lb && la > 0.05f * lb &&
           lb > 0.05f * la))
        return {};
    // Below a turn of about 12 degrees the correction is under 0.3%: leave the tangent unscaled.
    const float cross2 = cross * cross;
    if (cross2 <= 0.04f * la * lb)
        return {true, 1.0f};
    const float x2 = cross2 / (la * lb);
    return {true,
            1.0f + x2 * (1.0f / 6.0f +
                         x2 * (3.0f / 40.0f +
                               x2 * (5.0f / 112.0f +
                                     x2 * (35.0f / 1152.0f +
                                           x2 * (63.0f / 2816.0f + x2 * (231.0f / 13312.0f))))))};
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
    glow_.settle(inks_.light, inks_.face | 0xFF000000u, inks_.beam | 0xFF000000u, inks_.xy);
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
    Turn nextTurn;
    bool smoothValid = false;
    for (int i = count_ - 1; i >= 0 && dots < kMostDots; --i) // the newest first, as far as the dots go
    {
        const auto n = static_cast<std::uint32_t>(next_) + static_cast<std::uint32_t>(i);
        float a[2], b[2], before[2], after[2]; // the samples at either end
        for (int t = 0; t < 2; ++t)
        {
            const float* x = v.traces[static_cast<std::size_t>(t)].samples;
            const float k = (t == 0 ? gain.x : -gain.y) * c; // up is less
            before[t] = x[(n - 1) & mask] * k;
            after[t] = x[(n + 2) & mask] * k;
            a[t] = x[n & mask] * k;
            b[t] = x[(n + 1) & mask] * k;
        }
        const float dx = b[0] - a[0], dy = b[1] - a[1], way = std::sqrt(dx * dx + dy * dy);
        if (way < 0.01f || ! std::isfinite(way)) // it rests: no light, or silence would burn a spot
        {
            smoothValid = false;
            continue;
        }
        float p[2], q[2], r[2]; // the cubic from a to b
        if (way < 3.0f)
        {
            // A short step's curvature error is already well under a pixel; skip the turn work.
            smoothValid = false;
            for (int t = 0; t < 2; ++t)
            {
                p[t] = 0.5f * (b[t] - before[t]);
                q[t] = 0.5f * (2 * before[t] - 5 * a[t] + 4 * b[t] - after[t]);
                r[t] = 0.5f * (3 * (a[t] - b[t]) + after[t] - before[t]);
            }
        }
        else
        {
            if (! smoothValid)
            {
                nextTurn = turnOf(dx, dy, after[0] - b[0], after[1] - b[1]);
                smoothValid = true;
            }
            const Turn curTurn = turnOf(a[0] - before[0], a[1] - before[1], dx, dy);
            const bool smoothSegment = curTurn.smooth && nextTurn.smooth;
            const float s0 = smoothSegment ? curTurn.scale : 1.0f;
            const float s1 = smoothSegment ? nextTurn.scale : 1.0f;
            nextTurn = curTurn;
            for (int t = 0; t < 2; ++t)
            {
                const float m0 = 0.5f * (b[t] - before[t]) * s0;
                const float m1 = 0.5f * (after[t] - a[t]) * s1;
                p[t] = m0;
                q[t] = 3.0f * (b[t] - a[t]) - 2.0f * m0 - m1;
                r[t] = 2.0f * (a[t] - b[t]) + m0 + m1;
            }
        }
        const int steps = static_cast<int>(std::min(way / kDot + 1, static_cast<float>(kMostSteps)));
        const float each = light * std::min(way / (kDot * static_cast<float>(steps)), 1.0f),
                    step = 1.0f / static_cast<float>(steps);
        const float step2 = step * step, step3 = step2 * step;
        float vx = a[0], vy = a[1];
        float d1x = p[0] * step + q[0] * step2 + r[0] * step3;
        float d1y = p[1] * step + q[1] * step2 + r[1] * step3;
        float d2x = 2.0f * q[0] * step2 + 6.0f * r[0] * step3;
        float d2y = 2.0f * q[1] * step2 + 6.0f * r[1] * step3;
        const float d3x = 6.0f * r[0] * step3, d3y = 6.0f * r[1] * step3;
        for (int s = 0; s < steps; ++s)
        {
            glow_.add(c - 0.5f + vx, c - 0.5f + vy, each);
            vx += d1x;
            vy += d1y;
            d1x += d2x;
            d1y += d2y;
            d2x += d3x;
            d2y += d3y;
        }
        dots += steps;
    }
}

void ScopeRing::drawXY(const ScopeView& v, Peaks gain) noexcept
{
    // Sample pairs are coordinates. A smooth sample can be joined by a cubic through its neighbours; a sharp
    // corner or reversal stays straight, so the curve never overshoots or loops. A pixel-column budget keeps
    // dense frames bounded: the newest lines get the detail first and pairs older than the budget are left out.
    constexpr int kDots = 12288;
    static_assert(kDots >= kMostSamples);
    constexpr float kFlat = 0.10f; // pixels a flattening chord may bend from the cubic
    constexpr float kTiny = 2.0f; // a chord this short is already this close to its curve; draw it directly
    constexpr float kRunTol = 0.05f; // a run of tiny steps may merge while every point stays this close to its chord
    int budget = kDots;
    const float c = 0.5f * static_cast<float>(glow_.side() - 1);
    const float radius = c - 0.5f; // leave the tent footprint inside the panel at full scale
    const float sx = radius * gain.x, sy = radius * gain.y;
    const auto mask = static_cast<std::uint32_t>(v.capacity) - 1u;
    const float* const xs = v.traces[0].samples;
    const float* const ys = v.traces[1].samples;
    const auto point = [&](int i) {
        const auto n = (static_cast<std::uint32_t>(next_) + static_cast<std::uint32_t>(i)) & mask;
        return Peaks {c + sx * xs[n], c - sy * ys[n]};
    };
    const auto lineCost = [](const Peaks& a, const Peaks& b) {
        return 3 + static_cast<int>(std::max(std::abs(b.x - a.x), std::abs(b.y - a.y)));
    };
    const auto drawLine = [&](const Peaks& a, const Peaks& b) {
        glow_.strokeLine(a.x, a.y, b.x, b.y);
    };
    if (count_ <= 0)
        return;
    Peaks pip2 = point(count_ + 1), pip1 = point(count_), pi = point(count_ - 1), pim1 = point(count_ - 2);
    Turn nextTurn;
    {
        const float vx0 = pip1.x - pi.x, vy0 = pip1.y - pi.y;
        const float vx1 = pip2.x - pip1.x, vy1 = pip2.y - pip1.y;
        nextTurn = turnOf(vx0, vy0, vx1, vy1);
    }
    bool smoothValid = true;
    Peaks run[9];
    int runCount = 0;
    const auto flushRun = [&]() {
        if (runCount >= 2)
        {
            const int cost = lineCost(run[0], run[runCount - 1]);
            if (cost <= budget)
            {
                drawLine(run[0], run[runCount - 1]);
                budget -= cost;
            }
        }
        runCount = 0;
    };
    for (int i = count_ - 1; i >= 0; --i)
    {
        if (budget < 3)
        {
            flushRun();
            break; // even a one-pixel straight line costs three
        }
        const float dx = pip1.x - pi.x, dy = pip1.y - pi.y;
        const float distance = std::max(std::abs(dx), std::abs(dy));
        if (distance >= 0.001f && distance < 1e6f && std::isfinite(distance))
        {
            if (distance <= kTiny)
            {
                // Tiny steps merge into one straight line while every sample stays within kRunTol of it.
                smoothValid = false;
                if (runCount == 0)
                {
                    run[0] = pip1;
                    run[1] = pi;
                    runCount = 2;
                }
                else
                {
                    const float rx = pi.x - run[0].x, ry = pi.y - run[0].y;
                    const float len2 = rx * rx + ry * ry;
                    const float lx = run[runCount - 1].x - run[0].x, ly = run[runCount - 1].y - run[0].y;
                    bool fits = runCount < 9 && len2 > 1e-8f && len2 > lx * lx + ly * ly;
                    if (fits)
                    {
                        const float limit = kRunTol * kRunTol * len2;
                        for (int k = 1; k < runCount; ++k)
                        {
                            const float cx = run[k].x - run[0].x, cy = run[k].y - run[0].y;
                            const float cross = rx * cy - ry * cx;
                            if (cross * cross > limit)
                            {
                                fits = false;
                                break;
                            }
                        }
                    }
                    if (fits)
                        run[runCount++] = pi;
                    else
                    {
                        const Peaks last = run[runCount - 1];
                        flushRun();
                        run[0] = last;
                        run[1] = pi;
                        runCount = 2;
                    }
                }
            }
            else
            {
                flushRun();
                const int allowed = budget;
                const int straightCost = lineCost(pi, pip1);
                if (straightCost > allowed)
                {
                    // The newest lines have the budget; do not spend a wider dot on what is left over.
                    smoothValid = false;
                }
                else
                {
                    const float vx2 = pip2.x - pip1.x, vy2 = pip2.y - pip1.y;
                    if (! smoothValid)
                    {
                        // A segment skipped on the budget left the turn at pip1 uncomputed.
                        nextTurn = turnOf(dx, dy, vx2, vy2);
                        smoothValid = true;
                    }
                    const float vx0 = pi.x - pim1.x, vy0 = pi.y - pim1.y;
                    const Turn curTurn = turnOf(vx0, vy0, dx, dy);
                    const bool smoothSegment = curTurn.smooth && nextTurn.smooth;
                    bool needsCurve = false, drawn = false;
                    if (smoothSegment)
                    {
                        const float m0x = 0.5f * (vx0 + dx) * curTurn.scale;
                        const float m0y = 0.5f * (vy0 + dy) * curTurn.scale;
                        const float m1x = 0.5f * (dx + vx2) * nextTurn.scale;
                        const float m1y = 0.5f * (dy + vy2) * nextTurn.scale;
                        // Distance of a cubic from its chord, bounded from the tangents at both ends; compare its
                        // square so the per-curve test needs no square root.
                        const float crossSum =
                            std::abs(dx * m0y - dy * m0x) + std::abs(dx * m1y - dy * m1x);
                        const float cross2 = crossSum * crossSum;
                        const float threshold = 64.0f * kFlat * kFlat * (dx * dx + dy * dy);
                        if (cross2 > threshold)
                        {
                            needsCurve = true;
                            int n = 1;
                            while (n < 8 && cross2 > threshold * static_cast<float>(n * n * n * n))
                                ++n;
                            // A curve's lines cost at least this much; skip building one the budget cannot hold.
                            if (2 * n + straightCost - 3 <= allowed)
                            {
                                const float qx = 3.0f * dx - 2.0f * m0x - m1x;
                                const float qy = 3.0f * dy - 2.0f * m0y - m1y;
                                const float rx = -2.0f * dx + m0x + m1x, ry = -2.0f * dy + m0y + m1y;
                                const auto cubic = [&](float t) {
                                    return Peaks {pi.x + t * (m0x + t * (qx + t * rx)),
                                                  pi.y + t * (m0y + t * (qy + t * ry))};
                                };
                                Peaks pts[9];
                                pts[0] = pi;
                                for (int s = 1; s < n; ++s)
                                    pts[s] = cubic(static_cast<float>(s) / static_cast<float>(n));
                                pts[n] = pip1;
                                int cost = 0;
                                for (int s = 0; s < n; ++s)
                                    cost += lineCost(pts[s], pts[s + 1]);
                                if (cost <= allowed)
                                {
                                    for (int s = 0; s < n; ++s)
                                        drawLine(pts[s], pts[s + 1]);
                                    budget -= cost;
                                    drawn = true;
                                }
                            }
                        }
                    }
                    if (! drawn)
                    {
                        if (! needsCurve)
                        {
                            drawLine(pi, pip1);
                            budget -= straightCost;
                        }
                        else
                        {
                            // Do not replace a curve that did not fit the budget with a chord across it.
                        }
                    }
                    nextTurn = curTurn;
                }
            }
        }
        else
        {
            if (! std::isfinite(distance) || distance >= 1e6f)
                flushRun(); // a broken step breaks the run; a resting step does not
            smoothValid = false;
        }
        if (i > 0)
        {
            pip2 = pip1;
            pip1 = pi;
            pi = pim1;
            pim1 = point(i - 2);
        }
    }
    flushRun();
}
} // namespace gui::screens
