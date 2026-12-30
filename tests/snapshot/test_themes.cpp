// The THEME skins on whole frames (gui/theme/Skin.h, resources/design/app-tokens.json): UTILITY › DISPLAY › THEME
// offers them (DRIFTOS, SP-16 CLASSIC) and the frame follows at once; HOME or the pads, a TRACK MENU and a popup are
// drawn with the skin's tokens, its geometry and its artwork. The checks read the frame's commands (which colour,
// where, which image) and, for the artwork, the rendered pixels at the unit's 800 × 480.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/render/GlesRenderer.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/widgets/EnvelopeEditor.h"
#include "gui/widgets/Meter.h"
#include "unit/gui/FakeGles.h"
#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;
using gui::DrawCmd;
using gui::theme::Skin;
namespace L = gui::layout;

void send(snapshot::ShellFixture& fx, Kind kind, hal::Control c, int value = 0)
{
    hal::ControlEvent e;
    e.kind = kind;
    e.control = c;
    e.value = static_cast<std::int16_t>(value);
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}
void push(snapshot::ShellFixture& fx)
{
    send(fx, Kind::Press, hal::Control::SelectorPush);
    send(fx, Kind::Release, hal::Control::SelectorPush);
}

bool same(const gui::RectF& a, const gui::RectF& b)
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}
bool hasFill(const gui::DrawList& dl, gui::RectF r, std::uint32_t argb)
{
    const auto c = dl.commands();
    return std::any_of(c.begin(), c.end(), [&](const DrawCmd& d)
                       { return d.op == DrawCmd::Op::Fill && d.argb == argb && same(d.rect, r); });
}
bool hasFillColour(const gui::DrawList& dl, std::uint32_t argb)
{
    const auto c = dl.commands();
    return std::any_of(c.begin(), c.end(),
                       [&](const DrawCmd& d) { return d.op == DrawCmd::Op::Fill && d.argb == argb; });
}
// The image drawn into `r` (null when none is).
const gui::Image* imageAt(const gui::DrawList& dl, gui::RectF r)
{
    for (const auto& d : dl.commands())
        if (d.op == DrawCmd::Op::Image && same(d.rect, r))
            return d.image;
    return nullptr;
}
int images(const gui::DrawList& dl)
{
    const auto c = dl.commands();
    return static_cast<int>(
        std::count_if(c.begin(), c.end(), [](const DrawCmd& d) { return d.op == DrawCmd::Op::Image; }));
}
const DrawCmd* textCmd(const gui::DrawList& dl, std::string_view text)
{
    for (const auto& d : dl.commands())
        if (d.op == DrawCmd::Op::Text && dl.textOf(d) == text)
            return &d;
    return nullptr;
}
bool hasRoundedFace(const gui::DrawList& dl, gui::RectF r, float radius)
{
    return std::any_of(dl.commands().begin(), dl.commands().end(), [&](const DrawCmd& c)
                       { return c.op == DrawCmd::Op::Fill && same(c.rect, r) && c.radius == radius; });
}
} // namespace

TEST_CASE("snapshot.theme: a fresh start is SP-16 CLASSIC; a saved THEME is kept", "[snapshot][theme]")
{
    {
        snapshot::ShellFixture fx(false); // nothing saved: the setting's default
        CHECK(fx.values.get("ui.theme", 0) == 3);
        CHECK(fx.shell->state().skin == Skin::Classic);
        const auto& dl = fx.settle();
        REQUIRE_FALSE(dl.commands().empty());
        CHECK(dl.commands()[0].argb == gui::tokens::classic.bg);
        CHECK(imageAt(dl, L::canvas) == nullptr);
    }
    for (const auto& [saved, skin] :
         {std::pair {0.0f, Skin::Dark}, std::pair {1.0f, Skin::Light}, std::pair {2.0f, Skin::DriftOS},
          std::pair {4.0f, Skin::Noir}})
    {
        snapshot::ShellFixture fx(false);
        fx.values.set("ui.theme", 0, saved);
        // A shell made over these values (the app's start): the saved choice, not the default.
        gui::ShellConfig cfg;
        cfg.screens = &fx.screens;
        cfg.bodies = &fx.bodies;
        cfg.popups = &fx.popups;
        cfg.values = &fx.values;
        cfg.measure = &snapshot::measure;
        gui::Shell shell(std::move(cfg));
        CHECK(shell.state().skin == skin);
    }
    // UTILITY › DISPLAY › THEME shows the default.
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx(false);
    REQUIRE(fx.shell->open("utility.display"));
    CHECK(textCmd(fx.settle(), "SP-16 CLASSIC") != nullptr);
}

TEST_CASE("snapshot.theme: NOIR follows the selector and reverses only the selected pad", "[snapshot][theme]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx(false);
    REQUIRE(fx.shell->open("utility.display"));
    fx.settle();
    push(fx);
    send(fx, Kind::Turn, hal::Control::Selector, 1); // SP-16 CLASSIC to NOIR
    REQUIRE(fx.shell->state().skin == Skin::Noir);
    push(fx);
    CHECK(fx.values.get("ui.theme", 0) == 4);
    CHECK(textCmd(fx.settle(), "NOIR") != nullptr);

    fx.shell->back();
    REQUIRE(fx.shell->current().id == "home");
    const auto& p = gui::tokens::noir;
    fx.shell->selectTrack(1);
    const auto& dl = fx.settle();
    CHECK(images(dl) == 0);
    CHECK(hasFill(dl, L::statusRow, p.text1));
    const auto pad = L::trackTile(1);
    CHECK(std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& cmd) {
        return cmd.op == DrawCmd::Op::Text && dl.textOf(cmd) == "01" && cmd.style == gui::TextStyleId::NoirDisplay &&
               cmd.argb == p.bg && cmd.rect.x > pad.x && cmd.rect.x < pad.right() && cmd.rect.y > pad.y;
    }));
    CHECK(textCmd(dl, "SMPL") == nullptr);
    CHECK(textCmd(dl, "M.TMP") != nullptr);
    CHECK(hasFill(dl, L::trackTile(1), p.text1));
    CHECK(hasFill(dl, L::trackTile(2), p.surface2));
    CHECK(hasFill(dl, L::trackTile(16), p.bg));
    const auto* kick = textCmd(dl, "Kick_01");
    REQUIRE(kick);
    CHECK(kick->style == gui::TextStyleId::NoirTitle);
    CHECK(kick->argb == p.bg);
    const auto* tempo = textCmd(dl, "BPM");
    REQUIRE(tempo);
    CHECK(tempo->style == gui::TextStyleId::NoirLabel);
    CHECK(textCmd(dl, "16") != nullptr);
    for (int t = 1; t <= base::kTracks; ++t)
        CHECK_FALSE(hasFillColour(dl, gui::theme::trackColour(t)));

    fx.shell->selectTrack(16);
    const auto& next = fx.settle();
    CHECK(hasFill(next, L::trackTile(16), p.text1));
    CHECK(hasFill(next, L::trackTile(1), p.surface2));
    kick = textCmd(next, "Kick_01");
    REQUIRE(kick);
    CHECK(kick->argb == p.text1);

    fx.values.set("track.colour", fx.shell->state().trackScope(16), 2);
    REQUIRE(fx.shell->open("trackSetting"));
    const auto& settings = fx.settle();
    CHECK(hasFillColour(settings, gui::theme::trackColour(3)));
    CHECK_FALSE(hasFillColour(settings, gui::theme::trackColour(1)));
}

