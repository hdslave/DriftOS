// The THEME skins' building blocks (gui/theme/Skin.h, Theme.h, ThemeArt.h, Draw.h): the saved value →
// skin → palette mapping, the DRIFTOS track inks, the key edges, the artwork images and the Classic
// header's two glyphs.
#include "gui/render/DrawList.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/theme/ThemeArt.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Toggle.h"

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
    CHECK(skinFromPreference(4) == Skin::Noir);
    CHECK(skinFromPreference(5) == Skin::CloudPop);
    CHECK(skinFromPreference(9) == Skin::Dark);
    CHECK(skinFromPreference(-1) == Skin::Dark);
    CHECK(&palette(Skin::Dark) == &tk::dark);
    CHECK(&palette(Skin::Light) == &tk::lightContrast);
    CHECK(&palette(Skin::DriftOS) == &tk::driftos);
    CHECK(&palette(Skin::Classic) == &tk::classic);
    CHECK(&palette(Skin::Noir) == &tk::noir);
    CHECK(&palette(Skin::CloudPop) == &tk::cloudPop);
    CHECK(tk::cloudPop.outlined);
    CHECK(tk::cloudPop.cloudPop);
    CHECK(&palette(true) == &tk::dark);
    CHECK(&palette(false) == &tk::lightContrast);
    CHECK_FALSE(tk::dark.classic);
    CHECK_FALSE(tk::dark.driftos);
    CHECK_FALSE(tk::lightContrast.classic);
    CHECK_FALSE(tk::lightContrast.driftos);
    for (const auto skin : {Skin::Light, Skin::Dark, Skin::DriftOS, Skin::Noir, Skin::CloudPop})
        for (const std::string_view screen : {"home", "mixer", "mixer.output"})
            CHECK(&gui::theme::screenPalette(skin, screen) == &palette(skin));
    CHECK_FALSE(tk::dark.customTrackColours);
    CHECK_FALSE(tk::lightContrast.customTrackColours);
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
    CHECK(tk::classic.classic);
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
        CHECK(trackColour(tk::dark, t, true) == trackColour(t, true));
        CHECK(trackColour(tk::lightContrast, t) == trackColour(t));
        CHECK(trackColour(tk::lightContrast, t, true) == trackColour(t, true));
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
    CHECK(trackColour(tk::classic, 1) == 0xFFF04942u);
    CHECK(trackColour(tk::classic, 16) == 0xFFF43E70u);
    CHECK(trackIndicator(tk::classic, 1) == trackColour(1));
}

TEST_CASE("theme.skins: NOIR uses silver and graphite at every track index and preserves fades", "[ui][theme]")
{
    const auto& p = tk::noir;
    CHECK(p.noir);
    CHECK(p.customTrackColours);
    CHECK_FALSE(p.classic);
    CHECK_FALSE(p.outlined);
    const auto faded = gui::theme::faded(p, 0.5f);
    for (int t = 1; t <= base::kTracks; ++t)
        for (const bool dim : {false, true})
        {
            const auto ink = dim ? p.border : p.text2;
            CHECK(gui::theme::trackColour(p, t, dim) == ink);
            CHECK(gui::theme::trackIndicator(p, t, dim) == ink);
            CHECK(gui::theme::trackIndicator(faded, t, dim) == gui::theme::withOpacity(ink, 0.5f));
            CHECK(gui::theme::trackLabelInk(p, dim) == (dim ? p.text1 : p.onAccent));
        }
}

TEST_CASE("theme.skins: colour skins draw PAD COLOR n in colour n's hue, as the pads' LEDs show it", "[ui][theme]")
{
    // PAD COLOR's names (RED, VERMILION, ORANGE … ROSE) and the LEDs keep one order; a skin changes only the shade.
    // Colour n's hue is the tokens' (tokens.json color.track.n.hue). The token colours' own hexes sit within 3° of it,
    // DRIFTOS's inks within 1°, SP-16 CLASSIC's strips within 1° (its markers are the token colours, so 3°).
    using gui::theme::trackColour;
    struct Skinned
    {
        const tk::Palette* palette;
        double tolerance;
    };
    const Skinned skins[] = {{&tk::dark, 3.0},
                             {&tk::lightContrast, 3.0},
                             {&tk::cloudPop, 3.0},
                             {&tk::driftos, 1.0},
                             {&tk::classic, 3.0},
                             {&gui::theme::classicMixer, 3.0}};
    for (const auto& s : skins)
        for (int t = 1; t <= 16; ++t)
        {
            CAPTURE(t, s.palette->driftos, s.palette->classic);
            const double hue = tk::track[t - 1].hue;
            CHECK(hueGap(okHue(trackColour(*s.palette, t)), hue) <= s.tolerance);
            CHECK(hueGap(okHue(gui::theme::trackIndicator(*s.palette, t)), hue) <= s.tolerance);
        }
}

