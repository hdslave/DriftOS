// How low and how high a trace goes in every step from one sample to the next, between the two as well.
//
// Worked out once, as the samples come. A picture of WAVE's longer windows, most of which was in the last one too, only
// looks up what its columns hold, and a rolling one has every peak that falls between two samples.
//
// Steps are counted as the samples are: step n goes from sample n to n + 1.
#pragma once

#include "gui/screens/mixer/ScopeCurve.h"
#include "gui/screens/mixer/ScopeView.h"

#include <cstdint>
#include <limits>
#include <vector>

namespace gui::screens
{
class ScopeSpans
{
public:
    // Steps this near the newest sample are not known yet.
    static std::int64_t known(const ScopeView& v) noexcept
    {
        return static_cast<std::int64_t>(v.total) - ScopeCurve::kAfter;
    }
    // Makes the steps up to `to` ready, no further than known(). Those before `keep` will not be asked for again; it
    // has kBefore samples of the take before it. `scale` is full scale in pixels.
    void reach(ScopeCurve& curve, const ScopeView& v, int trace, std::int64_t keep, std::int64_t to, float scale);
    // In full scales, of that step and the ones after it.
    const float* low(std::int64_t step) const noexcept { return low_.data() + (step - base_); }
    const float* high(std::int64_t step) const noexcept { return high_.data() + (step - base_); }

private:
    static constexpr std::int64_t kNever = std::numeric_limits<std::int64_t>::max();
    void block(ScopeCurve& curve, const ScopeView& v, int trace, int count);

    std::vector<float> low_, high_;
    std::int64_t base_ = 0, end_ = kNever; // the first of them, and the first step not worked out
    std::uint64_t take_ = 0;
    float scale_ = 1.0f;
};
} // namespace gui::screens
