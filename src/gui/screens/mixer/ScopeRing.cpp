#include "gui/screens/mixer/ScopeRing.h"

#include "base/Limits.h"
#include "gui/screens/mixer/ScopePeak.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace gui::screens
{
namespace
{
// PHASE: how far a beam goes from sample to sample at its full light, in pixels.
constexpr float kSlow = 4.8f;
// How close to the way the lines are, in pixels. PHASE's light adds up over many turns: less close does as well.
constexpr float kArtFlat = 0.07f, kDenseFlat = 0.28f, kFlat = 0.1f;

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
    curve_.within(inks.xy ? kArtFlat : kFlat);
    const std::uint32_t face = inks_.face | 0xFF000000u;
    glow_.level(face);
    if (! inks.xy)
        drawGrid(face);
    glow_.settle(inks_.light, face, inks_.beam | 0xFF000000u);
}

// PHASE's: an edge, the axes and the circle. A quarter is worked out, from the middle outward; the others mirror it.
void ScopeRing::drawGrid(std::uint32_t face) noexcept
{
    const int side = glow_.side();
    const float c = 0.5f * static_cast<float>(side), radius = kReach * c;
    const float inside = (radius - 1.5f) * (radius - 1.5f), outside = (radius + 1.5f) * (radius + 1.5f);
    for (int y = side / 2; y < side; ++y)
        for (int x = side / 2; x < side; ++x)
        {
            const float dx = static_cast<float>(x) + 0.5f - c, dy = static_cast<float>(y) + 0.5f - c;
            const float out = std::max(dx, dy), axis = std::min(dx, dy), square = dx * dx + dy * dy;
            const bool onCircle = square > inside && square < outside;
            if (! onCircle && axis >= 1.0f && out < c - 1.5f) // most of it
                continue;
            const float circle = onCircle ? std::sqrt(square) - radius : 1.0f;
            const float grid = std::max({0.55f * cover(out - (c - 0.5f)), 0.45f * cover(axis), 0.45f * cover(circle)});
            const auto ink = blendedPixel(face, inks_.grid, part(grid));
            const int left = side - 1 - x, top = side - 1 - y;
            glow_.ground(x, y) = glow_.ground(left, y) = glow_.ground(x, top) = glow_.ground(left, top) = ink;
        }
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
    next_ = std::max({next_, v.first + ScopeCurve::kBefore, v.total > most ? v.total - most : 0});
    if (v.total <= next_ + ScopeCurve::kAfter) // the way from a sample depends on so many after it
        return {};
    count_ = static_cast<int>(v.total - ScopeCurve::kAfter - next_);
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
            drawXY(v, gain, seconds);
        else
            drawPhase(v, gain, trailSeconds);
        next_ += static_cast<std::uint64_t>(count_);
        count_ = 0;
    }
    glow_.render();
}

namespace
{
// Draws what lines it has, and none are left.
template <class Draw> void finish(ScopeCurve::Way& way, Draw draw) noexcept
{
    if (way.lines == 0)
        return;
    const auto last = static_cast<std::size_t>(way.lines);
    for (std::size_t k = last; k % 4 != 0; ++k)
    {
        way.x[k + 1] = way.x[last];
        way.y[k + 1] = way.y[last];
        way.steps[k] = way.steps[last - 1];
    }
    draw(way);
    way.lines = 0;
}
} // namespace

// The newest first, as far as the budget goes: a line costs the pixels it is long and a little to begin.
int ScopeRing::follow(const ScopeView& v, Peaks gain, const GlowPicture::Beam& beam) noexcept
{
    const int most = (inks_.xy ? kMostArtSides : kMostSides) * glow_.side();
    int budget = most;
    const int near = ScopeCurve::Way::kLines * (glow_.side() + 8);
    const auto draw = [&](const ScopeCurve::Way& way) {
        budget -= inks_.xy ? glow_.strokeWay(way.x.data(), way.y.data(), way.steps.data(), way.lines, beam)
                           : glow_.addWay(way.x.data(), way.y.data(), way.steps.data(), way.lines, beam);
    };
    ScopeCurve::Way way;
    const auto wide = static_cast<float>(glow_.side());
    for (int to = count_; to > 0 && budget > 0;)
    {
        const int from = std::max(to - ScopeCurve::kBlock, 0);
        load(v, gain, from, to - from);
        for (int last = to - from, first = 0; last > 0 && budget > 0; last = first)
        {
            // So many steps alike: near a corner, or not.
            const bool corner = curve_.nearCorner(last - 1);
            for (first = curve_.corners() ? last - 1 : 0; first > 0 && curve_.nearCorner(first - 1) == corner;)
                --first;
            if (corner)
            {
                way.lines = 0;
                for (int step = last - 1; step >= first && budget > 0; --step)
                {
                    step = turn(step, first, way, draw);
                    if (budget < near) // what they cost could be all that is left
                        finish(way, draw);
                }
                finish(way, draw);
                continue;
            }
            for (curve_.begin(last, way); way.at > first * ScopeCurve::kParts && budget > 0;)
            {
                const int before = (way.at + ScopeCurve::kParts - 1) / ScopeCurve::kParts - kRepeat;
                if (inks_.xy && before >= first && repeats(before))
                {
                    curve_.begin(before, way);
                    continue;
                }
                if (inks_.xy)
                {
                    // As curves where they can be.
                    static_assert(kRepeat <= GlowPicture::kMostSteps);
                    const int newest = (way.at - 1) / ScopeCurve::kParts;
                    int count = 0;
                    while (count < kRepeat && newest - count >= first && curve_.curved(newest - count, wide) != 0)
                        ++count;
                    if (count != 0)
                    {
                        budget -= glow_.strokeSteps(curve_.steps(), newest, count, full_);
                        curve_.begin(newest - count + 1, way);
                        continue;
                    }
                }
                curve_.next(first, way);
                draw(way);
            }
        }
        to = from;
    }
    return most - budget;
}