TEST_CASE("theme.skins: DARK and NOIR have flat keys, small legends and no readout well", "[ui][theme]")
{
    using Style = gui::TextStyleId;
    const auto skin = GENERATE(Skin::Dark, Skin::Light, Skin::Classic, Skin::DriftOS, Skin::Noir, Skin::CloudPop);
    const bool flat = skin == Skin::Dark || skin == Skin::Noir;
    const auto& p = gui::theme::palette(skin);
    gui::FocusState focus;
    const gui::TextMeasure measure = [](Style, std::string_view) { return 60.0f; };
    const gui::UiContext ctx {p, measure, 0, focus};
    const auto expected = flat ? Style::Label : skin == Skin::DriftOS ? Style::ValueS : Style::BodyStrong;
    CHECK(gui::controlLabelStyle(ctx, "BROWSE", 120) == expected);
    CHECK(gui::controlLabelStyle(ctx, "BROWSE", 72) == Style::Caption);

    gui::DrawList dl;
    constexpr gui::RectF key {20, 20, 120, 48};
    gui::draw::readoutWell(dl, p, key);
    CHECK(dl.commands().empty() == flat);
    if (! flat)
    {
        // Light skins and SP-16 CLASSIC set the readout in a plain box. Only DRIFTOS draws a lip below it.
        const bool lip = skin == Skin::DriftOS;
        REQUIRE(dl.commands().size() == (lip ? 2u : 1u));
        const auto& box = dl.commands().back();
        CHECK(box.rect.y == key.y);
        CHECK(box.rect.bottom() == key.bottom());
        CHECK(box.argb == (lip ? p.surface1 : p.bg));
        if (lip)
            CHECK(dl.commands().front().rect.y == key.bottom());
    }
    dl.clear();
    gui::draw::controlFace(dl, p, key, p.surface2, tk::radiusM);
    if (p.noir)
    {
        REQUIRE(dl.commands().size() == 1);
        CHECK(dl.commands()[0].op == gui::DrawCmd::Op::Fill);
        CHECK(dl.commands()[0].radius == 0);
    }
    else if (flat)
    {
        REQUIRE(dl.commands().size() == 2);
        CHECK(dl.commands()[0].op == gui::DrawCmd::Op::Fill);
        CHECK(dl.commands()[1].op == gui::DrawCmd::Op::Stroke);
        CHECK(dl.commands()[1].argb == p.border);
        CHECK(dl.commands()[0].radius == tk::radiusM);
    }
    else if (skin != Skin::Classic)
        CHECK(dl.commands().size() > 2);

    dl.clear();
    gui::Toggle::draw(dl, ctx, key, {}, gui::Toggle::Lamp::FullWidth);
    for (const auto& cmd : dl.commands())
        CHECK(cmd.op != gui::DrawCmd::Op::Text);
}

TEST_CASE("theme.skins: rounded key edges follow the face and fade with it", "[ui][theme][render]")
{
    gui::DrawList dl;
    const auto skin = GENERATE(Skin::DriftOS, Skin::Dark, Skin::Light, Skin::CloudPop);
    const auto p = gui::theme::faded(gui::theme::palette(skin), 0.5f);
    constexpr gui::RectF key{20, 20, 100, 40};
    const bool selected = GENERATE(false, true);
    gui::draw::controlFace(dl, p, key, p.surface2, tk::radiusM, selected);
    gui::draw::focusRing(dl, p, key, tk::radiusM);
    const auto c = dl.commands();
    REQUIRE_FALSE(c.empty());
    CHECK(c.front().radius == tk::radiusM);
    CHECK(c.back().argb == p.accent);
    CHECK(c.back().radius + c.back().strokeWidth / 2 == c.front().radius);
    for (const auto& cmd : c)
    {
        CHECK((cmd.argb >> 24) <= 128);
        CHECK(cmd.rect.x - cmd.strokeWidth / 2 >= key.x);
        CHECK(cmd.rect.y - cmd.strokeWidth / 2 >= key.y);
        CHECK(cmd.rect.right() + cmd.strokeWidth / 2 <= key.right());
        CHECK(cmd.rect.bottom() + cmd.strokeWidth / 2 <= key.bottom());
    }
}

TEST_CASE("theme.skins: CLOUD POP reuses one reflection and leaves meters and dark keys clear", "[ui][theme]")
{
    gui::DrawList dl;
    const auto p = gui::theme::faded(tk::cloudPop, 0.5f);
    CHECK(gui::textFace(p) == gui::TextFace::CloudPop);
    constexpr gui::RectF pad {20, 20, 268, 110};
    constexpr gui::RectF key {20, 20, 90, 72};
    gui::draw::controlFace(dl, p, pad, p.surface1, tk::radiusL);
    gui::draw::controlFace(dl, p, key, p.accentWeak, tk::radiusM);
    const gui::Image* gloss = nullptr;
    int count = 0;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Image)
        {
            REQUIRE(c.image != nullptr);
            if (gloss == nullptr)
                gloss = c.image;
            CHECK(c.image == gloss);
            CHECK(c.image->persistent);
            CHECK(c.argb == p.onAccent);
            ++count;
        }
    CHECK(count == 2);
    dl.clear();
    gui::draw::controlFace(dl, p, key, p.accent, tk::radiusM);
    gui::draw::controlFace(dl, p, key, p.surface3, tk::radiusM);
    gui::draw::controlFace(dl, p, {20, 20, 8, 72}, p.surface2, tk::radiusS);
    gui::draw::plotPanel(dl, p, pad, tk::radiusM);
    for (const auto& c : dl.commands())
        CHECK(c.op != gui::DrawCmd::Op::Image);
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
    CHECK(c[2].image->width == 166); // 272 × 102 lpx at 0.625 less the inset on each side
    CHECK(c[2].image->height == 60);
    CHECK(c[2].image->stride == 800); // a crop of the 800-wide print
    CHECK(c[3].image == c[2].image);
    CHECK(c[2].argb == 0x80FFFFFFu); // only the ink's alpha: the print fades with the screen
    CHECK(c[4].image->width == 776);
    CHECK(c[4].image->height == 24);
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
