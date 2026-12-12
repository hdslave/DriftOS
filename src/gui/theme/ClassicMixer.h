#pragma once

#include "gui/theme/Theme.h"

#include <string_view>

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

inline const tokens::Palette& mixerPalette(Skin skin) noexcept
{
    return skin == Skin::Classic ? classicMixer : palette(skin);
}

inline const tokens::Palette& screenPalette(Skin skin, std::string_view screen) noexcept
{
    return screen == "mixer" ? mixerPalette(skin) : palette(skin);
}
} // namespace gui::theme