// Of a figure that has gone around more than once since the last picture, what is there already is not drawn again: so
// many steps of which every sample, and halfway in half of them, is full of light. They are not even worked out.
bool ScopeRing::repeats(int step) const noexcept
{
    alignas(16) std::array<float, 4> x, y, dx, dy;
    const auto* here = curve_.samples() + step;
    const auto* up = curve_.samplesUp() + step;
    for (int i = 0; i < kRepeat; i += 4)
    {
        for (int k = 0; k < 4; ++k)
        {
            const auto n = static_cast<std::size_t>(k);
            dx[n] = here[i + k + 1] - here[i + k - 1];
            dy[n] = up[i + k + 1] - up[i + k - 1];
        }
        if (! glow_.stroked(here + i, up + i, dx.data(), dy.data(), 2.0f * full_))
            return false;
    }
    for (int i = 0; i < kRepeat; i += 8)
    {
        curve_.halfway(step + i, x.data(), y.data());
        for (int k = 0; k < 4; ++k)
        {
            const auto n = static_cast<std::size_t>(k);
            dx[n] = here[i + k + 1] - here[i + k];
            dy[n] = up[i + k + 1] - up[i + k];
        }
        if (! glow_.stroked(x.data(), y.data(), dx.data(), dy.data(), full_))
            return false;
    }
    return true;
}

// Near a corner: a step's lines, or one for as many steps back to `first` as it can stand for, after those that `way`
// has already. Gives the last step it took.
template <class Draw> int ScopeRing::turn(int step, int first, ScopeCurve::Way& way, Draw draw) noexcept
{
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    const auto pixels = [](int spot) { return static_cast<float>(spot) * (1.0f / static_cast<float>(Spot::kOne)); };
    const auto lines = [&](int count, float steps, float meeting = 0.0f) {
        const auto newest = ends[static_cast<std::size_t>(count)];
        const float x = pixels(newest.x), y = pixels(newest.y);
        auto n = static_cast<std::size_t>(way.lines);
        // Where the last one ended, or as good as that?
        if (n != 0 && (way.lines + count > ScopeCurve::Way::kLines ||
                       std::max(std::abs(x - way.x[n]), std::abs(y - way.y[n])) > (inks_.xy ? 0.05f : 0.0f)))
        {
            finish(way, draw);
            n = 0;
        }
        if (n == 0)
        {
            way.x[0] = x;
            way.y[0] = y;
        }
        for (int k = count - 1; k >= 0; --k, ++n)
        {
            const auto& at = ends[static_cast<std::size_t>(k)];
            way.x[n + 1] = pixels(at.x);
            way.y[n + 1] = pixels(at.y);
            // Of a cut step's two, each has its own time.
            way.steps[n] = meeting > 0.0f ? (k == 0 ? meeting : 1.0f - meeting) : steps;
        }
        way.lines += count;
    };
    const auto corner = [&](Spot at, float light) {
        if (inks_.xy)
            glow_.dot(pixels(at.x), pixels(at.y), light);
    };
    float bent = curve_.bendOf(step);
    if (! (bent < curve_.straight()))
    {
        const int parts = curve_.trace(step, ends);
        const bool cut = curve_.cut(step);
        const float meeting = cut ? curve_.meeting(step) : 0.0f;
        lines(parts, 1.0f / static_cast<float>(parts), meeting);
        if (cut)
            corner(ends[1], std::max(lightAt(step), lightAt(step + 1))); // the last pixel into it
        return step;
    }
    const int end = step + 1;
    for (; step > first; --step)
    {
        const float more = std::max({bent, curve_.bend(step), curve_.bendOf(step - 1)});
        const auto steps = static_cast<float>(end - step + 1);
        if (! (more * steps * steps * steps * steps < curve_.straight()))
            break;
        bent = more;
    }
    const auto steps = static_cast<float>(end - step);
    ends[0] = curve_.end(step, steps);
    ends[1] = curve_.end(end, steps);
    lines(1, steps); // (it begins with a dot of its own)
    if (curve_.corner(end) && ! curve_.cut(end))
        corner(ends[1], lightAt(end));
    return step;
}

