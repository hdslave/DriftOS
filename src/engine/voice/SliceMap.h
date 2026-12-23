// The slice view of a Sample track (spec 02-features/slicing.md SLC-003/004/010, audio-engine.md "Sample memory"):
// the immutable table of ≤ 65 frame offsets (model/SliceTable.h) the message thread builds per edit and hands to the
// engine through an ObjectSwap per scene × track. No audio is ever copied: a slice is a region of the track's buffer.
//
// The engine reads it in three places, all O(1) and allocation-free:
//   block start (step 1)     the current scene's 16 tables → the track's sample source and the SLICE pad mapping
//   notes (step 6)           SLICE pad mode: pad → slice 16·windowOffset + pad as a slice-number lock (lock slot 22)
//   sample source (step 8a)  a Full trigger with a slice lock plays [start, end) of that slice (SLC-004)
#pragma once

#include "model/SliceTable.h"

#include <cstdint>

namespace engine::voice
{
using SliceMap = model::slice::SliceTable;
using SliceRegion = model::slice::SliceRegion;

constexpr int kLockSlotSlice = 22; // ParamIndex 22, "slice.number" (sequencer.md "Lockable parameters")

// The region a slice lock selects on a buffer of `frames` frames: the installed table when it was built for this
// buffer, else the default grid of 16 equal slices (a table not yet rebuilt for a new sample, or none).
// False when the slice does not exist (no sound).
bool sliceRegion(const SliceMap* map, std::int64_t frames, int slice, SliceRegion& out) noexcept;

// What a slice adds to the note that plays it: `reverse` turns the direction the note would have had, `cents` add to
// its pitch, `gain` scales it. Neutral unless the installed table was built for this buffer.
struct SliceSound
{
    bool reverse = false;
    float cents = 0.0f, gain = 1.0f;
};
SliceSound sliceSound(const SliceMap* map, std::int64_t frames, int slice) noexcept;
} // namespace engine::voice
