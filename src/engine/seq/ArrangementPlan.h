// The arrangement the engine plays in song mode (ARR-001…008; ported from v1 core/util/arrangement): an immutable
// value built on the message thread from the project (buildArrangementPlan) and installed through the EngineBridge's
// queue, each one in turn; engine/seq/Arranger.h plays it (step 5). The song position (the playing row, its passes
// left, the cued row, the sixteenth) is read from the Arranger by the playhead feed (v1's atomics on the plan are gone).
#pragma once

#include "base/Limits.h"
#include "model/RowEdit.h"

#include <array>
#include <cstdint>
#include <vector>

namespace model
{
struct Project;
}

namespace engine::seq
{
inline constexpr int kMaxRows = base::kArrangerRows; // ARR-001
inline constexpr int kMaxRepeats = 99;                // ARR-002

// One arranger row: 0-based scene and pattern, repeats 1–99, bpm > 0 = a fixed BPM, ≤ 0 = "--" (keep the tempo).
struct SectionRow
{
    std::uint8_t scene = 0, pattern = 0, repeats = 1;
    float bpm = 0.0f;
};

struct ArrangementPlan
{
    std::uint16_t count = 0; // rows 0…kMaxRows; 0 = no arrangement (song mode does nothing)
    std::array<SectionRow, kMaxRows> rows {};
    // startPpq16[i] = the sixteenth at which row i starts (from the pattern lengths when this plan was built);
    // startPpq16[count] = the song length. A step is a sixteenth (SEQ-002), so a row lasts repeats × length.
    std::array<std::int64_t, kMaxRows + 1> startPpq16 {};
    // How the rows moved since the plan before this one, in order (domain::EngineSync fills it in; the message thread
    // frees it with the plan).
    std::vector<model::RowEdit> edits {};

    // Row length of one pass, in sixteenths (the pattern length when this plan was built).
    std::int64_t passLength16(int row) const noexcept
    {
        const auto& r = rows[static_cast<std::size_t>(row)];
        const std::int64_t span =
            startPpq16[static_cast<std::size_t>(row) + 1] - startPpq16[static_cast<std::size_t>(row)];
        return r.repeats > 0 ? span / r.repeats : span;
    }
    // The row that contains sixteenth `pos` (binary search, ≤ 10 steps; −1 when outside the song).
    int rowAt(std::int64_t pos) const noexcept
    {
        if (count == 0 || pos < 0 || pos >= startPpq16[count])
            return -1;
        int lo = 0, hi = count - 1;
        while (lo < hi)
        {
            const int mid = (lo + hi + 1) / 2;
            if (startPpq16[static_cast<std::size_t>(mid)] <= pos)
                lo = mid;
            else
                hi = mid - 1;
        }
        return lo;
    }
};

// Message thread: the plan of `project.arrangement` (rows past kMaxRows dropped; scene / pattern indices masked,
// repeats clamped to 1…kMaxRepeats, the row BPM or "--", pattern lengths clamped to 1…maxSteps: BAR MODE's longest
// pattern, model/BarMode.h), without its edits. No allocation.
void buildArrangementPlan(const model::Project& project, ArrangementPlan& out,
                          int maxSteps = base::kStepsPerPattern) noexcept;
} // namespace engine::seq