TEST_CASE("snapshot.theme: NOIR's ten strokes follow the track level on light and dark pads", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = Skin::Noir;
    const auto pad = L::trackTile(1);
    const auto& p = gui::tokens::noir;
    for (const int selected : {1, 2})
    {
        fx.shell->selectTrack(selected);
        for (const float db : {-120.f, -25.f, 0.f})
        {
            CAPTURE(selected, db);
            state.tracks[0].levelDb = db;
            int bars = 0, lit = 0, peaks = 0;
            for (const auto& c : fx.settle().commands())
            {
                if (c.op != DrawCmd::Op::Fill || c.rect.h != 24 || c.rect.y != pad.y + 24 ||
                    c.rect.x < pad.right() - 92 || c.rect.right() > pad.right())
                    continue;
                ++bars;
                lit += c.argb != (selected == 1 ? p.text3 : p.border);
                peaks += c.argb == p.meterHigh;
            }
            CHECK(bars == 10);
            CHECK(lit == (db < -48 ? 0 : db < 0 ? 5 : 10));
            CHECK(peaks == (db == 0 ? 1 : 0));
        }
    }
}

TEST_CASE("snapshot.theme: THEME offers DRIFTOS, and the frame follows at once", "[snapshot][theme]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx; // a saved DARK
    REQUIRE(fx.shell->open("utility.display"));
    fx.settle();
    snapshot::TableSource values;
    const auto labels = gui::screens::utility::rowLabels("utility.display", values, nullptr);
    REQUIRE_FALSE(labels.empty());
    REQUIRE(labels.front() == "THEME"); // the first row: the list's focus on entry
    REQUIRE(fx.shell->state().skin == Skin::Dark);
    CHECK(images(fx.dl) == 0);

    push(fx);                                        // edit THEME
    send(fx, Kind::Turn, hal::Control::Selector, 2); // DARK → LIGHT → DRIFTOS, live
    CHECK(fx.shell->state().skin == Skin::DriftOS);
    push(fx); // commit
    CHECK(fx.values.get("ui.theme", 0) == 2);
    REQUIRE(fx.shell->state().skin == Skin::DriftOS);
    const auto& dl = fx.settle();
    REQUIRE(textCmd(dl, "DRIFTOS") != nullptr); // the row shows the choice
    const auto cmds = dl.commands();
    REQUIRE(cmds.size() > 2);
    CHECK(cmds[0].op == DrawCmd::Op::Fill);
    CHECK(cmds[0].argb == gui::tokens::driftos.bg);
    // The backdrop straight after the background: the whole canvas, one 800 × 480 picture.
    REQUIRE(cmds[1].op == DrawCmd::Op::Image);
    CHECK(same(cmds[1].rect, L::canvas));
    REQUIRE(cmds[1].image != nullptr);
    CHECK(cmds[1].image->width == 800);
    CHECK(cmds[1].image->height == 480);
    CHECK(hasRoundedFace(dl, {16, 58, 126, 78}, gui::tokens::radiusM));

    push(fx);
    send(fx, Kind::Turn, hal::Control::Selector, -2); // back to DARK
    push(fx);
    CHECK(fx.values.get("ui.theme", 0) == 0);
    CHECK(fx.shell->state().skin == Skin::Dark);
    CHECK(images(fx.settle()) == 0);
}

TEST_CASE("snapshot.theme: DRIFTOS draws HOME on its backdrop with its own inks and the shared pad grid",
          "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::DriftOS;
    fx.shell->selectTrack(1);
    const auto& dl = fx.settle();
    REQUIRE(fx.shell->current().id == "home");
    const auto& p = gui::tokens::driftos;
    const auto* flare = imageAt(dl, L::canvas);
    REQUIRE(flare != nullptr);

    // Only a loaded pad has a solid number plate. Empty pads let the backdrop through.
    const auto pad = L::trackTile(1);
    const auto empty = L::trackTile(16);
    CHECK(hasFill(dl, pad, p.surface2));
    CHECK(hasFill(dl, empty, gui::theme::withOpacity(p.surface1, 0.76f)));
    CHECK(hasFill(dl, {pad.x + 16, pad.y + 12, 32, 28}, gui::theme::trackColour(p, 1)));
    CHECK(gui::theme::trackColour(p, 1) == 0xFFFF8B7Fu);
    const gui::RectF outline{empty.x + 16, empty.y + 12, 32, 28};
    const auto cmds = dl.commands();
    CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const DrawCmd& d)
                      { return d.op == DrawCmd::Op::Stroke && same(d.rect, outline); }));
    CHECK_FALSE(hasRoundedFace(dl, outline, gui::tokens::radiusS));
    // The selected pad carries the selection print at native panel resolution.
    const auto* print = imageAt(dl, {pad.x + 3.2f, pad.y + 3.2f, pad.w - 6.4f, pad.h - 6.4f});
    REQUIRE(print != nullptr);
    CHECK(print->width == 166);
    CHECK(print->height == 66);
    // The knob strip's wash: one 800 × 75 image over the whole strip.
    const auto* wash = imageAt(dl, L::knobStrip);
    REQUIRE(wash != nullptr);
    CHECK(wash->width == 800);
    CHECK(wash->height == 75);
    // PROJECT keeps the full width of the common header key.
    CHECK(hasFill(dl, L::slotA, p.surface2));
    CHECK(hasRoundedFace(dl, L::slotA, gui::tokens::radiusM));
    CHECK(hasRoundedFace(dl, pad, gui::tokens::radiusM));
    CHECK(hasRoundedFace(dl, empty, gui::tokens::radiusM));

    // On the unit's 800 × 480 the gap between two pads shows the backdrop's own pixel, the wash its own.
    const auto image = snapshot::render(dl, 800, 480);
    const auto at = [&](const gui::Image& img, int x, int y)
    { return img.pixels[static_cast<std::size_t>(y) * img.stride + static_cast<std::size_t>(x)] & 0x00FFFFFFu; };
    const int gx = static_cast<int>(870 * 0.625f), gy = static_cast<int>(248 * 0.625f); // between pads 3 and 4
    CHECK(image.px[static_cast<std::size_t>(gy * 800 + gx)] == at(*flare, gx, gy));
    CHECK(at(*flare, gx, gy) != (p.bg & 0x00FFFFFFu));
    const int wy = 470, wx = 400; // in the strip, clear of its readouts' text
    CHECK(image.px[static_cast<std::size_t>(wy * 800 + wx)] == at(*wash, wx, wy - 405));
}

TEST_CASE("snapshot.theme: DRIFTOS keeps large track names on both pad grids", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::DriftOS;
    for (const std::string_view screen : {"home", "trackSetting"})
    {
        CAPTURE(screen);
        if (screen != "home")
            REQUIRE(fx.shell->open(screen));
        const auto& dl = fx.settle();
        for (const auto label : {"Kick_01", "MIDI CH.10"})
        {
            CAPTURE(label);
            const auto* name = textCmd(dl, label);
            REQUIRE(name != nullptr);
            CHECK(name->style == gui::TextStyleId::Value);
            CHECK(name->textClip.active());
        }
    }
}

