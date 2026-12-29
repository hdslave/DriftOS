// What MOTION shows (ported from tristantinus's SP-16 APP, its own design): view "motion.lanes" — the MOTION
// RECORD lanes of the selected track in the current pattern, one row each, with the playback's own line sampled for
// the row's picture. The app fills it from the model; null = no lane.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace gui::screens
{
struct ClipSource;
struct MotionLaneRow
{
    int lane = 0;            // its place in the track's lanes (the commands' b)
    std::string_view name{}; // the parameter ("VOLUME", "FX1 KNOB 3", "CC2 P1")
    bool on = true;          // OFF = kept, not played
    bool recording = false;  // a move records it now
    int points = 0;
    // The value it plays (0–1 of its range) at every 1/8 step, the pattern's end included.
    std::span<const float> curve{};
    int lockSlot = -1;       // model::LockSlot (0–127) matching the lane's parameter, or -1 if none (e.g. CC3 / CC4)
};

struct MotionLanesView
{
    int track = 0;   // 0-based
    int length = 16; // lint-ok: a default pattern length, not a count. The pattern's steps
    std::span<const MotionLaneRow> rows{};
    float playStep = -1; // the position heard, in steps from the pattern's start, while it plays; < 0 = none
    // A lane the page is asked to select (a badge's tap, motion.open), with the request's number.
    int focusLane = -1;
    std::uint32_t focusRequest = 0;
    const ClipSource* clips = nullptr; // the same recordings presented as editable automation clips
};
} // namespace gui::screens
