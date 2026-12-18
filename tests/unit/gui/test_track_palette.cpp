// The sixteen PAD COLORs match across the themes and the pads' LEDs (requested: "the led and classic theme track
// colors dont really match ... make sure all match in all themes"): colour n has one OKLCH hue (base/TrackPalette.h
// kTrackHues) in DARK and LIGHT's tokens, DRIFTOS's inks, SP-16 CLASSIC's strips and the LED drive, and the LED drive
// is CLASSIC's strip as linear light (tools/gen/gen_track_palette.py).
#include "base/TrackPalette.h"
#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <set>

namespace
{
double decode(double c)
{
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

struct Linear
{
    double r, g, b;
};

Linear linearOf(std::uint32_t srgb) // the screen's sRGB as light
{
    return {decode(((srgb >> 16) & 255u) / 255.0), decode(((srgb >> 8) & 255u) / 255.0), decode((srgb & 255u) / 255.0)};
}

Linear driveOf(std::uint32_t led) // the LED drive is linear already
{
    return {((led >> 16) & 255u) / 255.0, ((led >> 8) & 255u) / 255.0, (led & 255u) / 255.0};
}

double hueOf(Linear c) // OKLCH hue in degrees, 0…360
{
    const double l = std::cbrt(0.4122214708 * c.r + 0.5363325363 * c.g + 0.0514459929 * c.b);
    const double m = std::cbrt(0.2119034982 * c.r + 0.6806995451 * c.g + 0.1073969566 * c.b);
    const double s = std::cbrt(0.0883024619 * c.r + 0.2817188376 * c.g + 0.6299787005 * c.b);
    const double a = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
    const double b = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
    const double h = std::atan2(b, a) * 180.0 / 3.14159265358979323846;
    return h < 0 ? h + 360.0 : h;
}

double hueError(double hue, int target) // signed, −180…180
{
    double d = std::fmod(hue - target + 540.0, 360.0) - 180.0;
    return d;
}
} // namespace

TEST_CASE("theme.palette: PAD COLOR n is one hue in every theme and on the LEDs", "[ui][theme][colour]")
{
    namespace tk = gui::tokens;
    for (int n = 1; n <= base::kTrackColours; ++n)
    {
        const int hue = base::kTrackHues[static_cast<std::size_t>(n - 1)];
        INFO("PAD COLOR " << n << " (hue " << hue << ")");
        // DARK and LIGHT: the generated tokens, as close as sRGB's gamut lets them be.
        CHECK(std::abs(hueError(hueOf(linearOf(gui::theme::trackColour(n) & 0xFFFFFFu)), hue)) < 3.0);
        CHECK(std::abs(hueError(hueOf(linearOf(gui::theme::trackColour(tk::lightContrast, n) & 0xFFFFFFu)), hue)) < 3.0);
        // DRIFTOS's inks and SP-16 CLASSIC's strips.
        CHECK(std::abs(hueError(hueOf(linearOf(gui::theme::trackColour(tk::driftos, n) & 0xFFFFFFu)), hue)) < 0.5);
        CHECK(std::abs(hueError(hueOf(linearOf(gui::theme::trackColour(tk::classic, n) & 0xFFFFFFu)), hue)) < 0.5);
        // The LED: its drive as light.
        CHECK(std::abs(hueError(hueOf(driveOf(gui::theme::kLedColours[static_cast<std::size_t>(n - 1)])), hue)) < 1.0);
    }
}

TEST_CASE("theme.palette: an LED shows SP-16 CLASSIC's strip as light, fully on", "[ui][theme][colour]")
{
    std::set<std::uint32_t> seen;
    for (std::size_t i = 0; i < base::kTrackLedColours.size(); ++i)
    {
        INFO("PAD COLOR " << i + 1);
        const auto light = linearOf(base::kClassicTrackColours[i]);
        const double top = std::max({light.r, light.g, light.b});
        const auto led = base::kTrackLedColours[i];
        const int drive[] = {static_cast<int>((led >> 16) & 255u), static_cast<int>((led >> 8) & 255u),
                             static_cast<int>(led & 255u)};
        const double want[] = {255.0 * light.r / top, 255.0 * light.g / top, 255.0 * light.b / top};
        CHECK(std::max({drive[0], drive[1], drive[2]}) == 255);
        for (int ch = 0; ch < 3; ++ch)
            if (drive[ch] != 0)
                CHECK(std::abs(drive[ch] - want[ch]) <= 0.5);
            else
                CHECK(want[ch] < 2.0); // left off only where the panel's 74 steps would round it to nothing
        seen.insert(led);
    }
    CHECK(seen.size() == base::kTrackLedColours.size());
}