TEST_CASE("snapshot.theme: DRIFTOS draws the TRACK MENU in the track's ink on the backdrop", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::DriftOS;
    REQUIRE(fx.shell->open("track.menu"));
    const auto& dl = fx.settle();
    REQUIRE(fx.shell->current().id == "track.menu");
    const auto& p = gui::tokens::driftos;
    CHECK(imageAt(dl, L::canvas) != nullptr);
    const gui::RectF frame {16, 152, 1248, 472};
    CHECK(hasFill(dl, frame, p.bg));
    const auto cmds = dl.commands();
    CHECK(std::any_of(cmds.begin(), cmds.end(),
                      [&](const DrawCmd& d)
                      {
                          return d.op == DrawCmd::Op::Stroke && same(d.rect, frame) &&
                                 d.argb == gui::theme::trackColour(p, 1) && d.radius == gui::tokens::radiusL;
                      }));
    CHECK(imageAt(dl, L::knobStrip) != nullptr);
    // The focused module card is printed with the selection ink: an image inside the frame other than the strip's.
    CHECK(std::any_of(cmds.begin(), cmds.end(),
                      [&](const DrawCmd& d)
                      {
                          return d.op == DrawCmd::Op::Image && d.rect.y >= frame.y &&
                                 d.rect.bottom() <= frame.bottom() && d.image != nullptr && d.image->stride == 800 &&
                                 d.image->height < 160;
                      }));
    CHECK(hasRoundedFace(dl, frame, gui::tokens::radiusL));
}

// What DRIFTOS's frames hand a GLES2 driver (the stub of unit/gui/FakeGles.h): its art (the flare, the knob wash, the
// selection prints) is persistent and goes up once; a later full redraw (a meter moving while playing redraws HOME
// whole) uploads none of it, only images that are not theme art, if any.
TEST_CASE("snapshot.theme: DRIFTOS's art goes to the GPU once, not on every redraw", "[snapshot][theme][gles-uploads]")
{
    const std::string screen = GENERATE("home", "track.menu");
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::DriftOS;
    fx.shell->selectTrack(1);
    if (screen != "home")
        REQUIRE(fx.shell->open(screen));
    const auto& dl = fx.settle();
    REQUIRE(fx.shell->current().id == screen);
    std::set<const std::uint32_t*> art;
    std::size_t artBytes = 0, otherBytes = 0;
    int otherImages = 0;
    for (const auto& c : dl.commands())
        if (c.op == DrawCmd::Op::Image && c.image != nullptr)
        {
            const std::size_t bytes = std::size_t {c.image->width} * c.image->height * 4;
            if (! c.image->persistent)
            {
                ++otherImages;
                otherBytes += bytes;
            }
            else if (art.insert(c.image->pixels).second)
                artBytes += bytes;
        }
    INFO(screen << ": " << art.size() << " art images, " << artBytes << " bytes; " << otherImages
                << " other image draws, " << otherBytes << " bytes");
    REQUIRE(art.size() >= 2); // the flare and the wash at least
    REQUIRE(art.size() <= 8); // every one keeps its texture
    CHECK(imageAt(dl, L::canvas)->persistent);
    CHECK(imageAt(dl, L::knobStrip)->persistent);

    fakegles::Surface surface({800, 480});
    std::string error;
    auto gles = gui::makeGlesRenderer(surface, rendertest::atlas(0.625f), error);
    INFO(error);
    REQUIRE(gles);
    gui::FrameTiming first, again;
    fakegles::record().reset();
    REQUIRE(gles->render(dl, first));
    CHECK(first.textureBytes >= artBytes);
    CHECK(first.textureBytes <= artBytes + otherBytes);
    gles->invalidate();
    fakegles::record().reset();
    REQUIRE(gles->render(dl, again));
    INFO("first frame " << first.textureBytes << " bytes, " << first.textureAllocs << " allocations; full redraw "
                        << again.textureBytes << " bytes, " << again.textureAllocs << " allocations");
    CHECK(again.textureBytes <= otherBytes);
    CHECK(again.textureAllocs <= otherImages);
    CHECK(fakegles::record().texturesMade == 0);
    if (otherImages == 0)
        CHECK(again.textureBytes == 0);
}

TEST_CASE("snapshot.theme: DRIFTOS draws a modal popup with its title band and rounded rim over its scrim",
          "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::DriftOS;
    REQUIRE(fx.shell->open("bpmQuantize"));
    const auto& dl = fx.settle();
    const auto& p = gui::tokens::driftos;
    CHECK(hasFill(dl, L::canvas, p.overlay));      // the scrim in the DRIFTOS overlay
    CHECK(hasFill(dl, L::modalPanel, p.surface1)); // the body
    CHECK(hasFill(dl, {L::modalPanel.x, L::modalPanel.y, L::modalPanel.w, L::modalTitleH}, p.surface3));
    const auto* title = textCmd(dl, "BPM/QUANTIZE");
    REQUIRE(title != nullptr);
    CHECK(title->style == gui::TextStyleId::Value); // the Modal's own title, left (no centred repaint)
    CHECK(title->align == gui::Align::Left);
    CHECK(title->argb == p.text1);
    const auto* tap = textCmd(dl, "TAP");
    REQUIRE(tap != nullptr);
    CHECK(tap->style == gui::TextStyleId::ValueL); // TAP's own large key
    CHECK(hasRoundedFace(dl, L::modalPanel, gui::tokens::radiusL));
}

TEST_CASE("snapshot.theme: LIGHT uses a white TAP key between flashes", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Light;
    REQUIRE(fx.shell->open("bpmQuantize"));
    const auto& p = gui::tokens::lightContrast;
    constexpr gui::RectF key{120, 164, 336, 160};
    CHECK(hasFill(fx.settle(), key, p.surface2));
    hal::ControlEvent tap;
    tap.kind = Kind::Press;
    tap.control = hal::Control::ExtTap;
    fx.shell->dispatch(tap, fx.now);
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now + 10);
    CHECK(hasFill(fx.dl, key, p.accent));
    CHECK(hasFill(fx.settle(), key, p.surface2));
    fx.shell->state().syncBadge = "MIDI";
    CHECK(hasFill(fx.settle(), key, p.surface1));
}

TEST_CASE("snapshot.theme: THEME offers SP-16 CLASSIC, and the frame follows at once", "[snapshot][theme]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx; // a saved DARK
    REQUIRE(fx.shell->open("utility.display"));
    fx.settle();
    push(fx);
    send(fx, Kind::Turn, hal::Control::Selector, 3); // DARK → LIGHT → DRIFTOS → SP-16 CLASSIC
    push(fx);
    CHECK(fx.values.get("ui.theme", 0) == 3);
    REQUIRE(fx.shell->state().skin == Skin::Classic);
    const auto& dl = fx.settle();
    const auto* themeName = textCmd(dl, "SP-16 CLASSIC");
    REQUIRE(themeName != nullptr);
    CHECK(themeName->align == gui::Align::Left);
    CHECK(themeName->style == gui::classicTextStyle(themeName->style));
    REQUIRE_FALSE(dl.commands().empty());
    CHECK(dl.commands()[0].argb == gui::tokens::classic.bg);
    CHECK(images(dl) == 0); // no artwork: the stock display's flat surfaces
    CHECK(hasFill(dl, L::statusRow, gui::tokens::classic.surface1));
}

