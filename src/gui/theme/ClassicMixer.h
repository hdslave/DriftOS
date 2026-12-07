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
// DARK and LIGHT share the wide mixer and its matching header, but keep their own colours. The geometry is
// screen-local: HOME, OUTPUT SETTING and every other screen retain the skin's original layout.
inline constexpr tokens::Palette darkMixer = [] {
    auto p = tokens::dark;
    p.classic = true;
    return p;
}();
inline constexpr tokens::Palette lightMixer = [] {
    auto p = tokens::lightContrast;
    p.classic = true;
    return p;
}();

inline const tokens::Palette& mixerPalette(Skin skin) noexcept
{
    if (skin == Skin::Classic)
        return classicMixer;
    if (skin == Skin::Light)
        return lightMixer;
    if (skin == Skin::Dark)
        return darkMixer;
    return palette(skin);
}

// Draw and input dispatch must use the same palette so the header and the wide mixer share their hit geometry.
inline const tokens::Palette& screenPalette(Skin skin, std::string_view screen) noexcept
{
    return screen == "mixer" ? mixerPalette(skin) : palette(skin);
}
} // namespace gui::theme