void ScopeRing::drawPhase(const ScopeView& v, Peaks gain, float trailSeconds) noexcept
{
    // A pixel of the way gets the same light up to kSlow pixels a step. A faster beam is dimmer by as much, so that a
    // ring looks the same at every frequency, until the budget leaves part of it out and what is drawn stands for it.
    const float light = 6500.0f * std::pow(std::clamp(0.5f / trailSeconds, 0.1f, 4.0f), 0.6f);
    const float dimmest =
        std::min(kSlow * static_cast<float>(count_) / static_cast<float>(kMostSides * glow_.side()), 1.0f);
    follow(v, gain, {light, kSlow, dimmest});
}

// A corner's own point: as bright as the slower of the two ways there. A beam that rests leaves a dot.
float ScopeRing::lightAt(int corner) const noexcept
{
    const auto a = curve_.at(corner - 1), b = curve_.at(corner), c = curve_.at(corner + 1);
    const float before = (b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y);
    const float after = (c.x - b.x) * (c.x - b.x) + (c.y - b.y) * (c.y - b.y);
    const float slower = std::min(before, after);
    return slower <= full_ * full_ ? 1.0f : full_ / std::sqrt(slower);
}

float ScopeRing::usual(const ScopeView& v, Peaks gain) const noexcept
{
    // Steps by the halves of an octave of their length squared, from kFirst on. Three in ten of them will do, at uneven
    // distances: a figure of so many steps must not be seen in the same places alone.
    constexpr int kFirst = (127 - 10) * 2;
    std::array<int, 64> steps {};
    const float reach = 0.5f * static_cast<float>(glow_.side());
    const float across = reach * gain.x, up = reach * gain.y;
    const auto mask = static_cast<std::uint32_t>(v.capacity) - 1u;
    const float *x = v.traces[0].samples, *y = v.traces[1].samples;
    int seen = 0;
    for (int i = 0, more = 2; i < count_; i += more, more = more == 5 ? 2 : more == 2 ? 3 : 5, ++seen)
    {
        const auto n = static_cast<std::uint32_t>(next_) + static_cast<std::uint32_t>(i);
        const float dx = (x[(n + 1) & mask] - x[n & mask]) * across, dy = (y[(n + 1) & mask] - y[n & mask]) * up;
        const int length = static_cast<int>(std::bit_cast<std::uint32_t>(dx * dx + dy * dy) >> 22) - kFirst;
        ++steps[static_cast<std::size_t>(std::clamp(length, 0, 63))];
    }
    // Half of them are no longer than this: a figure of nothing but dots is at rest then.
    int most = seen - seen / 2;
    std::size_t k = 0;
    while (k + 1 < steps.size() && most > steps[k])
        most -= steps[k++];
    const auto edge = [](std::size_t at) {
        return std::bit_cast<float>(static_cast<std::uint32_t>(kFirst + static_cast<int>(at)) << 22);
    };
    return edge(k) + (edge(k + 1) - edge(k)) * static_cast<float>(most) / static_cast<float>(std::max(steps[k], 1));
}

void ScopeRing::drawXY(const ScopeView& v, Peaks gain, float seconds) noexcept
{
    // Full light up to half as fast again as that, and for the slowest drawings up to a 200th of the side a step.
    const float full = std::max(1.5f * std::sqrt(usual(v, gain)), static_cast<float>(glow_.side()) / 200.0f);
    full_ = full_ > 0.0f ? full_ + (full - full_) * (1.0f - std::exp(-12.0f * seconds)) : full;
    curve_.within(dense_ ? kDenseFlat : kArtFlat);
    const int took = follow(v, gain, {0.0f, full_, 0.0f});
    dense_ = took > (dense_ ? kDenseSides / 2 : kDenseSides) * glow_.side(); // with half the lines, half at the least
}

void ScopeRing::load(const ScopeView& v, Peaks gain, int from, int steps) noexcept
{
    // At a gain of 1 full scale is the edge. XY leaves the beam's own width inside the panel.
    const float side = static_cast<float>(glow_.side());
    const float zero = 0.5f * (side - 1.0f), reach = inks_.xy ? zero - 0.5f : 0.5f * side;
    curve_.load({v.traces[0].samples, zero, reach * gain.x}, {v.traces[1].samples, zero, -reach * gain.y}, // up is less
                static_cast<std::uint32_t>(v.capacity) - 1u,
                static_cast<std::uint32_t>(next_) + static_cast<std::uint32_t>(from), steps);
}
} // namespace gui::screens