TEST_CASE("snapshot.theme: HOME and TRACK SETTING use their pad bounds in each theme", "[snapshot][theme]")
{
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic})
    {
        CAPTURE(static_cast<int>(skin));
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        const auto checkPads = [&](bool classicHome)
        {
            const auto& dl = fx.settle();
            const auto& p = gui::theme::palette(skin);
            for (int track = 1; track <= base::kTracks; ++track)
            {
                CAPTURE(track);
                const auto& summary = fx.shell->state().tracks[static_cast<std::size_t>(track - 1)];
                const auto fill = p.driftos && ! summary.hasContent ? gui::theme::withOpacity(p.surface1, 0.76f)
                                                                  : p.surface2;
                CHECK(hasFill(dl, L::trackTile(track, classicHome), fill));
            }
        };
        checkPads(skin == Skin::Classic);
        REQUIRE(fx.shell->open("trackSetting"));
        checkPads(false);
    }
}

TEST_CASE("snapshot.theme: SP-16 CLASSIC draws TRACK SETTING with saturated track strips",
          "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    fx.shell->selectTrack(1);
    REQUIRE(fx.shell->open("trackSetting")); // TRACK SETTING's pads (HOME has a palette of its own)
    const auto& dl = fx.settle();
    const auto& p = gui::tokens::classic;
    CHECK(images(dl) == 0);
    // The header's PROJECT/BACK key and pad faces have radius 2.
    const auto cmds = dl.commands();
    const auto pad = L::trackTile(1);
    CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const DrawCmd& d)
                      { return d.op == DrawCmd::Op::Fill && same(d.rect, L::slotA) && d.radius == 2; }));
    CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const DrawCmd& d)
                      { return d.op == DrawCmd::Op::Fill && same(d.rect, pad) && d.radius == 2; }));
    // Track 1's number strip in the saturated red, the stock 18 × 17 chip; track 2's colour strip in its orange.
    CHECK(hasFill(dl, {pad.x + 8 * 1.6f, pad.y + 9 * 1.6f, 18 * 1.6f, 17 * 1.6f}, 0xFFF04942u));
    CHECK(hasFillColour(dl, 0xFFF26630u));
    // The two-pixel frame turns diagonally, with a dark gap before the filled corner.
    const auto img = snapshot::render(dl, 800, 480);
    const auto pixel = [&](int x, int y) { return img.px[static_cast<std::size_t>(y * img.w + x)]; };
    const auto ring = p.text1 & 0xffffffu;
    CHECK(pixel(22, 325) == ring);
    CHECK(pixel(187, 370) == ring);
    CHECK(pixel(170, 392) == ring);
    CHECK(pixel(177, 392) == (p.bg & 0xffffffu));
    CHECK(pixel(178, 392) == (p.bg & 0xffffffu));
    CHECK(pixel(186, 392) == ring);
}

TEST_CASE("snapshot.theme: Classic HOME joins the track tab to the knob strip's top edge", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    const auto& dl = fx.settle();
    constexpr gui::RectF tab{0, L::stripY - 5 * gui::touch::kToCanvas, L::tabTopW, L::tabH};
    constexpr gui::RectF originalBorder{0, L::stripY - 0.5f, L::canvasW, 1};
    CHECK(hasFill(dl, tab, gui::tokens::classic.surface2));
    CHECK(hasFill(dl, {0, tab.bottom() - 0.5f, L::canvasW, 1}, gui::tokens::classic.surface2));
    CHECK_FALSE(hasFill(dl, originalBorder, gui::tokens::classic.border));
    const auto* track = textCmd(dl, "TRACK 1");
    REQUIRE(track != nullptr);
    CHECK(track->rect.y == tab.y + tab.h / 2 + gui::capMidAboveCentre(gui::baseTextStyle(track->style)));

    fx.shell->state().skin = Skin::Dark;
    CHECK(hasFill(fx.settle(), originalBorder, gui::tokens::dark.border));
}

TEST_CASE("snapshot.theme: Classic HOME uses muted captions for the three playback switches", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    const auto& dl = fx.settle();
    constexpr auto p = gui::tokens::classic;
    constexpr std::pair<std::string_view, std::uint32_t> captions[] = {
        {"VOLUME", p.mod}, {"PAN", p.mod}, {"PITCH", p.mod},
        {"TIME STRETCH", p.text3}, {"LOOP", p.text3}, {"TRIGGER MODE", p.text3}};
    for (const auto& [label, ink] : captions)
    {
        CAPTURE(label);
        const auto* cmd = textCmd(dl, label);
        REQUIRE(cmd != nullptr);
        CHECK(cmd->argb == ink);
    }
}

TEST_CASE("snapshot.theme: Classic HOME caps both ends of both master meter lanes", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    const auto& dl = fx.settle();
    for (const auto x : {1214.0f, 1230.0f})
    {
        CHECK(hasFill(dl, {x, 221, 8, 1.6f}, gui::tokens::classic.playhead));
        CHECK(hasFill(dl, {x, L::contentBottom - 2 - 1.6f, 8, 1.6f}, gui::tokens::classic.playhead));
    }
}

TEST_CASE("snapshot.theme: Classic stretch labels keep side padding on HOME", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    fx.shell->state().tracks[0].stretchBadge = "RSMPL";
    const auto& dl = fx.settle();
    for (const std::string_view label : {"OFF", "M.TMP", "RSMPL"})
    {
        CAPTURE(label);
        const auto* text = textCmd(dl, label);
        REQUIRE(text != nullptr);
        // Each joined strip draws its face immediately before its centred text.
        REQUIRE(text != dl.commands().data());
        const auto& face = *(text - 1);
        REQUIRE(face.op == DrawCmd::Op::Fill);
        CHECK(text->tracking >= 0);
        CHECK(text->rect.x == face.rect.x + face.rect.w / 2);
        const auto width = snapshot::measure(text->style, label) + text->tracking * static_cast<float>(label.size() - 1);
        CHECK(width <= face.rect.w - 6 * 1.6f);
        REQUIRE(text - dl.commands().data() >= 3);
        const auto& typeFace = *(text - 3);
        REQUIRE(dl.textOf(*(text - 2)) == "SMPL");
        CHECK(face.argb == (label == "OFF" ? gui::tokens::classic.borderStrong : typeFace.argb));
    }
}

