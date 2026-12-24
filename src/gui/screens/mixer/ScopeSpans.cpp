#include "gui/screens/mixer/ScopeSpans.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

namespace gui::screens
{
void ScopeSpans::reach(ScopeCurve& curve, const ScopeView& v, int trace, std::int64_t keep, std::int64_t to,
                       float scale)
{
    // What a corner is and how close is close enough depend on the scale: another one, and it all begins again.
    if (take_ != v.first || keep < base_ || keep > end_ || end_ > known(v) || scale > 2.0f * scale_ ||
        scale < 0.5f * scale_)
    {
        base_ = end_ = keep;
        take_ = v.first;
        scale_ = scale;
    }
    while (end_ < to)
    {
        const int count = static_cast<int>(std::min<std::int64_t>(ScopeCurve::kBlock, known(v) - end_));
        if (count <= 0)
            return;
        const auto held = static_cast<std::size_t>(end_ - base_), more = static_cast<std::size_t>(count) + 3;
        if (held + more > low_.size())
        {
            // To the front with those still wanted. With a quarter to spare that is every few pictures.
            const auto from = static_cast<std::size_t>(keep - base_), kept = held - from;
            const auto room = std::max(kept, static_cast<std::size_t>(to - keep)) + 2 * ScopeCurve::kBlock;
            std::move(low_.data() + from, low_.data() + held, low_.data());
            std::move(high_.data() + from, high_.data() + held, high_.data());
            base_ = keep;
            if (low_.size() < room + room / 8)
            {
                low_.resize(room + room / 4);
                high_.resize(room + room / 4);
            }
        }
        block(curve, v, trace, count);
        end_ += count;
    }
}

void ScopeSpans::block(ScopeCurve& curve, const ScopeView& v, int trace, int count)
{
    constexpr float kClose = 0.25f; // pixels
    curve.load({v.traces[static_cast<std::size_t>(trace)].samples, 0.0f, scale_},
               static_cast<std::uint32_t>(v.capacity) - 1u, static_cast<std::uint32_t>(end_), count);
    float* low = low_.data() + (end_ - base_);
    float* high = high_.data() + (end_ - base_);
    const float one = 1.0f / scale_;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    for (int from = 0, to = 0; from < count; from = to)
    {
        const bool beside = curve.besideCorner(from);
        for (to = curve.corners() ? from + 1 : count; to < count && curve.besideCorner(to) == beside;)
            ++to;
        if (! beside)
        {
            const float missed = curve.missed(from, to - from);
            curve.spans(from, to - from, missed < kClose ? 1 : missed < 16.0f * kClose ? 2 : ScopeCurve::kDense, one,
                        low + from, high + from);
            continue;
        }
        for (int i = from; i < to; ++i)
        {
            // The samples themselves, and the ends of the lines between them.
            const float a = curve.at(i).x, b = curve.at(i + 1).x;
            float l = std::min(a, b), h = std::max(a, b);
            const int parts = curve.trace(i, ends);
            for (int k = 1; k < parts; ++k)
            {
                const auto spot = static_cast<float>(ends[static_cast<std::size_t>(k)].x);
                const float x = spot / static_cast<float>(Spot::kOne);
                l = std::min(l, x);
                h = std::max(h, x);
            }
            low[i] = l * one;
            high[i] = h * one;
        }
    }
}
} // namespace gui::screens
