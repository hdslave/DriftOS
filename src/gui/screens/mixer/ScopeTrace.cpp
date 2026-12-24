#include "gui/screens/mixer/ScopeTrace.h"

#include "base/simd/F32x4.h"
#include "gui/screens/mixer/ScopePeak.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

namespace gui::screens
{
namespace
{
using base::simd::F32x4;
using base::simd::I32x4;

// std::floor of a place on the screen, without the library's call (slow on the unit).
int floored(double at) noexcept
{
    const int n = static_cast<int>(at);
    return n > at ? n - 1 : n;
}
// A trace's samples by their place from the end: −1 = the newest; silence before the oldest that is still there.
struct Reader
{
    const float* x;
    std::uint32_t mask, end;
    int have;
    float known(int i) const noexcept { return x[(end + static_cast<std::uint32_t>(i)) & mask]; } // −have ≤ i < 0
    float operator[] (int i) const noexcept { return i < 0 && i >= -have ? known(i) : 0.0f; }
    // The newest n up to `n`, and from `from` on, where the signal comes up through zero after it was below `below`;
    // before `from`: none. Samples as whole numbers, which cost the unit less to compare: of two below zero the lower
    // is the higher.
    int rise(int n, int from, float below) const noexcept
    {
        const auto bits = [this](int i) { return std::bit_cast<std::uint32_t>(known(i)); };
        const auto deep = std::bit_cast<std::uint32_t>(below);
        constexpr std::uint32_t kZero = 0x80000000u; // above it: below zero
        while (n >= from)
        {
            while (n >= from && bits(n) > kZero)
                --n;
            while (n >= from && bits(n) <= kZero)
                --n;
            for (const int above = n + 1; n >= from; --n)
            {
                const auto b = bits(n);
                if (b > deep)
                    return above;
                if (b <= kZero)
                    break;
            }
        }
        return from - 1;
    }
    // Where the samples lie that marks() takes for a picture from sample n on, when all are there and in one piece: the
    // one before n. Otherwise nowhere.
    const float* piece(int n, const ScopeTrace::Places& places) const noexcept
    {
        const int first = n + places.steps.front() - 1, last = n + places.steps.back() + 3;
        const auto at = (end + static_cast<std::uint32_t>(first)) & mask;
        const bool whole = first >= -have && last < 0 && at + static_cast<std::uint32_t>(last - first) <= mask;
        return whole ? x + at - places.steps.front() : nullptr;
    }
    // Four of the marks of a picture that begins `t` of a step after sample n: cubics through the two samples on either
    // side of each (Catmull-Rom).
    F32x4 marks(int n, float t, const float* piece, const ScopeTrace::Places& places, std::size_t from) const noexcept
    {
        const auto place = F32x4::load(places.on.data() + from) + F32x4::splat(t);
        const auto whole = truncToInt(place); // 0 or 1
        const auto on = place - toFloat(whole);
        alignas(16) std::array<int, 4> steps;
        (whole + I32x4::load(places.steps.data() + from)).store(steps.data());
        std::array<F32x4, 4> row;
        for (std::size_t k = 0; k < 4; ++k)
        {
            const int first = n + steps[k] - 1;
            row[k] = piece != nullptr
                         ? F32x4::load(piece + steps[k])
                         : F32x4::set((*this)[first], (*this)[first + 1], (*this)[first + 2], (*this)[first + 3]);
        }
        transpose4(row[0], row[1], row[2], row[3]);
        const auto &a = row[0], &b = row[1], &c = row[2], &d = row[3];
        const auto two = F32x4::splat(2.0f), half = F32x4::splat(0.5f);
        const auto cube = F32x4::splat(3.0f) * (b - c) + d - a;
        const auto square = two * a - F32x4::splat(5.0f) * b + F32x4::splat(4.0f) * c - d;
        return b + half * on * (c - a + on * (square + on * cube));
    }
};
int samplesHeld(const ScopeView& v) noexcept
{
    return static_cast<int>(std::min(v.total - v.first, static_cast<std::uint64_t>(v.capacity)));
}
Reader readerOf(const ScopeView& v, int trace) noexcept
{
    return {v.traces[static_cast<std::size_t>(trace)].samples, static_cast<std::uint32_t>(v.capacity) - 1u,
            static_cast<std::uint32_t>(v.total), samplesHeld(v)};
}
// A trigger is looked for this far back at least: a bass note's period.
constexpr double kBassSeconds = 0.05;
// Of so many steps the lowest and the highest, in any lane.
APP_ALWAYS_INLINE void furthest(const float* low, const float* high, int count, F32x4& lowest, F32x4& highest) noexcept
{
    lowest = F32x4::load(low);
    highest = F32x4::load(high);
    if (count < 4)
    {
        // There are steps after them: those do not count.
        static constexpr float kNone = 1e30f;
        alignas(16) static constexpr std::array<std::array<float, 4>, 4> kAdd {
            {{kNone, kNone, kNone, kNone}, {0, kNone, kNone, kNone}, {0, 0, kNone, kNone}, {0, 0, 0, kNone}}};
        const auto add = F32x4::load(kAdd[static_cast<std::size_t>(count)].data());
        lowest = lowest + add;
        highest = highest - add;
        return;
    }
    for (int i = 4; i < count; i += 4)
    {
        const int at = std::min(i, count - 4); // the last four may count twice
        lowest = min(lowest, F32x4::load(low + at));
        highest = max(highest, F32x4::load(high + at));
    }
}
} // namespace

void ScopeTrace::step(const ScopeView& v, const Ask& ask)
{
    columns_ = std::clamp(ask.columns, 1, kMaxColumns);
    for (auto& line : lines_)
        line.resize(static_cast<std::size_t>(columns_));
    rolling_ = ask.seconds >= kRollSeconds - 1e-9;
    triggered_ = false;
    if (v.capacity <= 0 || v.traces[0].samples == nullptr || v.traces[1].samples == nullptr || v.total <= v.first)
    {
        begin_ = columns_;
        peak_ = 0.0f;
        rolledTo_ = -1;
        perColumn_ = 0.0;
        return;
    }
    if (rolling_)
        roll(v, ask);
    else
    {
        peak_ = 0.0f;
        perColumn_ = 0.0; // a later roll starts over
        stand(v, ask);
    }
}

void ScopeTrace::roll(const ScopeView& v, const Ask& ask)
{
    const double per = ask.seconds * v.rate / columns_;
    // Where column k begins, from the signal's end.
    const auto edge = [per, total = static_cast<std::int64_t>(v.total)](std::int64_t k)
    { return static_cast<int>(static_cast<std::int64_t>(std::floor(static_cast<double>(k) * per)) - total); };
    // The last column whose right edge has been heard, and the little the curve to there needs after it.
    auto last = static_cast<std::int64_t>(std::floor(static_cast<double>(v.total) / per));
    while (last >= 0 && edge(last + 1) > -ScopeCurve::kAfter)
        --last;
    const std::int64_t left = last - columns_ + 1;
    if (per != perColumn_ || take_ != v.first || rollSize_ != static_cast<std::size_t>(columns_) || last < rolledTo_)
    {
        perColumn_ = per;
        take_ = v.first;
        rollSize_ = static_cast<std::size_t>(columns_);
        const auto oldest = static_cast<double>(v.total) - samplesHeld(v) + ScopeCurve::kBefore;
        rolledFrom_ = static_cast<std::int64_t>(std::ceil(oldest / per));
        rolledTo_ = rolledFrom_ - 1;
        peak_ = 0.0f;
        peakColumn_ = -1;
    }
    rolledFrom_ = std::max(rolledFrom_, left);
    const auto size = static_cast<std::int64_t>(rollSize_);
    const auto place = [size](std::int64_t k) { return static_cast<std::size_t>((k % size + size) % size); };
    const auto start = std::max(rolledTo_ + 1, rolledFrom_);
    // A retained peak is still the maximum of the retained columns. Rescan only when it scrolls out.
    const auto consider = [this](const Column& c, std::int64_t k) {
        if (c.high >= peak_ || -c.low >= peak_)
        {
            peak_ = std::max({peak_, c.high, -c.low});
            peakColumn_ = k;
        }
    };
    if (peakColumn_ < rolledFrom_)
    {
        peak_ = 0.0f;
        auto slot = place(rolledFrom_);
        for (auto k = rolledFrom_; k < start; ++k)
        {
            for (const auto& line : lines_)
                consider(line[slot], k);
            if (++slot == rollSize_)
                slot = 0;
        }
    }
    const float scale = std::clamp(ask.pixels, 1.0f, 1e5f);
    auto slot = place(start);
    for (auto k = start; k <= last; ++k)
    {
        const int a = edge(k), b = edge(k + 1);
        for (int t = 0; t < ScopeView::kTraces; ++t)
        {
            const auto x = readerOf(v, t);
            auto& spans = spans_[static_cast<std::size_t>(t)];
            const auto from = static_cast<std::int64_t>(v.total) + a;
            spans.reach(curve_, v, t, from, from + (b - a), scale);
            F32x4 low, high;
            furthest(spans.low(from), spans.high(from), b - a, low, high);
            auto& column = lines_[static_cast<std::size_t>(t)][slot];
            column = {x[a], x[b], -horizontalMax(F32x4::zero() - low), horizontalMax(high)};
            consider(column, k);
        }
        if (++slot == rollSize_)
            slot = 0;
    }
    rolledTo_ = std::max(rolledTo_, last);
    begin_ = static_cast<int>(std::clamp<std::int64_t>(rolledFrom_ - left, 0, columns_));
    rollHead_ = place(left);
}

// Where the screen's left tenth ends, from the signal's end; ≥ 0: nowhere.
double ScopeTrace::findTrigger(const ScopeView& v, double latest, double frames)
{
    const auto x = readerOf(v, markedTrace_);
    // Far enough back for a bass note's period, and no further than the screen's left tenth has samples.
    const double lead = static_cast<double>(kTriggerAt) * frames;
    const int to = static_cast<int>(std::floor(latest));
    const int from = std::max(static_cast<int>(std::ceil(latest - std::max(frames, kBassSeconds * v.rate))),
                              static_cast<int>(std::ceil(lead)) + 2 - samplesHeld(v));
    if (from >= to)
        return 0.0;
    const float most = scopePeak(x.x, x.mask, x.end + static_cast<std::uint32_t>(from), to - from + 1);
    if (most < 1e-5f) // −100 dBFS: silence
        return 0.0;
    const float below = -0.08f * most; // it has to have been this far under zero since the last one
    const auto placeOf = [&x](int n) { // on a straight line from the sample before it
        const float s = x.known(n), before = x.known(n - 1), part = -before / (s - before);
        return n - 1 + static_cast<double>(part <= 1.0f ? part : 0.0f); // no number: one of them is none
    };
    int n = x.rise(to, from, below);
    if (n < from)
        return 0.0;
    if (! marked_)
        return placeOf(n);

    // From the newest, which wins all ties. Every error term is nonnegative: a partial sum above the best tolerance can
    // never win, even if a later candidate tightens it.
    const auto tolerance = [this](float error) { return error * 1.05f + 0.02f * markSize_ + 1e-6f; };
    float enough = std::numeric_limits<float>::infinity();
    rises_.clear();
    for (; n >= from; n = x.rise(n - 1, from, below))
    {
        const double at = placeOf(n), left = at - lead;
        const int first = floored(left);
        const auto t = static_cast<float>(left - first);
        const float* piece = x.piece(first, places_);
        float error = 0.0f;
        for (std::size_t m = 0; m < marks_.size() && error <= enough; m += 8)
        {
            const auto off = [&](std::size_t k) {
                return abs(x.marks(first, t, piece, places_, k) - F32x4::load(marks_.data() + k));
            };
            error += horizontalSum(off(m) + off(m + 4));
        }
        if (rises_.empty() && error <= tolerance(0.0f))
            return at;
        rises_.emplace_back(at, error);
        enough = std::min(enough, tolerance(error));
    }
    // The newest of those as near as the nearest.
    for (const auto& [at, error] : rises_)
        if (error <= enough)
            return at;
    return 0.0;
}

void ScopeTrace::stand(const ScopeView& v, const Ask& ask)
{
    const double frames = ask.seconds * v.rate;
    // follow() takes a column in one block. (Of the screen's columns none is near as wide.)
    const double per = std::min(frames / columns_, static_cast<double>(kMostPer));
    const double lead = static_cast<double>(kTriggerAt) * frames;
    // The newest place it can begin: what follows fills the screen, and the curve needs a few samples more.
    const double latest = lead - frames - (ScopeCurve::kAfter + 1.0);
    const float scale = std::clamp(ask.pixels, 1.0f, 1e5f);
    const int trace = ask.trigger >= 0 ? std::min(ask.trigger, ScopeView::kTraces - 1) : -1;
    marked_ = marked_ && trace == markedTrace_ && frames == markedFrames_ && v.first == markedTake_;
    markedTrace_ = trace;
    markedFrames_ = frames;
    markedTake_ = v.first;
    at_ = latest;
    double place = latest; // to find it again by: a rise as the search knows it, on a straight line
    if (trace >= 0)
        if (const double found = findTrigger(v, latest, frames); found < 0.0)
        {
            place = found;
            at_ = std::min(refined(v, found, scale), latest);
            triggered_ = true;
        }
    const double left = at_ - lead;
    const int oldest = -samplesHeld(v) + ScopeCurve::kBefore;
    begin_ = std::clamp(static_cast<int>(std::ceil((oldest - left) / per)), 0, columns_);
    if (per < kWide)
        for (int t = 0; t < ScopeView::kTraces; ++t)
            follow(v, t, left, per, scale);
    else
    {
        // A trigger can go back to the first place it is looked for at.
        const auto total = static_cast<std::int64_t>(v.total);
        const int first = std::max(floored(latest - std::max(frames, kBassSeconds * v.rate) - lead) - 1, oldest);
        for (int t = 0; t < ScopeView::kTraces; ++t)
        {
            spans_[static_cast<std::size_t>(t)].reach(curve_, v, t, total + first, ScopeSpans::known(v), scale);
            look(v, t, left, per);
        }
    }
    remember(v, place - lead, frames);
}

// Where the curve itself rises through zero, near where a straight line between two samples does.
double ScopeTrace::refined(const ScopeView& v, double rise, float scale) noexcept
{
    const int n = floored(rise);
    if (n - ScopeCurve::kBefore < -samplesHeld(v))
        return rise;
    curve_.load({v.traces[static_cast<std::size_t>(markedTrace_)].samples, 0.0f, scale},
                static_cast<std::uint32_t>(v.capacity) - 1u,
                static_cast<std::uint32_t>(v.total) + static_cast<std::uint32_t>(n), 1);
    if (curve_.cut(0))
        return rise;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    const int parts = curve_.trace(0, ends);
    for (int k = 0; k < parts; ++k)
    {
        const int a = ends[static_cast<std::size_t>(k)].x, b = ends[static_cast<std::size_t>(k) + 1].x;
        if (a < 0 && b >= 0)
            return n + (k + static_cast<double>(-a) / (static_cast<double>(b) - a)) / parts;
    }
    return rise;
}

// The columns from what is known of the steps in them. The step at an edge is shared by two: a turn in it belongs to
// the side it is at, on the parabola through the step's two samples with that top or bottom.
void ScopeTrace::look(const ScopeView& v, int trace, double left, double per) noexcept
{
    constexpr int kStretch = 32; // columns at a time: their places as floats, their samples in a row
    constexpr int kBack = ScopeCurve::kTaps / 2, kOn = kBack + 4;
    using Edge = std::array<float, static_cast<std::size_t>(kStretch) + 4>;
    alignas(16) Edge values, endLow, endHigh, nextLow, nextHigh; // the way there, and what the columns beside it have
    alignas(16) std::array<int, kStretch + 4> steps;             // the one each edge is in
    std::array<float, static_cast<std::size_t>(kStretch * kMostPer + 2 + kBack + kOn)> copy; // `length` and beside it
    const float* ring = v.traces[static_cast<std::size_t>(trace)].samples;
    const auto mask = static_cast<std::uint32_t>(v.capacity) - 1u;
    const auto& spans = spans_[static_cast<std::size_t>(trace)];
    auto* line = lines_[static_cast<std::size_t>(trace)].data();
    const auto zero = F32x4::zero(), one = F32x4::splat(1.0f);
    const auto below = [](F32x4 a, F32x4 b) { return lessThan(bitsOf(a - b), I32x4::splat(0)); }; // a < b
    auto peak = F32x4::splat(peak_);
    for (int c = begin_; c < columns_; c += kStretch)
    {
        const int count = std::min(kStretch, columns_ - c);
        const double edge = left + c * per;
        const int n0 = floored(edge), length = static_cast<int>(count * per) + 2;
        const auto total = static_cast<std::int64_t>(v.total) + n0;
        const float *low = spans.low(total), *high = spans.high(total);
        const auto start = static_cast<std::uint32_t>(total) & mask;
        const float* x = ring + start;
        if (start < kBack || start + static_cast<std::uint32_t>(length + kOn) > mask) // around the ring's end
        {
            for (int i = -kBack; i < length + kOn; ++i)
                copy[static_cast<std::size_t>(i + kBack)] = ring[(start + static_cast<std::uint32_t>(i)) & mask];
            x = copy.data() + kBack;
        }
        const auto first = F32x4::splat(static_cast<float>(edge - n0)), step = F32x4::splat(static_cast<float>(per));
        const auto last = I32x4::splat(length - 1);
        for (int i = 0; i <= count; i += 4)
        {
            const auto k = static_cast<std::size_t>(i);
            const auto index = F32x4::splat(static_cast<float>(i)) + F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
            const auto place = first + index * step;
            auto n = truncToInt(place);
            const auto t = place - toFloat(n), rest = one - t;
            n = select(lessThan(last, n), last, n); // those after the last edge do not count
            n.store(steps.data() + k);
            alignas(16) std::array<float, 4> on;
            t.store(on.data());
            ScopeCurve::between(x, steps.data() + k, on.data(), values.data() + k);
            const auto of = [&](const float* from) {
                return F32x4::set(from[steps[k]], from[steps[k + 1]], from[steps[k + 2]], from[steps[k + 3]]);
            };
            const auto a = of(x), b = of(x + 1), top = of(high), bottom = of(low);
            const auto value = min(max(F32x4::load(values.data() + k), bottom), top);
            value.store(values.data() + k);
            // (top − a) : (top − b) is as the squares of the turn's distances from the two samples.
            const auto before = t * t, after = rest * rest;
            const auto turnsDown = below(max(a, b), top), turnedDown = below((top - a) * after, (top - b) * before);
            const auto turnsUp = below(bottom, min(a, b));
            const auto turnedUp = below((a - bottom) * after, (b - bottom) * before);
            const auto peakThere = select(turnsDown, top, value), dipThere = select(turnsUp, bottom, value);
            select(turnedDown, max(max(a, value), peakThere), max(a, value)).store(endHigh.data() + k);
            select(turnedUp, min(min(a, value), dipThere), min(a, value)).store(endLow.data() + k);
            select(turnedDown, value, peakThere).store(nextHigh.data() + k);
            select(turnedUp, value, dipThere).store(nextLow.data() + k);
        }
        for (int i = 0; i < count; i += 4)
        {
            // The whole steps in each of four columns, then all of what they have.
            std::array<F32x4, 4> l, h;
            for (int j = 0; j < 4; ++j)
            {
                const auto k = static_cast<std::size_t>(j);
                const int column = std::min(i + j, count - 1), from = steps[static_cast<std::size_t>(column)] + 1;
                furthest(low + from, high + from, steps[static_cast<std::size_t>(column) + 1] - from, l[k], h[k]);
            }
            transpose4(l[0], l[1], l[2], l[3]);
            transpose4(h[0], h[1], h[2], h[3]);
            const auto k = static_cast<std::size_t>(i);
            auto lowest = min(min(min(l[0], l[1]), min(l[2], l[3])),
                              min(F32x4::load(nextLow.data() + k), F32x4::load(endLow.data() + k + 1)));
            auto highest = max(max(max(h[0], h[1]), max(h[2], h[3])),
                               max(F32x4::load(nextHigh.data() + k), F32x4::load(endHigh.data() + k + 1)));
            auto from = F32x4::load(values.data() + k), to = F32x4::load(values.data() + k + 1);
            if (i + 4 <= count)
            {
                peak = max(peak, max(highest, zero - lowest));
                transpose4(from, to, lowest, highest);
                auto* out = line + c + i;
                from.store(&out[0].from);
                to.store(&out[1].from);
                lowest.store(&out[2].from);
                highest.store(&out[3].from);
                continue;
            }
            for (int j = 0; i + j < count; ++j)
            {
                line[c + i + j] = {from.lane(j), to.lane(j), lowest.lane(j), highest.lane(j)};
                peak = max(peak, F32x4::splat(std::max(highest.lane(j), -lowest.lane(j))));
            }
        }
    }
    peak_ = horizontalMax(peak);
}

// The columns from the curve between the samples, a stretch of them at a time: from as few points of it as are close.
void ScopeTrace::follow(const ScopeView& v, int trace, double left, double per, float scale) noexcept
{
    const ScopeCurve::Axis axis {v.traces[static_cast<std::size_t>(trace)].samples, 0.0f, scale};
    const auto mask = static_cast<std::uint32_t>(v.capacity) - 1u;
    auto* line = lines_[static_cast<std::size_t>(trace)].data();
    const int most = static_cast<int>(kMostPer / per);
    for (int c = begin_, count = 0; c < columns_; c += count)
    {
        count = std::min(most, columns_ - c);
        const double edge = left + c * per;
        const int n = floored(edge), steps = floored(edge - n + count * per) + 2;
        curve_.load(axis, mask, static_cast<std::uint32_t>(v.total) + static_cast<std::uint32_t>(n), steps);
        const auto first = static_cast<float>(edge - n), step = static_cast<float>(per);
        for (int from = 0, to = count; from < count; from = to, to = count)
        {
            // Beside a corner the columns come from the lines that stop at it.
            const float begin = first + static_cast<float>(from) * step;
            bool beside = false;
            if (curve_.corners())
            {
                int s = static_cast<int>(begin);
                beside = curve_.besideCorner(s);
                while (s < steps && curve_.besideCorner(s) == beside)
                    ++s;
                const float columns = (static_cast<float>(s) - first) / step;
                to = std::min(static_cast<int>(columns) + (beside ? 1 : 0), count);
                if (to <= from) // a column with some of both
                {
                    beside = true;
                    to = from + 1;
                }
            }
            const Edges edges {begin, step, to - from};
            if (beside)
                lines(edges, line + c + from, 1.0f / scale);
            else
                smooth(edges, line + c + from, 1.0f / scale);
        }
    }
}

// From as few points as are close.
void ScopeTrace::smooth(Edges e, Column* line, float one) noexcept
{
    constexpr float kClose = 0.12f; // pixels
    const int from = static_cast<int>(e.first);
    const int steps = static_cast<int>(e.first + e.per * static_cast<float>(e.count)) + 1 - from;
    e.first -= static_cast<float>(from);
    const float missed = curve_.missed(from, steps);
    if (missed < kClose)
        return points(curve_.samples() + from, e, line, one);
    const int parts = missed < 16.0f * kClose ? 2 : ScopeCurve::kDense;
    e.first *= static_cast<float>(parts);
    e.per *= static_cast<float>(parts);
    points(curve_.dense(from, steps, parts, points_), e, line, one);
}

// From a cubic (Catmull-Rom) through the points p[−1] …: it turns only where they do.
void ScopeTrace::points(const float* p, const Edges& e, Column* line, float one) noexcept
{
    // Four edges at a time, one more than there are columns: those after the last do not count.
    alignas(16) std::array<int, 4> steps;
    std::array<float, 5> values; // the last one before them first
    const auto unit = F32x4::splat(one), half = F32x4::splat(0.5f), two = F32x4::splat(2.0f);
    const auto edges = [&](int first) {
        const auto index = F32x4::splat(static_cast<float>(first)) + F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
        const auto at = F32x4::splat(e.first) + index * F32x4::splat(e.per);
        const auto whole = truncToInt(at);
        whole.store(steps.data());
        const auto t = at - toFloat(whole);
        auto a = F32x4::load(p + steps[0] - 1), b = F32x4::load(p + steps[1] - 1);
        auto c = F32x4::load(p + steps[2] - 1), d = F32x4::load(p + steps[3] - 1);
        transpose4(a, b, c, d);
        const auto cube = F32x4::splat(3.0f) * (b - c) + d - a;
        const auto square = two * a - F32x4::splat(5.0f) * b + F32x4::splat(4.0f) * c - d;
        return (b + half * t * (c - a + t * (square + t * cube))) * unit;
    };
    values[0] = edges(0).lane(0);
    auto most = F32x4::splat(std::max(peak_, std::abs(values[0])));
    for (int c = 0; c < e.count; c += 4)
    {
        const auto ends = edges(c + 1);
        ends.store(values.data() + 1);
        auto from = F32x4::load(values.data()), to = ends, low = min(from, to), high = max(from, to);
        transpose4(from, to, low, high);
        std::array<Column, 4> last;
        auto* out = e.count - c >= 4 ? line + c : last.data();
        from.store(&out[0].from);
        to.store(&out[1].from);
        low.store(&out[2].from);
        high.store(&out[3].from);
        if (e.count - c >= 4)
            most = max(most, abs(ends));
        else
            for (std::size_t k = 0; k < static_cast<std::size_t>(e.count - c); ++k)
            {
                line[static_cast<std::size_t>(c) + k] = last[k];
                most = max(most, F32x4::splat(std::abs(last[k].to)));
            }
        values[0] = values[4];
    }
    float peak = horizontalMax(most);
    const float width = 1.0f / e.per;
    const int last = static_cast<int>(e.first + static_cast<float>(e.count) * e.per) + 1;
    const auto turnAt = [&](int n) {
        const float before = p[n] - p[n - 1], up = p[n + 1] - p[n];
        // The top or the bottom of the parabola through this point and the two beside it.
        const float slope = 0.5f * (before + up), inverse = 1.0f / (up - before);
        const float at = (static_cast<float>(n) - slope * inverse - e.first) * width;
        if (! (at >= 0.0f && at < static_cast<float>(e.count)))
            return;
        const float turn = (p[n] - 0.5f * slope * slope * inverse) * one;
        auto& k = line[static_cast<int>(at)];
        k.low = std::min(k.low, turn);
        k.high = std::max(k.high, turn);
        peak = std::max(peak, std::abs(turn));
    };
    for (int n = 0; n <= last; n += 4)
    {
        // Up to a point and down from it, or the other way: the product is below zero, or is −0.
        const auto here = F32x4::load(p + n);
        const auto turns = (here - F32x4::load(p + n - 1)) * (F32x4::load(p + n + 1) - here);
        if (! any(lessThan(bitsOf(turns), I32x4::splat(0))))
            continue;
        std::array<int, 4> bits;
        bitsOf(turns).store(bits.data());
        for (int k = 0; k < 4; ++k)
            if (bits[static_cast<std::size_t>(k)] < 0)
                turnAt(n + k);
    }
    peak_ = peak;
}

// From straight lines close to the curve, which stop at its corners.
void ScopeTrace::lines(const Edges& e, Column* line, float one) noexcept
{
    one /= static_cast<float>(Spot::kOne);
    const auto valueOf = [one](Spot s) { return static_cast<float>(s.x) * one; };
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    int column = -1; // the edge at its right is the next
    Column k {};
    for (int i = static_cast<int>(e.first); i < ScopeCurve::kBlock && column < e.count; ++i)
    {
        const int parts = curve_.trace(i, ends);
        const float each = 1.0f / static_cast<float>(parts), meeting = curve_.cut(i) ? curve_.meeting(i) : 0.0f;
        const auto edge = [&] { return e.first + static_cast<float>(column + 1) * e.per - static_cast<float>(i); };
        float t0 = 0.0f, v0 = valueOf(ends[0]), next = edge();
        for (int p = 1; p <= parts; ++p)
        {
            const float t1 = p == parts ? 1.0f : meeting > 0.0f ? meeting : static_cast<float>(p) * each;
            const float v1 = valueOf(ends[static_cast<std::size_t>(p)]);
            while (next < t1 && column < e.count)
            {
                const float at = v0 + (v1 - v0) * std::clamp((next - t0) / (t1 - t0), 0.0f, 1.0f);
                if (column >= 0)
                {
                    k.to = at;
                    k.low = std::min(k.low, at);
                    k.high = std::max(k.high, at);
                    peak_ = std::max({peak_, k.high, -k.low});
                    line[column] = k;
                }
                k = {at, at, at, at};
                ++column;
                next = edge();
            }
            k.low = std::min(k.low, v1);
            k.high = std::max(k.high, v1);
            t0 = t1;
            v0 = v1;
        }
    }
}

// The picture's trigger trace, to find it again.
void ScopeTrace::remember(const ScopeView& v, double left, double frames) noexcept
{
    at_ += static_cast<double>(v.total);
    marked_ = markedTrace_ >= 0;
    if (! marked_)
        return;
    for (std::size_t m = 0; m < marks_.size(); ++m)
    {
        const double place = (static_cast<double>(m) + 0.5) * frames / kMarks;
        places_.steps[m] = static_cast<int>(place);
        places_.on[m] = static_cast<float>(place - places_.steps[m]);
    }
    const auto x = readerOf(v, markedTrace_);
    const int n = floored(left);
    const auto t = static_cast<float>(left - n);
    const float* piece = x.piece(n, places_);
    auto size = F32x4::zero();
    for (std::size_t m = 0; m < marks_.size(); m += 4)
    {
        const auto mark = x.marks(n, t, piece, places_, m);
        mark.store(marks_.data() + m);
        size = size + abs(mark);
    }
    markSize_ = horizontalSum(size);
}
} // namespace gui::screens
