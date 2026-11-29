#pragma once

#include "gui/ThemeTokens.h"

namespace gui::theme
{
// The mixer keeps the Classic panel colours and uses its own bus highlight and level ramp.
inline constexpr tokens::Palette classicMixer = [] {
    auto p = tokens::classic;
    p.surface3 = p.surface2;
    p.accentWeak = 0xff315d7bu;
    p.meterLow = 0xff29ce6bu;
    p.meterMid = 0xffffff00u;
    p.meterHigh = 0xfff33921u;
    return p;
}();
} // namespace gui::theme
