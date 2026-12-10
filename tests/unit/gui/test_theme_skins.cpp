// The THEME skins' building blocks (gui/theme/Skin.h, Theme.h, ThemeArt.h, DrawList square corners): the saved value →
// skin → palette mapping, the DRIFTOS track inks, the square-cornered DrawList, the artwork images and the Classic
// header's two glyphs.
#include "gui/render/DrawList.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/theme/ThemeArt.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>

using gui::theme::Skin;
namespace tk = gui::tokens;

namespace
{
// The OKLCH hue in degrees of an sRGB colour (OKLab, Björn Ottosson 2020).
double okHue(std::uint32_t rgb)
{
    auto lin = [](std::uint32_t c)
    {
        const double v = static_cast<double>(c & 255u) / 255.0;
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    const double r = lin(rgb >> 16), g = lin(rgb >> 8), b = lin(rgb);
    const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    const double a = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
    const double bb = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
    const double h = std::atan2(bb, a) * 180.0 / 3.14159265358979323846;
    return h < 0 ? h + 360 : h;
}
double hueGap(double a, double b)
{
    const double d = std::fmod(std::fabs(a - b), 360.0);
    return d > 180 ? 360 - d : d;
}
} // namespace

TEST_CASE("theme.skins: a saved THEME value names its skin and palette; an unknown one is DARK", "[ui][theme]")
{
    using gui::theme::palette;
    using gui::theme::skinFromPreference;
    CHECK(skinFromPreference(0) == Skin::Dark);
    CHECK(skinFromPreference(1) == Skin::Light);
    CHECK(skinFromPreference(2) == Skin::DriftOS);
    CHECK(skinFromPreference(1.6f) == Skin::DriftOS); // the nearest option
    CHECK(skinFromPreference(3) == Skin::Classic);
    CHECK(skinFromPreference(9) == Skin::Dark);
    CHECK(skinFromPreference(-1) == Skin::Dark);
    CHECK(&palette(Skin::Dark) == &tk::dark);
    CHECK(&palette(Skin::Light) == &tk::lightContrast);
    CHECK(&palette(Skin::DriftOS) == &tk::driftos);
    CHECK(&palette(Skin::Classic) == &tk::classic);
    CHECK(&palette(true) == &tk::dark);
    CHECK(&palette(false) == &tk::lightContrast);
    // The palettes' geometry: the spec's are the token look, DRIFTOS is its inks on the Classic geometry.
    CHECK_FALSE(tk::dark.classic);
    CHECK_FALSE(tk::dark.driftos);
    CHECK_FALSE(tk::lightContrast.classic);
    CHECK_FALSE(tk::lightContrast.driftos);
    CHECK(gui::theme::screenPalette(Skin::Light, "mixer").classic);
    CHECK(gui::theme::screenPalette(Skin::Light, "mixer").outlined);
    CHECK(gui::theme::screenPalette(Skin::Light, "mixer").bg == tk::lightContrast.bg);
    CHECK_FALSE(gui::theme::screenPalette(Skin::Light, "home").classic);
    CHECK_FALSE(gui::theme::screenPalette(Skin::Light, "mixer.output").classic);
    CHECK(gui::theme::screenPalette(Skin::Dark, "mixer").classic);
    CHECK_FALSE(gui::theme::screenPalette(Skin::Dark, "mixer").outlined);
    CHECK(gui::theme::screenPalette(Skin::Dark, "mixer").bg == tk::dark.bg);
    CHECK_FALSE(gui::theme::screenPalette(Skin::Dark, "home").classic);
    CHECK_FALSE(gui::theme::screenPalette(Skin::Dark, "mixer.output").classic);
    CHECK_FALSE(gui::theme::darkMixer.customTrackColours);
    CHECK_FALSE(gui::theme::lightMixer.customTrackColours);
    CHECK(tk::classic.customTrackColours);
    CHECK(tk::driftos.customTrackColours);
    CHECK(&gui::theme::screenPalette(Skin::Classic, "mixer") == &gui::theme::classicMixer);
    CHECK(tk::lightContrast.outlined);
    CHECK_FALSE(tk::dark.outlined);
    CHECK_FALSE(tk::driftos.outlined);
    CHECK_FALSE(tk::classic.outlined);
    CHECK(gui::theme::trackLabelInk(tk::lightContrast) == tk::lightContrast.text1);
    CHECK(gui::theme::trackLabelInk(tk::lightContrast, true) == tk::lightContrast.onAccent);
    CHECK(tk::driftos.classic);
    CHECK(tk::driftos.driftos);
    CHECK(tk::classic.classic); // SP-16 CLASSIC: the geometry without DRIFTOS's inks
    CHECK_FALSE(tk::classic.driftos);
    CHECK(tk::classic.bg == 0xFF080B0Du);
    CHECK(tk::driftos.bg == 0xFF020004u); // app-tokens.json color.driftos
    CHECK(tk::driftos.accent == 0xFFD398FFu);
}

TEST_CASE("theme.skins: DRIFTOS and SP-16 CLASSIC have their own track inks; the spec's keep the tokens", "[ui][theme]")
{
    using gui::theme::trackColour;
    using gui::theme::trackIndicator;
    for (int t = 1; t <= 16; ++t)
    {
        CHECK(trackColour(tk::dark, t) == trackColour(t));
        CHECK(trackColour(gui::theme::darkMixer, t) == trackColour(t));
        CHECK(trackColour(gui::theme::darkMixer, t, true) == trackColour(t, true));
        CHECK(trackColour(tk::lightContrast, t, true) == trackColour(t, true));
        CHECK(trackColour(gui::theme::lightMixer, t) == trackColour(t));
        CHECK(trackColour(gui::theme::lightMixer, t, true) == trackColour(t, true));
        CHECK(trackIndicator(tk::dark, t) == trackColour(t));
        CHECK(trackIndicator(tk::driftos, t) == trackColour(tk::driftos, t));
        CHECK(trackColour(tk::driftos, t) != trackColour(t));
    }
    CHECK(trackColour(tk::driftos, 1) == 0xFFFF8B7Fu);                          // RED
    CHECK(trackColour(tk::driftos, 3) == 0xFFFF9440u);                          // ORANGE
    CHECK(trackColour(tk::driftos, 16) == 0xFFFF869Cu);                         // ROSE
    CHECK(trackColour(tk::driftos, 1, true) == 0xFF7F453Fu);                    // dim: half brightness
    CHECK(trackColour(gui::theme::faded(tk::driftos, 0.5f), 1) >> 24 == 0x80u); // fades with the screen
    // SP-16 CLASSIC: saturated strips for the same pads; its markers keep the token colours.
    CHECK(trackColour(tk::classic, 1) == 0xFFF04A3Au);
    CHECK(trackColour(tk::classic, 16) == 0xFFF33E75u);
    CHECK(trackIndicator(tk::classic, 1) == trackColour(1));
}

TEST_CASE("theme.skins: every skin draws PAD COLOR n in colour n's hue, as the pads' LEDs show it", "[ui][theme]")
{
    // PAD COLOR's names (RED, VERMILION, ORANGE … ROSE) and the LEDs keep one order; a skin changes only the shade.
    // Colour n's hue is the tokens' (tokens.json color.track.n.hue). The token colours' own hexes sit within 3° of it,
    // DRIFTOS's inks within 1°, SP-16 CLASSIC's strips within 10°.
    using gui::theme::trackColour;
    struct Skinned
    {
        const tk::Palette* palette;
        double tolerance;
    };
    const Skinned skins[] = {{&tk::dark, 3.0},
                             {&tk::lightContrast, 3.0},
                             {&tk::driftos, 1.0},
                             {&tk::classic, 10.0},
                             {&gui::theme::darkMixer, 3.0},
                             {&gui::theme::lightMixer, 3.0},
                             {&gui::theme::classicMixer, 10.0}};
    for (const auto& s : skins)
        for (int t = 1; t <= 16; ++t)
        {
            CAPTURE(t, s.palette->driftos, s.palette->classic);
            const double hue = tk::track[t - 1].hue;
            CHECK(hueGap(okHue(trackColour(*s.palette, t)), hue) <= s.tolerance);
            CHECK(hueGap(okHue(gui::theme::trackIndicator(*s.palette, t)), hue) <= s.tolerance);
        }
}

TEST_CASE("theme.skins: a square-cornered DrawList keeps only circles round", "[ui][theme][render]")
{
    gui::DrawList dl;
    dl.fill({0, 0, 100, 40}, 0xFF000000u, 8);
    dl.setSquareCorners(true);
    dl.fill({0, 0, 100, 40}, 0xFF000000u, 8);      // a key: square
    dl.stroke({0, 0, 100, 40}, 0xFF000000u, 2, 6); // its outline: square
    dl.fill({0, 0, 12, 12}, 0xFF000000u, 6);       // a dot: round
    dl.fill({0, 0, 12, 12}, 0xFF000000u, 2);       // a small square key: square
    dl.clear();                                    // kept across frames
    dl.fill({0, 0, 40, 40}, 0xFF000000u, 30);      // a knob: round
    dl.setSquareCorners(false);
    dl.fill({0, 0, 100, 40}, 0xFF000000u, 8);
    const auto c = dl.commands();
    REQUIRE(c.size() == 2);
    CHECK(c[0].radius == 30);
    CHECK(c[1].radius == 8);

    gui::DrawList sq;
    sq.setSquareCorners(true);
    sq.fill({0, 0, 100, 40}, 0xFF000000u, 8);
    sq.stroke({0, 0, 100, 40}, 0xFF000000u, 2, 6);
    sq.fill({0, 0, 12, 12}, 0xFF000000u, 6);
    sq.fill({0, 0, 12, 12}, 0xFF000000u, 2);
    const auto s = sq.commands();
    REQUIRE(s.size() == 4);
    CHECK(s[0].radius == 0);
    CHECK(s[1].radius == 0);
    CHECK(s[2].radius == 6);
    CHECK(s[3].radius == 0);
}

TEST_CASE("theme.skins: the DRIFTOS artwork is made once at panel resolution and reused", "[ui][theme]")
{
    gui::DrawList dl;
    gui::theme::drawFlare(dl, {0, 0, 1280, 768});
    CHECK(dl.commands().size() == 1);
    gui::theme::drawKnobWash(dl, {0, 648, 1280, 120});
    CHECK(dl.commands().size() == 2);
    gui::theme::drawSelectionInk(dl, {29, 173, 272, 102}, 0x80020004u);
    gui::theme::drawSelectionInk(dl, {311, 173, 272, 102}, 0xFF020004u); // the same size: the same crop
    gui::theme::drawSelectionInk(dl, {16, 300, 1248, 44}, 0xFF020004u);  // a list row
    const auto c = dl.commands();
    REQUIRE(c.size() == 5);
    for (const auto& cmd : c)
    {
        REQUIRE(cmd.op == gui::DrawCmd::Op::Image);
        REQUIRE(cmd.image != nullptr);
    }
    const auto& flare = *c[0].image;
    CHECK(flare.width == 800);
    CHECK(flare.height == 480);
    CHECK((flare.pixels[0] >> 24) == 0xFFu); // opaque art
    CHECK(c[1].image->width == 800);
    CHECK(c[1].image->height == 75);
    CHECK(c[2].image->width == 170); // 272 × 102 lpx at 0.625
    CHECK(c[2].image->height == 64);
    CHECK(c[2].image->stride == 800); // a crop of the 800-wide print
    CHECK(c[3].image == c[2].image);
    CHECK(c[2].argb == 0x80FFFFFFu); // only the ink's alpha: the print fades with the screen
    CHECK(c[4].image->width == 780);
    CHECK(c[4].image->height == 28);
    // Drawn again: the same images (the renderers keep a texture or a damage entry per image).
    gui::DrawList again;
    gui::theme::drawFlare(again, {0, 0, 1280, 768});
    gui::theme::drawKnobWash(again, {0, 648, 1280, 120});
    CHECK(again.commands()[0].image == c[0].image);
    CHECK(again.commands()[1].image == c[1].image);
    // The wash is a ramp quantised to RGB565 levels (the unit's panel): every channel is a 5-6-5 code's expansion.
    const auto& wash = *c[1].image;
    for (int y = 30; y < 40; ++y)
        for (int x = 0; x < 16; ++x)
        {
            const auto px = wash.pixels[y * wash.stride + x];
            const unsigned r = (px >> 16) & 255u, g = (px >> 8) & 255u, b = px & 255u;
            CHECK(((r >> 3) << 3 | (r >> 5)) == r);
            CHECK(((g >> 2) << 2 | (g >> 6)) == g);
            CHECK(((b >> 3) << 3 | (b >> 5)) == b);
        }
}

TEST_CASE("theme.skins: the Classic header's note on a staff and gear stay in their keys", "[ui][theme]")
{
    for (const auto kind : {gui::glyph::Kind::Score, gui::glyph::Kind::Gear})
    {
        gui::DrawList dl;
        gui::glyph::draw(dl, kind, 100, 50, 34, 0xFFE0D0EEu);
        REQUIRE(dl.commands().size() > 8);
        for (const auto& c : dl.commands())
        {
            // The staff runs 4 lpx past the 34 lpx grid on either side; everything else stays inside it.
            CHECK(c.rect.x >= 100 - 4.5f);
            CHECK(c.rect.right() <= 134 + 4.5f);
            CHECK(c.rect.y >= 50);
            CHECK(c.rect.bottom() <= 84);
        }
    }
}
