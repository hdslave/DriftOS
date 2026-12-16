#include "gui/screens/mixer/MasterMeterGraph.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
namespace
{
// One reading of the history by step number (0 = the first since RESET); before the oldest kept and after the newest,
// the nearest there is.
class Reading
{
public:
    Reading(const MasterMeterView& v, const float* ring) noexcept :
        ring_(ring), total_(v.historyTotal), oldest_(total_ - v.historyCount), head_(v.historyHead),
        capacity_(v.historyCapacity)
    {
    }
    float at(std::int64_t step) const noexcept
    {
        auto slot = head_ - static_cast<int>(total_ - std::clamp(step, oldest_, total_ - 1));
        if (slot < 0)
            slot += capacity_;
        return std::max(ring_[slot], MasterMeterGraph::kFloorLufs);
    }
    float between(double step) const noexcept
    {
        const double whole = std::floor(step);
        const auto i = static_cast<std::int64_t>(whole);
        const float a = at(i);
        return a + (at(i + 1) - a) * static_cast<float>(step - whole);
    }

private:
    const float* ring_;
    std::int64_t total_, oldest_;
    int head_, capacity_;
};

// The step whose reading is centred on the moment t: step i covers the `window` steps up to i + 1.
constexpr double centred(double t, int window) noexcept
{
    return t - 1.0 + 0.5 * window;
}
} // namespace

void MasterMeterGraph::set(const MasterMeterView& v, double now, double window, int columns) noexcept
{
    columns_ = begin_ = std::clamp(columns, 0, kMaxColumns);
    if (columns_ == 0 || v.historyCount <= 0 || v.historyCapacity <= 0 || v.historyShortTerm == nullptr ||
        v.historyMomentary == nullptr)
        return;
    const double perColumn = window / columns_, from = now - window;
    const auto oldest = static_cast<double>(v.historyTotal) - v.historyCount;
    const auto edge = [&](int i) { return i == columns_ ? now : from + perColumn * i; };
    begin_ = 0;
    while (begin_ < columns_ && edge(begin_ + 1) <= oldest)
        ++begin_;
    const double newest = now - 1.0; // what NOW shows: the window that ends there
    const Reading average(v, v.historyShortTerm), momentary(v, v.historyMomentary);
    const auto momentaryStep = [&](int i) { return std::min(centred(edge(i), kMomentarySteps), newest); };
    for (int i = begin_; i <= columns_; ++i)
        average_[static_cast<std::size_t>(i)] =
            average.between(std::min(centred(edge(i), kShortTermSteps), newest));
    if (begin_ == columns_)
        return;
    double step = momentaryStep(begin_);
    float at = momentary.between(step);
    for (int c = begin_; c < columns_; ++c)
    {
        const double end = momentaryStep(c + 1);
        const float next = momentary.between(end);
        float low = std::min(at, next), high = std::max(at, next);
        for (auto i = static_cast<std::int64_t>(std::floor(step)) + 1; static_cast<double>(i) < end; ++i)
        {
            const float l = momentary.at(i);
            low = std::min(low, l);
            high = std::max(high, l);
        }
        low_[static_cast<std::size_t>(c)] = low;
        high_[static_cast<std::size_t>(c)] = high;
        step = end;
        at = next;
    }
}
} // namespace gui::screens
