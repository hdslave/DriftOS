// MIDI FX (midifx/Commands.md; ported from tristantinus's SP-16 APP, its own design): view "midiFx.slots" — the
// selected track's three MIDI FX slots in the current scene (effect, values, BYPASS), whether the track takes MIDI FX
// (MIDI, AS-1 and PLUGIN tracks) and can freeze them (MIDI and AS-1), the current pattern's MIDI FX OFF for the
// track, the slot the MIDI FX page edits (a session value, midiFx.select) and the last FREEZE TO PATTERN. `changes`
// moves whenever anything here does (strips rebind on it). Null: no project.
#pragma once

#include "params/MidiFx.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens
{
inline constexpr std::string_view kMidiFxView = "midiFx.slots";
// The slots' names: on the page ("FX1") and on the TRACK MENU and the strip ("MIDI FX1").
inline constexpr std::array<std::string_view, params::midifx::kSlots> kMidiFxSlotNames {"FX1", "FX2", "FX3"};
inline constexpr std::array<std::string_view, params::midifx::kSlots> kMidiFxTitles {"MIDI FX1", "MIDI FX2", "MIDI FX3"};

struct MidiFxSlotView
{
    int type = 0; // params::midifx::Type (0 = empty)
    params::midifx::Values values {};
    bool bypass = false;
};

// The last FREEZE TO PATTERN (midiFx.freeze): refused (`why`, `noEmptyPattern`) or done (`lines`, the report).
struct MidiFxFreezeView
{
    int source = -1, target = -1; // patterns, 0-based
    std::string why;
    bool noEmptyPattern = false;  // refused for want of an empty pattern: replacing the shown one is offered
    std::vector<std::string> lines;
};

struct MidiFxSlotsView
{
    std::array<MidiFxSlotView, params::midifx::kSlots> slots {};
    bool takes = false;      // the track type takes MIDI FX
    bool freezable = false;  // FREEZE TO PATTERN: MIDI and AS-1 tracks
    bool patternOff = false; // the current pattern plays the track's steps dry
    int selected = 0;        // the slot the MIDI FX page edits (0–2)
    std::uint32_t changes = 0;
    MidiFxFreezeView freeze;
};
} // namespace gui::screens