TEST_CASE("snapshot.theme: Classic HOME repeats the same pixel spacing on every pad", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    auto& tracks = fx.shell->state().tracks;
    tracks[1].stretchBadge = "RSMPL";
    tracks[15].typeBadge = "PLUG";
    const auto image = snapshot::render(fx.settle(), 800, 480);
    const auto pixel = [&](int x, int y) { return image.px[static_cast<std::size_t>(y * image.w + x)]; };
    // At panel resolution, each letter, digit and period must have a clear column between its ink and the next.
    const auto checkLetters = [&](int x, int y, int width, std::string_view label)
    {
        CAPTURE(label, x, y);
        const auto brightness = [](std::uint32_t rgb) { return ((rgb >> 16) & 255) + ((rgb >> 8) & 255) + (rgb & 255); };
        const auto background = brightness(pixel(x + 2, y + 2));
        bool previousInk = false;
        std::size_t groups = 0;
        for (int col = 1; col < width - 1; ++col)
        {
            bool ink = false;
            for (int row = 2; row < 15; ++row)
                ink |= 2 * brightness(pixel(x + col, y + row)) < background;
            if (ink && !previousInk)
                ++groups;
            previousInk = ink;
        }
        CHECK(groups == label.size());
    };
    const auto tap = [&](int x, int y)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(x);
        e.y = static_cast<std::int16_t>(y);
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.now);
    };
    const auto face = gui::tokens::classic.surface2 & 0xffffffu;
    const auto background = gui::tokens::classic.bg & 0xffffffu;
    for (int t = 1; t <= 16; ++t)
    {
        CAPTURE(t);
        const int col = (t - 1) % 4, row = 3 - (t - 1) / 4;
        const int x = 17 + 176 * col + col / 2, y = 95 + 76 * row + row / 2;
        const int halfX = col % 2, halfY = row % 2;
        const int right = x + 171, bottom = y + 71; // first whole pixel beyond the pad
        const int badgeX = x + halfX, badgeY = y + halfY;
        const auto& track = tracks[t - 1];
        const bool sample = track.typeBadge == "SMPL";
        checkLetters(badgeX + 8, badgeY + 9, 18, std::to_string(t));
        checkLetters(badgeX + 27, badgeY + 9, 44, track.typeBadge);
        if (sample)
            checkLetters(badgeX + 72, badgeY + 9, 44, track.stretchBadge);
        // Scan below the rounded corners and above the letters. Only the playback chip fills to the pad's right inset.
        for (int dx = 4; dx < 166; ++dx)
        {
            const bool badge = (dx >= 8 && dx < 26) || (dx >= 27 && dx < 71) ||
                               (sample && ((dx >= 72 && dx < 116) || (dx >= 117 && dx < 163 - halfX)));
            REQUIRE((pixel(badgeX + dx, badgeY + 10) != face) == badge);
        }
        CHECK(pixel(badgeX + 10, badgeY + 8) == face);
        CHECK(pixel(badgeX + 10, badgeY + 9) != face);
        CHECK(pixel(badgeX + 10, badgeY + 25) != face);
        CHECK(pixel(badgeX + 10, badgeY + 26) == face);
        if (t == 1) // The active meter keeps two clear rows above the selected pad's bottom outline.
        {
            const auto green = gui::Meter::trackLevelColour(gui::theme::palette(Skin::Classic), track.levelDb);
            CHECK(pixel(x + 10, bottom - 7) == (green & 0xffffffu));
            CHECK(pixel(x + 10, bottom - 6) == (green & 0xffffffu));
            CHECK(pixel(x + 10, bottom - 5) == face);
            CHECK(pixel(x + 10, bottom - 4) == face);
        }
        for (int gap = 0; gap < 6; ++gap)
        {
            if (col < 3 && gap < 5 + halfX)
                CHECK(pixel(right + gap, y + 30) == background);
            if (row < 3 && gap < 5 + halfY)
                CHECK(pixel(x + 80, bottom + gap) == background);
        }
        const int other = t == 1 ? 2 : 1;
        fx.shell->selectTrack(other);
        tap(right, y + 32);
        tap(x + 85, bottom);
        CHECK(fx.shell->state().selectedTrack == other);
        tap(right - 1, y + 32);
        CHECK(fx.shell->state().selectedTrack == t);
        fx.shell->selectTrack(other);
        tap(x + 85, y + halfY);
        CHECK(fx.shell->state().selectedTrack == t);
    }
}

TEST_CASE("snapshot.theme: Classic HOME aligns plug-in and sample names at the same size", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = Skin::Classic;
    state.tracks[1].typeBadge = "PLUG";
    state.tracks[1].pluginName = "Slink";
    fx.values.set("track.type", state.trackScope(2), 4);
    for (int selected : {1, 2})
    {
        CAPTURE(selected);
        fx.shell->selectTrack(selected);
        const auto& dl = fx.settle();
        const auto* sample = textCmd(dl, "Kick_01");
        const auto* plugin = textCmd(dl, "Slink");
        REQUIRE(sample != nullptr);
        REQUIRE(plugin != nullptr);
        CHECK(sample->style == gui::TextStyleId::ClassicValue);
        CHECK(plugin->style == sample->style);
        CHECK(plugin->rect.y == sample->rect.y);
    }
}

TEST_CASE("snapshot.theme: Classic HOME scrolls a full sample title beside its take badge", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    auto& sample = fx.shell->state().tracks[0];
    sample.name = "Kick éééééééééééééééééééééé tail";
    sample.muted = sample.unsavedTake = true;
    const double start = fx.now;
    const auto frame = [&](double elapsed) -> const gui::DrawList&
    {
        fx.dl.clear();
        fx.shell->frame(fx.dl, start + elapsed);
        return fx.dl;
    };
    const auto& dl = frame(0);
    const auto image = snapshot::render(dl, 800, 480);
    CHECK(image.px[(324 + 30) * image.w + 18 + 8] == (gui::tokens::classic.surface2 & 0xffffffu));
    const auto* take = textCmd(dl, "UNSAVED TAKE");
    REQUIRE(take != nullptr);
    REQUIRE(take != dl.commands().data());
    const auto& badge = *(take - 1);
    REQUIRE(badge.op == DrawCmd::Op::Fill);
    const auto* title = textCmd(dl, sample.name);
    REQUIRE(title != nullptr);
    REQUIRE(title->textClip.active());
    CHECK(title->style == gui::TextStyleId::ClassicValue);
    CHECK(title->textClip.right <= badge.rect.x - 8);
    const float head = title->textClip.left, right = title->textClip.right;
    CHECK(title->rect.x == head);
    CHECK(title->scrollPixels == 0);
    CHECK(dl.scrollingText());
    CHECK_FALSE(fx.shell->dirty(start + 1200));
    CHECK(fx.shell->dirty(start + 1234));

    title = textCmd(frame(1801), sample.name);
    REQUIRE(title != nullptr);
    CHECK(title->rect.x == head);
    CHECK(title->textClip.left == head);
    CHECK(title->textClip.right == right);
    CHECK(title->scrollPixels == 18);
    title = textCmd(frame(1810), sample.name);
    REQUIRE(title != nullptr);
    CHECK(title->rect.x == head);
    CHECK(title->scrollPixels == 18);

    const float overflow = snapshot::measure(title->style, sample.name) - (right - head);
    const float pixels = std::ceil(overflow * 0.625f);
    const double end = 1200 + static_cast<double>(pixels) * (1000.0 / 30);
    const auto* tail = textCmd(frame(end + 100), sample.name);
    REQUIRE(tail != nullptr);
    CHECK(tail->scrollPixels == static_cast<int>(pixels));
    const double reset = end + 1200;
    tail = textCmd(frame(reset - 1), sample.name);
    REQUIRE(tail != nullptr);
    CHECK(tail->scrollPixels == static_cast<int>(pixels));
    const auto* restarted = textCmd(frame(reset + 1), sample.name);
    REQUIRE(restarted != nullptr);
    CHECK(restarted->scrollPixels == 0);
    const auto* scrollingAgain = textCmd(frame(reset + 1800), sample.name);
    REQUIRE(scrollingAgain != nullptr);
    CHECK(scrollingAgain->scrollPixels > 0);

    fx.shell->state().reduceMotion = true;
    title = textCmd(frame(reset + 1850), sample.name);
    REQUIRE(title != nullptr);
    CHECK(title->rect.x == head);
    CHECK(title->scrollPixels == 0);
    CHECK(title->textClip.right == right);
    CHECK_FALSE(fx.dl.scrollingText());

    fx.shell->state().reduceMotion = false;
    REQUIRE(fx.shell->open("bpmQuantize"));
    CHECK_FALSE(frame(reset + 2200).scrollingText());
    hal::ControlEvent back;
    back.kind = Kind::Press;
    back.control = hal::Control::Back;
    fx.shell->dispatch(back, start + reset + 2200);
    CHECK(frame(reset + 2500).scrollingText());
    const auto* afterModal = textCmd(fx.dl, sample.name);
    REQUIRE(afterModal != nullptr);
    CHECK(afterModal->scrollPixels == 0);
}

