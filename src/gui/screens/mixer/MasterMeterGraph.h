// What MASTER METER's graph shows, column by column: SHORT TERM as the average line, MOMENTARY as the range around it.
//
// Both readings look back: the engine's SHORT TERM at a step is the mean of the 30 steps (3 s) up to it, MOMENTARY's of
// the last 4 (0.4 s). Drawn where it was read, the average would trail what it averages by half its window, 1.5 s. So a
// reading is drawn at the middle of the time it covers: the line at any moment is the mean loudness of the 3 s around
// it. The last 1.5 s have no whole window around them yet; there the line holds the newest one, which is the SHORT
// TERM readout, up to NOW.
//   The line is the engine's reading at the columns' edges, straight between two steps: no column rounds it up or down,
// at any HISTORY. A column's MOMENTARY is everything it passed through in that column's time, its lowest to its
// highest, so a long HISTORY drops neither the hits nor the gaps between them.
#pragma once

#include "gui/screens/mixer/MasterMeterView.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace gui::screens
{
class MasterMeterGraph
{
public:
    static constexpr int kMaxColumns = 600;
    static constexpr int kShortTermSteps = 30, kMomentarySteps = 4; // the engine's windows, in 100 ms steps
    static constexpr float kFloorLufs = -80.0f;                     // silence: below every TARGET's scale

    // `columns` columns over the `window` steps up to `now` (steps since RESET, fractions too).
    void set(const MasterMeterView& v, double now, double window, int columns) noexcept;

    int columns() const noexcept { return columns_; }
    int begin() const noexcept { return begin_; } // the first column with something measured; columns(): none
    // LUFS. The average at edge i: column c runs from edge c to edge c + 1.
    float average(int edge) const noexcept { return average_[static_cast<std::size_t>(edge)]; }
    float low(int column) const noexcept { return low_[static_cast<std::size_t>(column)]; }
    float high(int column) const noexcept { return high_[static_cast<std::size_t>(column)]; }

private:
    int columns_ = 0, begin_ = 0;
    std::array<float, kMaxColumns + 1> average_ {};
    std::array<float, kMaxColumns> low_ {}, high_ {};
};
} // namespace gui::screens
