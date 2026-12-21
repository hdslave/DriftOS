// SET SLICE (setslice/Commands.md, spec 02-features/slicing.md SLC-001…006, SLC-010/011; v1 core/commands/slice
// SlicePoints + SliceCommands, services/analysis/SliceDetect): the slice points of a Sample track as pure integer
// functions over model::SliceSettings and the sample's frame count, and the edits over the CommandBus (one undo step
// each; edit::SetValue<SliceSettings> on the track, a Structure::Slices change that reaches the engine's slice map).
//
// The grid is `gridCount` equal slices from gridStart to the sample end. Earlier projects start at frame 0.
// Manually edited points are stored in SliceSettings::grids as flat
// (tag, frame) pairs — empty for an untouched grid:
//   tag 0…63   grid point `tag` moved to `frame`
//   tag 64     a point added at `frame` (ADD SLICE)
// The slice starts are the grid (with its moved points) plus the added points sorted by frame; a point at or past
// the sample end or on an earlier point's frame is dropped, so slices are never empty. Slice i plays
// [point i, point i+1) with point `count` = the sample end (SLC-004). Every point but slice 1's can be deleted, which
// joins its slice to the one before; without a grid point the rest become a grid of one fewer with moved points. At
// most 64 points. A cut added or deleted takes the SLICE step locks of the scene's patterns with it, so a programmed
// pattern keeps playing the same audio under the new numbers.
//
// Message thread only (the zero-crossing scan reads an immutable SampleBuffer, never the audio thread).
#pragma once

#include "base/Limits.h"
#include "model/SliceTable.h"

#include <array>
#include <cstdint>
#include <span>

namespace dsp
{
struct SampleBuffer;
}
namespace edit
{
class CommandBus;
}
namespace model
{
struct Project;
struct SliceSettings;
}

namespace domain::slice
{
inline constexpr int kMaxSlices = model::slice::kTableSlices;
inline constexpr int kDefaultCount = base::kPads;
inline constexpr std::int64_t kAddedTag = model::slice::kAddedTag;
inline constexpr std::array<int, 6> kGridCounts {2, 4, 8, 16, 32, 64}; // lint-ok: GRID SLICE's rows (SLC-001)
inline constexpr double kZeroCrossingWindowMs = 5.0;                   // SLC-006: ±5 ms

struct SlicePoint
{
    std::int64_t frame = 0;
    std::int8_t grid = -1; // grid index 0…63, −1 = an added point
    bool moved = false;    // a grid point off its equal position
};

struct SlicePoints
{
    std::array<SlicePoint, kMaxSlices> point {};
    int count = 0;           // slices (= points); 0 without a sample
    std::int64_t frames = 0; // the sample end (point `count`)
    std::int64_t start(int slice) const noexcept { return point[static_cast<std::size_t>(slice)].frame; }
    std::int64_t end(int slice) const noexcept
    {
        return slice + 1 < count ? point[static_cast<std::size_t>(slice + 1)].frame : frames;
    }
};

// A grid count from the popup's list (anything else → the nearest valid one, 16 for ≤ 0).
int validCount(int count) noexcept;
// The grid count `s` slices into: its gridCount when 1…64 (files may hold any), else validCount().
int gridCountOf(const model::SliceSettings&) noexcept;
constexpr std::int64_t gridFrame(int g, int count, std::int64_t frames) noexcept
{
    return count <= 0 || frames <= 0 ? 0 : static_cast<std::int64_t>(g) * frames / count;
}
// The sorted slice starts over a sample of `frames` frames (frames ≤ 0: count 0).
SlicePoints slicePoints(const model::SliceSettings&, std::int64_t frames) noexcept;
// AREA (SLC-003): the pads show slices 16·area … 16·area + 15; areas = ⌈count / 16⌉ (at least 1).
int areaCount(int slices) noexcept;
int clampArea(int area, int slices) noexcept;
struct PadArea
{
    int position = 0, last = 0, stride = base::kPads;
};
PadArea padArea(const model::SliceSettings&, int slices) noexcept;
// The engine's table (model/SliceTable.h) over `frames` frames.
model::slice::SliceTable buildTable(const model::SliceSettings&, std::int64_t frames) noexcept;
// Stored edits (moved grid points + added points): the "Reset N moved slice points?" question.
int editedPoints(const model::SliceSettings&) noexcept;
bool canAdd(const model::SliceSettings&, std::int64_t frames) noexcept;
bool canDelete(const model::SliceSettings&, int slice, std::int64_t frames) noexcept;
// The frame in [frame − window, frame + window] nearest to `frame` where the signal (stereo: L + R) changes sign
// between f − 1 and f, or is exactly 0 (ties: the earlier frame; base/ZeroCrossing.h); `frame` clamped to the sample
// when the window holds none.
std::int64_t nearestZeroCrossing(const dsp::SampleBuffer&, std::int64_t frame, int windowFrames) noexcept;
int windowFrames(const dsp::SampleBuffer&, double ms = kZeroCrossingWindowMs) noexcept;

// The edits (scene, track 0-based; `frames` = the track's sample length). False / 0 = nothing changed (no command).
bool setCount(edit::CommandBus&, int scene, int track, int count, std::int64_t frames);
// Moves point `slice` to `frame`, clamped between its neighbours. Consecutive moves of a track coalesce.
bool movePoint(edit::CommandBus&, int scene, int track, int slice, std::int64_t frame, std::int64_t frames);
bool addPoint(edit::CommandBus&, int scene, int track, std::int64_t frame, std::int64_t frames);
bool deletePoint(edit::CommandBus&, int scene, int track, int slice, std::int64_t frames);
bool setArea(edit::CommandBus&, int scene, int track, int area, std::int64_t frames);
// Stored override (−1 = automatic) and the colour shown by a pad in SLICE mode.
int colourOverride(const model::SliceSettings&, int slice) noexcept;
int sliceColour(const model::SliceSettings&, int slice) noexcept;
bool setSliceColour(edit::CommandBus&, int scene, int track, int slice, int colour, std::int64_t frames);
// AUTO SLICE's result. A step lock and a colour go to the new slice their old cut falls in, or to the cut up to `reach`
// frames later, which is the old one on its zero crossing.
int changedSliceLocks(const model::Project&, int scene, int track, std::span<const std::int64_t> starts,
                      std::int64_t frames, std::int64_t reach = 0);
bool applyGrid(edit::CommandBus&, int scene, int track, std::span<const std::int64_t> starts, std::int64_t frames,
               std::int64_t reach = 0);
// Every cut onto the zero crossing nearest to it (ZERO SNAP's window), except a start at frame 0 and one whose
// crossing would meet its neighbour. One undo step; false = they all were there already.
bool snapToZero(edit::CommandBus&, int scene, int track, const dsp::SampleBuffer&);
} // namespace domain::slice