TEST_CASE("snapshot.theme: a page opens and closes in its place in every theme, with no slide", "[snapshot][theme]")
{
    const auto skin = GENERATE(Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir);
    CAPTURE(static_cast<int>(skin));
    snapshot::ShellFixture fx;
    fx.shell->state().skin = skin;
    fx.settle();
    struct Placed
    {
        std::string text;
        float x, y;
        bool operator== (const Placed&) const = default;
    };
    const auto texts = [&fx]
    {
        std::vector<Placed> out;
        for (const auto& c : fx.dl.commands())
            if (c.op == DrawCmd::Op::Text)
                out.push_back({std::string(fx.dl.textOf(c)), c.rect.x, c.rect.y});
        return out;
    };
    const auto check = [&](std::string_view page)
    {
        CAPTURE(page);
        REQUIRE(fx.shell->current().id == page);
        std::vector<std::vector<Placed>> fading;
        const double entered = fx.now;
        for (const double ms : {0.0, 30.0, 60.0, 120.0}) // the fade takes motion.slow
        {
            fx.dl.clear();
            fx.shell->frame(fx.dl, entered + ms);
            fading.push_back(texts());
        }
        fx.settle();
        const auto settled = texts();
        for (const auto& frame : fading)
            for (const auto& t : frame)
            {
                CAPTURE(t.text, t.x, t.y);
                CHECK(std::find(settled.begin(), settled.end(), t) != settled.end());
            }
        CHECK(fading.back().size() == settled.size()); // the body was drawn, not only the bars around it
    };
    REQUIRE(fx.shell->open("track.menu")); // deeper, which came in from the right
    check("track.menu");
    REQUIRE(fx.shell->open("track.playback"));
    check("track.playback");
    hal::ControlEvent back; // and back up, which came in from the left
    back.kind = Kind::Press;
    back.control = hal::Control::Back;
    fx.shell->dispatch(back, fx.now);
    check("track.menu");
}

TEST_CASE("snapshot.theme: a take on its way has a chip in the status row and a badge on its tile", "[snapshot][theme]")
{
    const auto skin = GENERATE(Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir);
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = skin;
    state.wallClock.set("12:59 PM");
    state.cpuTemp.set("100C");
    state.tracks[3].name = "Loop_04";
    state.tracks[3].unsavedTake = true; // the last take there: the one on its way shows first
    const int elsewhere = state.scene % 16 + 1;
    char named[24];
    std::snprintf(named, sizeof(named), "ARMED S%02d T04", elsewhere);
    struct Look
    {
        gui::TakeInFlight take;
        std::string_view chip, badge;
    };
    for (const auto& look : {Look {{state.scene, 4, true}, "REC T04", "RECORDING"},
                             Look {{state.scene, 4, false}, "ARMED T04", "ARMED"},
                             Look {{elsewhere, 4, false}, named, "UNSAVED TAKE"}})
    {
        CAPTURE(static_cast<int>(skin), look.chip);
        state.take = look.take;
        const auto& dl = fx.settle();
        CHECK(textCmd(dl, look.badge) != nullptr);
        CHECK((textCmd(dl, "UNSAVED TAKE") != nullptr) == (look.badge == "UNSAVED TAKE"));
        const auto* text = textCmd(dl, look.chip);
        REQUIRE(text != nullptr);
        const auto& chip = *(text - 1);
        CHECK(chip.op == (look.take.recording ? DrawCmd::Op::Fill : DrawCmd::Op::Stroke));
        CHECK(chip.rect.w >= snapshot::measure(text->style, look.chip) + 16);
        CHECK(chip.rect.bottom() <= L::statusH);
        // Clear of its neighbours: IN on the right, the CPU temperature on the left.
        const auto *in = textCmd(dl, "IN"), *cpu = textCmd(dl, "100C");
        REQUIRE(in != nullptr);
        REQUIRE(cpu != nullptr);
        CHECK(chip.rect.right() + 8 <= in->rect.x - snapshot::measure(in->style, "IN"));
        CHECK(cpu->rect.x + snapshot::measure(cpu->style, "100C") + 8 <= chip.rect.x);
    }
    state.take = {};
    fx.settle();
    CHECK(textCmd(fx.dl, "ARMED T04") == nullptr);
}

TEST_CASE("snapshot.theme: the MUTE badge never covers the page's name, and its detail is there when it has room",
          "[snapshot][theme]")
{
    const auto skin = GENERATE(Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir);
    const bool take = GENERATE(false, true), readouts = GENERATE(false, true), ram = GENERATE(false, true);
    CAPTURE(static_cast<int>(skin), take, readouts, ram);
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = skin;
    if (ram)
        state.ram.set("100%");
    if (readouts) // all the others
    {
        state.wallClock.set("12:59 PM");
        state.cpuTemp.set("100C");
        state.syncBadge = "MIDI";
        fx.values.set("ui.showDsp", 0, 1);
    }
    if (take)
        state.take = {state.scene % 16 + 1, 16, false};
    state.padMuteView = gui::UiState::PadMuteView::Mute;
    for (int t = 1; t <= 10; ++t)
        fx.values.set("track.muteMode", state.trackScope(t), 1);
    REQUIRE(fx.shell->open("sampling.edit"));
    const auto& dl = fx.settle();
    const auto* name = textCmd(dl, "SAMPLING/EDIT"); // the row is drawn first
    const auto* mute = textCmd(dl, "MUTE");
    REQUIRE(name != nullptr);
    REQUIRE(name->rect.y < L::statusH);
    REQUIRE(mute != nullptr);
    const float width = snapshot::measure(name->style, "SAMPLING/EDIT") + 12 * name->tracking;
    CHECK(name->rect.x + width + 4 <= (mute - 1)->rect.x);
    CHECK((textCmd(dl, "SOUND 6 \xC2\xB7 STEPS 10") != nullptr) == ! (readouts && (take || ram)));
}

