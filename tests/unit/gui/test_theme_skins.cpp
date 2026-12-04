// The THEME skins' building blocks (gui/theme/Skin.h, Theme.h, ThemeArt.h, DrawList square corners): the saved value →
// skin → palette mapping, the HDSLAVE track inks, the square-cornered DrawList, the artwork images and the Classic
// header's two glyphs.
#include "gui/render/DrawList.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/theme/ThemeArt.h"

#include <catch_amalgamated.hpp>

using gui::theme::Skin;
namespace tk = gui::tokens;

TEST_CASE("theme.skins: a saved THEME value names its skin and palette; an unknown one is DARK", "[ui][theme]")
{
    using gui::theme::palette;
    using gui::theme::skinFromPreference;
    CHECK(skinFromPreference(0) == Skin::Dark);
    CHECK(skinFromPreference(1) == Skin::Light);
    CHECK(skinFromPreference(2) == Skin::Hdslave);
    CHECK(skinFromPreference(1.6f) == Skin::Hdslave); // the nearest option
    CHECK(skinFromPreference(3) == Skin::Classic);
    CHECK(skinFromPreference(9) == Skin::Dark);
    CHECK(skinFromPreference(-1) == Skin::Dark);
    CHECK(&palette(Skin::Dark) == &tk::dark);
    CHECK(&palette(Skin::Light) == &tk::light);
    CHECK(&palette(Skin::Hdslave) == &tk::hdslave);
    CHECK(&palette(Skin::Classic) == &tk::classic);
    CHECK(&palette(true) == &tk::dark); // the spec's dark / light choice is unchanged
    // The palettes' geometry: the spec's are the token look, HDSLAVE is its inks on the Classic geometry.
    CHECK_FALSE(tk::dark.classic);
    CHECK_FALSE(tk::dark.hdslave);
    CHECK_FALSE(tk::light.classic);
    CHECK(tk::hdslave.classic);
    CHECK(tk::hdslave.hdslave);
    CHECK(tk::classic.classic); // SP-16 CLASSIC: the geometry without HDSLAVE's inks
    CHECK_FALSE(tk::classic.hdslave);
    CHECK(tk::classic.bg == 0xFF080B0Du);
    CHECK(tk::hdslave.bg == 0xFF020004u); // app-tokens.json color.hdslave
    CHECK(tk::hdslave.accent == 0xFFD398FFu);
}

TEST_CASE("theme.skins: HDSLAVE and SP-16 CLASSIC have their own track inks; the spec's keep the tokens", "[ui][theme]")
{
    using gui::theme::trackColour;
    using gui::theme::trackIndicator;
    for (int t = 1; t <= 16; ++t)
    {
        CHECK(trackColour(tk::dark, t) == trackColour(t));
        CHECK(trackColour(tk::light, t, true) == trackColour(t, true));
        CHECK(trackIndicator(tk::dark, t) == trackColour(t));
        CHECK(trackIndicator(tk::hdslave, t) == trackColour(tk::hdslave, t));
        CHECK(trackColour(tk::hdslave, t) != trackColour(t));
    }
    CHECK(trackColour(tk::hdslave, 1) == 0xFFD398FFu);
    CHECK(trackColour(tk::hdslave, 2) == 0xFFCEF855u);
    CHECK(trackColour(tk::hdslave, 16) == 0xFFC1BBD4u);
    CHECK(trackColour(tk::hdslave, 1, true) == 0xFF694C7Fu);                    // dim: half brightness
    CHECK(trackColour(gui::theme::faded(tk::hdslave, 0.5f), 1) >> 24 == 0x80u); // fades with the screen
    // SP-16 CLASSIC: saturated strips for the same pads; its markers keep the token colours.
    CHECK(trackColour(tk::classic, 1) == 0xFFF04A3Au);
    CHECK(trackColour(tk::classic, 16) == 0xFFF33E75u);
    CHECK(trackIndicator(tk::classic, 1) == trackColour(1));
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

TEST_CASE("theme.skins: the HDSLAVE artwork is made once at panel resolution and reused", "[ui][theme]")
{
    gui::DrawList dl;
    gui::theme::drawFlare(dl, {0, 0, 1280, 768});
    CHECK(dl.commands().size() == 1);
    gui::theme::drawKnobWash(dl, {0, 624, 1280, 144});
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
    CHECK(c[1].image->height == 90);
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
    gui::theme::drawKnobWash(again, {0, 624, 1280, 144});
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

// A selected item wider than one swoosh of the print (a list's row) carries one swoosh from edge to edge, not a crop
// that shows the curves again every 185 pixels. Each of its seven lines climbs over the item's middle at most once and
// comes back at most once, so that row of pixels meets at most fourteen strokes; the crop met about four times as many.
TEST_CASE("theme.skins: a wide selected item carries one broad swoosh", "[ui][theme]")
{
    gui::DrawList dl;
    gui::theme::drawSelectionInk(dl, {16, 300, 1240, 44}, 0xFF020004u); // a list's row: 775 × 28 px
    gui::theme::drawSelectionInk(dl, {16, 400, 1240, 44}, 0xFF020004u); // another row of that size
    gui::theme::drawSelectionInk(dl, {320, 500, 640, 44}, 0xFF020004u); // a popup's row: 400 × 28 px
    gui::theme::drawSelectionInk(dl, {29, 173, 272, 102}, 0xFF020004u); // a pad: up to one swoosh wide
    const auto c = dl.commands();
    REQUIRE(c.size() == 4);
    CHECK(c[0].image->width == 775);
    CHECK(c[0].image->stride == 775); // pixels of its own, drawn for its width
    CHECK(c[1].image == c[0].image);
    CHECK(c[2].image->width == 400);
    CHECK(c[2].image->stride == 400);
    CHECK(c[3].image->stride == 800); // a crop of the sheet, as before
    for (const auto* image : {c[0].image, c[2].image})
    {
        // The lines' ink is far bluer than the paper (0x6D and up against 0x43 and down).
        const auto* row = image->pixels + static_cast<std::ptrdiff_t>(image->height / 2) * image->stride;
        int strokes = 0;
        bool onStroke = false;
        for (int x = 0; x < image->width; ++x)
        {
            const bool ink = (row[x] & 255u) >= 0x58u;
            strokes += ink && ! onStroke ? 1 : 0;
            onStroke = ink;
        }
        CAPTURE(image->width, strokes);
        CHECK(strokes >= 2);
        CHECK(strokes <= 14);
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
