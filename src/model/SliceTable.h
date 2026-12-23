// The slice table the engine plays (spec 02-features/slicing.md SLC-003/004/010/011, audio-engine.md "Sample
// memory": voices read through a slice view, slicing never copies audio). An immutable plain value — at most 65 frame
// offsets and each slice's own sound — built on the message thread from the track's slice settings and its sample's
// frame count and handed to the engine per scene × track through an ObjectSwap; engine/voice/SliceMap.h is the engine's
// name for it.
// It lives in model/ because both halves use it: services builds it, the engine reads it.
//
// Pad → region is O(1): slice = firstPadSlice + pad (pad 0 = bottom-left), region = [points[s], points[s + 1]).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <type_traits>

namespace model::slice
{
inline constexpr int kTableSlices = 64;
inline constexpr int kAddedTag = kTableSlices;

struct SliceRegion // end = the next slice's start (SLC-004)
{
    std::int64_t start = 0, end = 0;
    friend constexpr bool operator== (const SliceRegion&, const SliceRegion&) = default;
};

inline constexpr auto kUnityGains = [] {
    std::array<float, kTableSlices> gains {};
    gains.fill(1.0f);
    return gains;
}();

struct SliceTable
{
    std::int32_t slices = 0;  // 0 (no sample) … 64
    std::int32_t firstPadSlice = 0;
    std::int64_t frames = 0;  // the sample's frame count the table was built for (points[slices] = frames)
    std::array<std::int64_t, kTableSlices + 1> points {};
    // Each slice's own sound (model::SliceSound, in range), neutral for one that has none.
    std::uint64_t reversed = 0;                       // bit s: slice s turns the track's REVERSE around
    std::array<std::int16_t, kTableSlices> cents {};  // added to the track's PITCH
    std::array<float, kTableSlices> gain = kUnityGains; // LEVEL, exactly 1 at 0 dB
    friend constexpr bool operator== (const SliceTable&, const SliceTable&) = default;

    constexpr int count() const noexcept { return slices; }
    // Region of slice `s` (0-based); an empty region for a slice that does not exist.
    constexpr SliceRegion region(int s) const noexcept
    {
        return s >= 0 && s < slices && s < kTableSlices ? SliceRegion {points[static_cast<std::size_t>(s)], points[static_cast<std::size_t>(s + 1)]}
                                    : SliceRegion {};
    }
    // Pad 0–15 → slice firstPadSlice + pad, −1 when the grid has no such slice.
    constexpr int sliceForPad(int pad) const noexcept
    {
        if (pad < 0 || pad >= base::kPads || firstPadSlice < 0 || firstPadSlice >= slices)
            return -1;
        const int s = firstPadSlice + pad;
        return s < slices ? s : -1;
    }
    // GRID SNAP (SLC-011, PLY-004): the slice point nearest to `frame` (ties: the earlier one); `frame` itself
    // without slices.
    constexpr std::int64_t snap(std::int64_t frame) const noexcept
    {
        if (slices <= 0)
            return frame;
        int lo = 0, hi = slices; // binary search over points[0…slices]
        while (lo < hi)
        {
            const int mid = (lo + hi) / 2;
            if (points[static_cast<std::size_t>(mid)] < frame)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == 0)
            return points[0];
        const std::int64_t a = points[static_cast<std::size_t>(lo - 1)], b = points[static_cast<std::size_t>(lo)];
        return frame - a <= b - frame ? a : b;
    }
};
static_assert(std::is_trivially_copyable_v<SliceTable>, "the slice table is a plain value");

} // namespace model::slice