TEST_CASE("snapshot.theme: with everything on, the readouts and STRIP labels give way to the page's name on every page",
          "[snapshot][theme]")
{
    using View = gui::UiState::PadMuteView;
    const auto skin = GENERATE(Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir);
    const auto view = GENERATE(View::None, View::Mute, View::Armed); // MUTES ARMED is the widest badge
    const bool take = GENERATE(false, true);
    const gui::TouchStripView strip{{"DECK", "XFADER", "XY FX"}, GENERATE(0, 1, 2, 3)};
    snapshot::ShellFixture fx;
    fx.views[std::string(gui::kTouchStripView)] = &strip;
    auto& state = fx.shell->state();
    state.skin = skin;
    state.wallClock.set("12:59 PM"); // the first thing right of the name, as drawn
    state.cpuTemp.set("100C");
    state.ram.set("100%");
    state.syncBadge = "MIDI";
    fx.values.set("ui.showDsp", 0, 1);
    state.padMuteView = view;
    if (take)
        state.take = {state.scene % 16 + 1, 16, false};
    int pages = 0, without = 0;
    for (const auto& screen : fx.screens.all())
    {
        if (! screen.featureFlag.empty() || ! fx.shell->open(screen.id))
            continue;
        CAPTURE(static_cast<int>(skin), static_cast<int>(view), take, strip.count, screen.id);
        const auto& dl = fx.settle();
        float nameEnd = 0, left = L::canvasW;
        bool indicators = false;
        for (const auto& c : dl.commands())
        {
            if (c.op != DrawCmd::Op::Text || c.rect.y >= L::statusH)
                continue;
            const auto text = dl.textOf(c);
            const float w = snapshot::measure(c.style, text) + c.tracking * static_cast<float>(text.size());
            indicators |= text == "12:59 PM";
            if (! indicators)
                nameEnd = std::max(nameEnd, c.rect.x + w);
            else
                left = std::min(left, c.rect.x - (c.align == gui::Align::Right    ? w
                                                  : c.align == gui::Align::Centre ? w / 2 + 16 // the badge's edge
                                                                                  : 0.0f));
        }
        if (! indicators) // a page without the row
            continue;
        ++pages;
        CHECK(nameEnd + 4 <= left);
        const auto *ram = textCmd(dl, "RAM"), *cpu = textCmd(dl, "CPU"), *dsp = textCmd(dl, "DSP");
        without += ram == nullptr;
        CHECK((ram == nullptr || cpu != nullptr)); // RAM goes first, DSP last
        CHECK((cpu == nullptr || dsp != nullptr));
    }
    CHECK(pages > 80);
    if (view == View::None && ! take && strip.count == 0)
        CHECK(without == 0); // room for all three
}

TEST_CASE("snapshot.theme: Classic scroll uses even steps at the display rate", "[snapshot][theme]")
{
    const struct
    {
        double hz;
        unsigned framesPerStep, hold;
    } cases[] = {{50.0, 2, 30}, {59.94, 2, 36}, {60.0, 2, 36}, {75.0, 3, 30}, {120.0, 4, 36}, {144.0, 5, 35}};
    for (const auto& [hz, framesPerStep, hold] : cases)
    {
        CAPTURE(hz);
        const gui::TextScrollCadence cadence(hz);
        for (std::uint64_t step = 0; step < 128; ++step)
        {
            const auto first = cadence.atFrame(step * framesPerStep);
            const auto last = cadence.atFrame((step + 1) * framesPerStep - 1);
            CHECK(first.step == step);
            CHECK(last.step == step);
            CHECK(first.holdSteps == hold);
        }
    }
}

TEST_CASE("snapshot.theme: Classic name scroll survives a late frame and resumes from its modal hold",
          "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    auto& sample = fx.shell->state().tracks[0];
    sample.name = "Analog percussion overdub from the second rehearsal.wav";
    const gui::TextScrollCadence cadence(60.0);
    const double start = fx.now;
    const auto draw = [&](std::uint64_t opportunity, double time)
    {
        fx.dl.clear();
        fx.shell->frame(fx.dl, start + time, 0.625f, cadence.atFrame(opportunity));
        const auto* title = textCmd(fx.dl, sample.name);
        REQUIRE(title != nullptr);
        return title->scrollPixels;
    };
    CHECK(draw(0, 0) == 0);
    CHECK_FALSE(fx.shell->dirty(start + 5000, cadence.atFrame(73)));
    CHECK(fx.shell->dirty(start + 5000, cadence.atFrame(74)));
    CHECK(draw(74, 5000) == 1);
    CHECK_FALSE(fx.shell->dirty(start + 7000, cadence.atFrame(75)));
    CHECK(draw(76, 7050) == 2);

    REQUIRE(fx.shell->open("bpmQuantize"));
    CHECK(draw(78, 7200) == 2);
    CHECK_FALSE(fx.dl.scrollingText());
    CHECK(draw(408, 12700) == 2);
    fx.shell->back();
    CHECK(draw(432, 13100) == 2);
    CHECK(fx.dl.scrollingText());
    CHECK(draw(434, 13134) == 3);
}

TEST_CASE("snapshot.theme: Classic HOME balances track type labels and gives MIDI names room", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    fx.shell->state().tracks[15].typeBadge = "PLUG";
    const auto& dl = fx.settle();
    for (const auto label : {"SMPL", "MIDI", "THRU", "PLUG"})
    {
        CAPTURE(label);
        const auto* badge = textCmd(dl, label);
        REQUIRE(badge != nullptr);
        REQUIRE(badge != dl.commands().data());
        const auto& face = *(badge - 1);
        REQUIRE(face.op == DrawCmd::Op::Fill);
        CHECK(badge->style == gui::TextStyleId::ClassicValueS);
        CHECK(badge->rect.x == face.rect.x + face.rect.w / 2);
        CHECK(badge->tracking >= 0);
        CHECK(snapshot::measure(badge->style, label) + badge->tracking * 3 <= face.rect.w - 6 * 1.6f);
    }
    const auto* name = textCmd(dl, "MIDI CH.10");
    REQUIRE(name != nullptr);
    CHECK(name->style == gui::TextStyleId::ClassicTitle);
    CHECK(name->tracking == 0);

    const std::string longName(120, 'W');
    fx.shell->state().tracks[9].name = longName;
    const auto* renamed = textCmd(fx.settle(), longName);
    REQUIRE(renamed != nullptr);
    REQUIRE(renamed->textClip.active());
    CHECK(renamed->textClip.right - renamed->textClip.left <= L::trackTile(10, true).w - 24);
}

TEST_CASE("snapshot.theme: SP-16 CLASSIC draws the TRACK MENU and a popup with its square faces", "[snapshot][theme]")
{
    const auto& p = gui::tokens::classic;
    {
        snapshot::ShellFixture fx;
        fx.shell->state().skin = Skin::Classic;
        REQUIRE(fx.shell->open("track.menu"));
        const auto& dl = fx.settle();
        const gui::RectF frame {16, 152, 1248, 472};
        const auto cmds = dl.commands();
        CHECK(std::any_of(
            cmds.begin(), cmds.end(), [&](const DrawCmd& d)
            { return d.op == DrawCmd::Op::Fill && same(d.rect, frame) && d.argb == p.bg && d.radius == 2; }));
        CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const DrawCmd& d)
                          { return d.op == DrawCmd::Op::Stroke && same(d.rect, frame) && d.argb == 0xFFF04942u; }));
        CHECK(images(dl) == 0);
    }
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    REQUIRE(fx.shell->open("bpmQuantize"));
    const auto& dl = fx.settle();
    CHECK(hasFill(dl, L::canvas, p.overlay));
    CHECK(hasFill(dl, L::modalPanel, p.surface1)); // the panel: a key face, no drop shadow
    CHECK(hasFill(dl, {L::modalPanel.x, L::modalPanel.y, L::modalPanel.w, L::modalTitleH}, p.accentWeak)); // title band
    const auto* title = textCmd(dl, "BPM/QUANTIZE");
    REQUIRE(title != nullptr);
    CHECK(title->align == gui::Align::Left);
    const auto cmds = dl.commands();
    CHECK(std::none_of(
        cmds.begin(), cmds.end(), [&](const DrawCmd& d)
        { return d.op == DrawCmd::Op::Fill && d.argb == gui::theme::withOpacity(gui::tokens::elevation2Shadow, 1); }));
}

