// What PLAYBACK and SLICE know of the selected track's slices (v1 read core::model::SliceSettings through the
// m2 session and core/commands/slice): view "slices" — the slice grid of the selected track in the current scene,
// resolved against its sample (the domain's slicePoints(settings, frames)). Null = the default grid of 16 slices and
// no points (no sample). It also says what the sixteen pads of the scene play, for copying a slice to one. Edits are
// UiCommands (setslice/Commands.md).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui::screens
{
struct SlicePad // one pad's track
{
    int type = 0;                // "track.type": 0 = SAMPLE, the only kind that takes a slice
    bool empty = false;          // a SAMPLE track without a sample
    std::string_view sample {};  // its sample's name
};

struct SliceView
{
    std::uint64_t scene = 0;               // which scene of which open project these are of
    int gridCount = 16;                    // lint-ok: GRID SLICE's count (1 … 64), v1's default
    std::span<const std::int64_t> starts;  // the slice starts in frames (empty: no sample)
    bool customPoints = false;             // points were moved / added: PLAYBACK draws its grid at them (SLC-011)
    std::uint64_t edited = 0;              // bit k = point k was moved or added (GRID SLICE names them before it replaces them)
    bool canAdd = false;                   // a cut has room (fewer than 64 slices)
    int area = 0, lastArea = 0, areaStride = base::kPads; // PADS: area * areaStride is pad 1's slice
    int lastPadSlice = -1;                 // the slice a pad hit last played (SLICE mode), −1 none
    std::uint64_t hitSerial = 0;           // a new hit selects its slice
    bool loading = false;                  // the track's sample is still being read
    std::uint64_t colourOverrides = 0;     // bit k: slice k has a manual colour
    std::array<std::int8_t, base::kSlices> colours {}; // resolved LED palette indices
    // The slices' own sound, on top of the track's (0 = none of its own).
    std::uint64_t sounds = 0;              // bit k: slice k has one
    std::uint64_t reversed = 0;            // bit k: it turns the track's REVERSE around
    std::array<std::int16_t, base::kSlices> pitchCents {};  // ± base::kSlicePitchCents
    std::array<std::int16_t, base::kSlices> levelTenths {}; // tenths of a dB, base::kSliceLevelMin … kSliceLevelMax
    std::span<const SlicePad> pads;        // the sixteen tracks of the scene (empty in tests without an app)
};

// View "slice.auto": the cuts AUTO SLICE would make (popup slice.auto). Empty while the first scan runs, and when there
// is nothing to cut at.
struct AutoSliceView
{
    int sensitivity = 50; // 1–100
    bool busy = false;    // a scan runs: `cuts` are of the one before
    std::uint64_t serial = 0; // changes with any of the others
    std::span<const std::int64_t> cuts;
};
} // namespace gui::screens
