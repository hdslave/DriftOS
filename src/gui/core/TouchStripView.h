// Who has the touch strip besides the ribbon (view "touchStrip", the app's): the screens that take it over while
// their STRIP is on (XFADER, XY FX…), in the engine's order — owners[0] has it, the others are assigned and wait for
// it. The status row shows them as STRIP chips in the theme accent, so a strip taken from another screen stays visible.
#pragma once

#include <array>
#include <string_view>

namespace gui
{
inline constexpr std::string_view kTouchStripView = "touchStrip";

struct TouchStripView
{
    static constexpr int kMaxOwners = 4;
    std::array<std::string_view, kMaxOwners> owners{};
    int count = 0; // 0: the ribbon has the strip (no chip)
};
} // namespace gui