TEST_CASE("snapshot.theme: rounded HOME pads share number plates and visible edges", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    const auto skin = GENERATE(Skin::Light, Skin::Dark, Skin::DriftOS);
    fx.shell->state().skin = skin;
    const auto& p = gui::theme::palette(skin);
    const auto& dl = fx.settle();
    for (int t = 1; t <= base::kTracks; ++t)
    {
        CAPTURE(t);
        const auto r = L::trackTile(t);
        const gui::RectF edge{r.x + 0.8f, r.y + 0.8f, r.w - 1.6f, r.h - 1.6f};
        const bool loaded = fx.shell->state().tracks[t - 1].hasContent;
        if (loaded || skin != Skin::DriftOS)
            CHECK(hasFill(dl, r, p.surface2));
        CHECK(std::any_of(dl.commands().begin(), dl.commands().end(), [&](const DrawCmd& c)
        {
            return c.op == DrawCmd::Op::Stroke && c.argb == p.border && same(c.rect, edge) &&
                   c.radius == gui::tokens::radiusM - 0.8f;
        }));
        const auto number = std::find_if(dl.commands().begin(), dl.commands().end(), [&](const DrawCmd& c)
        {
            return c.op == DrawCmd::Op::Text && c.rect.x == r.x + 32 && c.rect.y > r.y + 12 && c.rect.y < r.y + 40 &&
                   dl.textOf(c) == std::to_string(t);
        });
        REQUIRE(number != dl.commands().end());
        CHECK(number->argb == (loaded ? gui::theme::trackLabelInk(p) : p.text1));
        const gui::RectF plate{r.x + 16, r.y + 12, 32, 28};
        const auto op = loaded ? DrawCmd::Op::Fill : DrawCmd::Op::Stroke;
        CHECK(std::any_of(dl.commands().begin(), dl.commands().end(), [&](const DrawCmd& c)
                          { return c.op == op && same(c.rect, plate); }));
    }
}

TEST_CASE("snapshot.theme: simultaneous attack and hold have separate touch areas", "[snapshot][theme]")
{
    using Editor = gui::EnvelopeEditor;
    gui::EnvelopeModel m;
    m.holdInf = false;
    m.holdS = m.attackS = 0.25f;
    const auto attack = Editor::handleRect(m, 0);
    const auto hold = Editor::handleRect(m, 1);
    CHECK(attack.bottom() + Editor::kHandleMargin <= hold.y - Editor::kHandleMargin);
    m.holdS = 0.75f;
    CHECK(attack.y == Editor::handleRect(m, 1).y);
}

TEST_CASE("snapshot.theme: SCROLL NAMES is one DISPLAY setting for every theme; OFF shortens long names",
          "[snapshot][theme]")
{
    const auto* s = gui::screens::utility::findSetting("ui.scrollNames");
    REQUIRE(s != nullptr);
    CHECK(s->column.label == "SCROLL NAMES");
    CHECK(s->defaultValue == 1.0f);
    for (const auto skin : {Skin::DriftOS, Skin::Dark, Skin::Light, Skin::Classic, Skin::Noir})
    {
        CAPTURE(static_cast<int>(skin));
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        auto& sample = fx.shell->state().tracks[0];
        sample.name = "Analog percussion overdub from the second rehearsal.wav";
        const double start = fx.now;
        const auto frame = [&](double elapsed) -> const gui::DrawList&
        {
            fx.dl.clear();
            fx.shell->frame(fx.dl, start + elapsed);
            return fx.dl;
        };
        const auto* title = textCmd(frame(0), sample.name);
        REQUIRE(title != nullptr); // whole, clipped to the tile
        CHECK(title->textClip.active());
        CHECK(title->marquee);
        CHECK(title->scrollPixels == 0); // the hold at the start
        title = textCmd(frame(1801), sample.name);
        REQUIRE(title != nullptr);
        CHECK(title->scrollPixels > 0);
        CHECK(fx.dl.scrollingText());

        fx.values.set("ui.scrollNames", 0, 0); // OFF: shortened in the middle, still
        const auto& off = frame(1900);
        CHECK(textCmd(off, sample.name) == nullptr);
        CHECK_FALSE(off.scrollingText());
        CHECK(std::any_of(off.commands().begin(), off.commands().end(), [&](const DrawCmd& c) {
            const auto t = off.textOf(c);
            return c.op == DrawCmd::Op::Text && t.starts_with("An") && t.ends_with(".wav") &&
                   t.find("\xE2\x80\xA6") != t.npos;
        }));
    }
}

// The GPU backend redraws a scrolling name over the stored screen. The selected tile's outline surrounds its name
// without covering it, so the renderer can keep using the stored screen while the name moves.
TEST_CASE("snapshot.theme: HOME scrolls only the selected track name over the stored screen",
          "[snapshot][theme]")
{
    const auto skin = GENERATE(Skin::DriftOS, Skin::Dark, Skin::Light, Skin::Classic, Skin::Noir);
    CAPTURE(static_cast<int>(skin));
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = skin;
    REQUIRE(state.selectedTrack == 1);
    const gui::TextScrollCadence cadence(60.0);
    const auto draw = [&](std::uint64_t opportunity)
    {
        fx.dl.clear();
        fx.shell->frame(fx.dl, fx.now + static_cast<double>(opportunity) * 1000.0 / 60.0, 0.625f,
                        cadence.atFrame(opportunity));
        return snapshot::namesOnTop(fx.dl);
    };
    auto& selected = state.tracks[0];
    selected.hasContent = true;
    selected.name = "Analog percussion overdub from the second rehearsal.wav";
    auto names = draw(0);
    const auto* name = textCmd(fx.dl, selected.name);
    REQUIRE(name != nullptr);
    CHECK(name->marquee);
    REQUIRE(names.names >= 1);
    CHECK(names.outlined == (skin != Skin::Classic)); // the outline this test is about (Classic draws a cursor)
    CHECK(names.onTop == names.names);

    // Even when every name overflows, only the selected name moves.
    constexpr std::string_view otherName =
        "Long sample name from a different recording session with a separate take number and microphone.wav";
    for (std::size_t i = 1; i < state.tracks.size(); ++i)
    {
        state.tracks[i].hasContent = true;
        state.tracks[i].name = otherName;
    }
    names = draw(200);
    CHECK(names.names == 1);
    CHECK(names.onTop == 1);
    name = textCmd(fx.dl, selected.name);
    REQUIRE(name != nullptr);
    CHECK(name->scrollPixels > 0);
    const auto* other = textCmd(fx.dl, otherName);
    REQUIRE(other != nullptr);
    CHECK(other->textClip.active());
    CHECK_FALSE(other->marquee);
    CHECK(other->scrollPixels == 0);

    fx.shell->selectTrack(2);
    draw(202);
    names = draw(302);
    CHECK(names.names == 1);
    CHECK(names.onTop == 1);
    other = textCmd(fx.dl, otherName);
    REQUIRE(other != nullptr);
    CHECK(other->marquee);
    CHECK(other->scrollPixels > 0);
    name = textCmd(fx.dl, selected.name);
    REQUIRE(name != nullptr);
    CHECK_FALSE(name->marquee);
    CHECK(name->scrollPixels == 0);

    state.tracks[2].name = "Hat";
    fx.shell->selectTrack(3);
    CHECK(draw(304).names == 0);
    CHECK_FALSE(fx.shell->textScrollPending());
}
