// SP-16 CLASSIC's bottom row (gui/widgets/KnobStrip.h, ParamColumn.h): every screen carries the one style that began on
// HOME. The tab sits on the strip's divider, clear of the captions, and the captions of discrete choices are muted.
#include "snapshot/Screens.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/widgets/ChannelStrip.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
using gui::DrawCmd;
using gui::theme::Skin;
namespace L = gui::layout;
constexpr auto classic = gui::tokens::classic;
constexpr float tabY = L::stripY - 5 * gui::touch::kToCanvas; // five panel pixels above the other themes' tab

bool hasFill(const gui::DrawList& dl, gui::RectF r, std::uint32_t argb)
{
    const auto c = dl.commands();
    return std::any_of(c.begin(), c.end(), [&](const DrawCmd& d) {
        return d.op == DrawCmd::Op::Fill && d.argb == argb && d.rect.x == r.x && d.rect.y == r.y && d.rect.w == r.w &&
               d.rect.h == r.h;
    });
}
// The caption's ink on the strip (0 when it isn't there); the body may show the same words.
std::uint32_t captionInk(const gui::DrawList& dl, std::string_view label)
{
    for (const auto& d : dl.commands())
        if (d.op == DrawCmd::Op::Text && d.rect.y > L::columnTop && dl.textOf(d) == label)
            return d.argb;
    return 0;
}
void touch(snapshot::ShellFixture& fx, float x, float y, int value)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
    e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
    e.value = static_cast<std::int16_t>(value);
    fx.shell->dispatch(e, fx.now);
}
} // namespace

TEST_CASE("snapshot.classic strip: every screen's tab joins the strip's divider, in CLASSIC alone",
          "[snapshot][theme][classic-strip]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    int shown = 0;
    for (const auto skin : {Skin::Classic, Skin::Dark})
        for (const auto& spec : screens.all())
        {
            CAPTURE(spec.id, static_cast<int>(skin));
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            snapshot::selectFixtureTrack(fx, spec.id);
            if (spec.id != "home" && ! fx.shell->open(spec.id))
                continue; // a screen that needs a context the fixture lacks
            const auto& dl = fx.settle();
            const bool isClassic = skin == Skin::Classic;
            const auto& p = isClassic ? classic : gui::tokens::dark;
            const auto& strip = fx.shell->strip().model();
            const bool caption = ! strip.tab.empty() && strip.stepHeld <= 0 &&
                                 std::none_of(strip.columns.begin(), strip.columns.end(),
                                              [](const auto& c) { return c.spec != nullptr; });
            const float y = isClassic && ! caption ? tabY : L::stripY;
            const bool tab = hasFill(dl, {0, y, L::tabTopW, L::tabH}, p.surface2);
            const bool divider = hasFill(dl, {0, (isClassic ? y + L::tabH : y) - 0.5f, L::canvasW, 1},
                                         isClassic ? p.surface2 : p.border);
            if (spec.id == "utility.touchCalibration")
            {
                CHECK(hasFill(dl, L::canvas, p.bg));
                CHECK_FALSE(tab);
                CHECK_FALSE(divider);
            }
            else
            {
                CHECK(tab);
                CHECK(divider);
            }
            ++shown;
        }
    CHECK(shown > 150); // both skins' screens
}

TEST_CASE("snapshot.classic strip: a parameter's caption is styled alike on every screen",
          "[snapshot][theme][classic-strip]")
{
    using Caption = std::pair<std::string_view, std::uint32_t>;
    const std::pair<std::string_view, std::vector<Caption>> pages[] = {
        {"home", {{"PITCH", classic.mod}, {"LOOP", classic.text3}, {"TRIGGER MODE", classic.text3}}},
        {"track.playback", {{"PITCH", classic.mod}, {"LOOP", classic.text3}, {"TRIGGER MODE", classic.text3}}},
        {"track.playback.setScale", {{"KEY SHIFT", classic.text2}, {"TIME STRETCH", classic.text3}}},
        {"track.ampEnvelope", {{"ATTACK", classic.mod}, {"TRIGGER MODE", classic.text3}, {"ENV DEST", classic.text3}}},
        {"track.lfo", {{"DEPTH", classic.mod}, {"SHAPE", classic.text3}}},
        {"trackSetting", {{"PAD COLOR", classic.text3}, {"MUTE MODE", classic.text3}}},
        {"mixer", {{"VOLUME", classic.mod}, {"HEADPHONES", classic.text2}, {"MASTER", classic.text2}}},
    };
    for (const auto& [id, captions] : pages)
    {
        CAPTURE(id);
        snapshot::ShellFixture fx;
        fx.shell->state().skin = Skin::Classic;
        if (id != "home")
            REQUIRE(fx.shell->open(id));
        const auto& dl = fx.settle();
        for (const auto& [label, ink] : captions)
        {
            CAPTURE(label);
            CHECK(captionInk(dl, label) == ink);
        }
    }

    // The other themes keep the lockable choices' captions in the lock colour and the plain ones in text-1.
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    const auto& dl = fx.settle();
    CHECK(captionInk(dl, "TRIGGER MODE") == gui::tokens::dark.mod);
    CHECK(captionInk(dl, "ENV DEST") == gui::tokens::dark.text1);
}

TEST_CASE("snapshot.classic strip: the lifted tab answers over its whole height", "[snapshot][theme][classic-strip]")
{
    for (const auto skin : {Skin::Classic, Skin::Dark})
        for (const float y : {tabY + 2, L::stripY + 2})
        {
            CAPTURE(static_cast<int>(skin), y);
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            REQUIRE(fx.shell->open("track.sequence"));
            fx.settle();
            touch(fx, 60, y, gui::touch::kDown);
            touch(fx, 60, y, gui::touch::kUp);
            CHECK(fx.shell->current().id ==
                  (skin == Skin::Classic || y > L::stripY ? "track.generate" : "track.sequence"));
        }
}

TEST_CASE("snapshot.classic strip: the MIXER's selection outline stays clear of the tab",
          "[snapshot][theme][classic-strip]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    REQUIRE(fx.shell->open("mixer"));
    const auto well = gui::ChannelStrip::classicWell(1, true);
    REQUIRE(well.x < L::tabTopW); // the first channel stands over the tab's end
    int outlines = 0;
    for (const auto& d : fx.settle().commands())
        if (d.op == DrawCmd::Op::Stroke && d.rect.x < well.x && d.rect.right() > well.right() && d.rect.h > 400)
        {
            ++outlines;
            CHECK(d.rect.bottom() + d.strokeWidth / 2 == Catch::Approx(tabY - gui::touch::kToCanvas));
        }
    CHECK(outlines == 1);
}
