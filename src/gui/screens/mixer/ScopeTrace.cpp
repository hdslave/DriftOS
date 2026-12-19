#include "gui/screens/mixer/ScopeTrace.h"

#include "gui/screens/mixer/ScopePeak.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace gui::screens
{
namespace
{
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
    // Between samples: the cubic through the two on either side (Catmull-Rom).
    float between(double at) const noexcept
    {
        const int n = floored(at);
        return between(n, static_cast<float>(at - n));
    }
    float between(int n, float t, bool held = false) const noexcept
    {
        const bool inside = held || (n - 1 >= -have && n + 2 < 0);
        const float a = inside ? known(n - 1) : (*this)[n - 1], b = inside ? known(n) : (*this)[n];
        const float c = inside ? known(n + 1) : (*this)[n + 1], d = inside ? known(n + 2) : (*this)[n + 2];
        return b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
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
    // The last column whose right edge has been heard.
    auto last = static_cast<std::int64_t>(std::floor(static_cast<double>(v.total) / per));
    while (last >= 0 && edge(last + 1) >= 0)
        --last;
    const std::int64_t left = last - columns_ + 1;
    if (per != perColumn_ || take_ != v.first || rollSize_ != static_cast<std::size_t>(columns_) || last < rolledTo_)
    {
        perColumn_ = per;
        take_ = v.first;
        rollSize_ = static_cast<std::size_t>(columns_);
        const auto oldest = static_cast<double>(v.total) - samplesHeld(v);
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
    auto slot = place(start);
    for (auto k = start; k <= last; ++k)
    {
        const int a = edge(k), b = edge(k + 1);
        for (int t = 0; t < ScopeView::kTraces; ++t)
        {
            const auto x = readerOf(v, t);
            float low = x[a], high = low;
            for (int n = a + 1; n <= b; ++n)
            {
                const float s = x.known(n);
                low = s < low ? s : low;
                high = s > high ? s : high;
            }
            auto& column = lines_[static_cast<std::size_t>(t)][slot];
            column = {x[a], x[b], low, high};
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
    const int from = std::max(static_cast<int>(std::ceil(latest - std::max(frames, 0.05 * v.rate))),
                              static_cast<int>(std::ceil(lead)) + 2 - samplesHeld(v));
    if (from >= to)
        return 0.0;
    const float most = scopePeak(x.x, x.mask, x.end + static_cast<std::uint32_t>(from), to - from + 1);
    if (most < 1e-5f) // −100 dBFS: silence
        return 0.0;
    const float below = -0.08f * most; // it has to have been this far under zero since the last one
    rises_.clear();
    double newest = 0.0;
    bool armed = false;
    const double step = frames / kMarks;
    for (int n = from; n <= to; ++n)
    {
        const float s = x.known(n);
        if (s < 0.0f || ! armed)
        {
            armed = armed || s < below;
            continue;
        }
        armed = false;
        const float before = x.known(n - 1);
        const double at = n - 1 + static_cast<double>(-before / (s - before));
        if (at > latest)
            break;
        newest = at;
        if (marked_)
            rises_.emplace_back(at, 0.0f);
    }
    if (! marked_ || rises_.empty())
        return newest;

    // Every error term is nonnegative. A partial sum above the best tolerance can never win, even
    // if a later candidate tightens it. Start at the newest, which wins all ties.
    const auto tolerance = [this](float error) { return error * 1.05f + 0.02f * markSize_ + 1e-6f; };
    float enough = std::numeric_limits<float>::infinity();
    for (auto it = rises_.rbegin(); it != rises_.rend(); ++it)
    {
        const double left = it->first - lead;
        float error = 0.0f;
        for (int m = 0; m < kMarks; ++m)
        {
            // The search bounds reserve the neighbours on both sides of every mark.
            const double pos = left + (m + 0.5) * step;
            const int at = floored(pos);
            error += std::abs(x.between(at, static_cast<float>(pos - at), true) - marks_[static_cast<std::size_t>(m)]);
            if (error > enough)
                break;
        }
        it->second = error;
        if (it == rises_.rbegin() && error <= tolerance(0.0f))
            return newest;
        enough = std::min(enough, tolerance(error));
    }
    // The newest of those as near as the nearest.
    for (auto it = rises_.rbegin(); it != rises_.rend(); ++it)
        if (it->second <= enough)
            return it->first;
    return 0.0;
}

void ScopeTrace::stand(const ScopeView& v, const Ask& ask)
{
    const double frames = ask.seconds * v.rate, per = frames / columns_;
    const double lead = static_cast<double>(kTriggerAt) * frames;
    // The newest place it can begin: what follows fills the screen, and the cubic needs two samples more.
    const double latest = lead - frames - 3.0;
    const int trace = ask.trigger >= 0 ? std::min(ask.trigger, ScopeView::kTraces - 1) : -1;
    marked_ = marked_ && trace == markedTrace_ && frames == markedFrames_ && v.first == markedTake_;
    markedTrace_ = trace;
    markedFrames_ = frames;
    markedTake_ = v.first;
    at_ = latest;
    if (trace >= 0)
        if (const double found = findTrigger(v, latest, frames); found < 0.0)
        {
            at_ = found;
            triggered_ = true;
        }
    const double left = at_ - lead;
    begin_ = std::clamp(static_cast<int>(std::ceil((-samplesHeld(v) - left) / per)), 0, columns_);
    // Both traces use exactly the same sub-sample position and column boundaries.
    static_assert(ScopeView::kTraces == 2);
    const Reader readers[] {readerOf(v, 0), readerOf(v, 1)};
    const double start = left + begin_ * per;
    float from[] {readers[0].between(start), readers[1].between(start)};
    int next = floored(start) + 1;
    for (int c = begin_; c < columns_; ++c)
    {
        const double b = left + (c + 1) * per;
        const int n = floored(b), until = n + (n < b ? 1 : 0);
        const auto fraction = static_cast<float>(b - n);
        for (std::size_t t = 0; t < ScopeView::kTraces; ++t)
        {
            const auto& x = readers[t];
            const float to = x.between(n, fraction);
            Column k {from[t], to, std::min(from[t], to), std::max(from[t], to)};
            for (int i = next; i < until; ++i)
            {
                const float s = x[i];
                k.low = std::min(k.low, s);
                k.high = std::max(k.high, s);
            }
            lines_[t][static_cast<std::size_t>(c)] = k;
            peak_ = std::max({peak_, k.high, -k.low});
            from[t] = to;
        }
        next = std::max(next, until);
    }
    at_ += static_cast<double>(v.total);
    marked_ = trace >= 0;
    if (! marked_)
        return;
    const auto x = readerOf(v, trace);
    markSize_ = 0.0f;
    for (int m = 0; m < kMarks; ++m)
    {
        const float mark = x.between(left + (m + 0.5) * frames / kMarks);
        marks_[static_cast<std::size_t>(m)] = mark;
        markSize_ += std::abs(mark);
    }
}
} // namespace gui::screens
