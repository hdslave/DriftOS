// The Classic geometry's left edge (ScreenSpec::classicLayout): the breadcrumb and the header's first key start where
// the screen's body does: 29 lpx in on HOME, TRACK SETTING and the wide MIXER (the stock display's places), at the
// 16 lpx margin on every other screen. The key's touch area is its face. DARK and LIGHT use the Classic header only on MIXER.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <string>

namespace
{
void tap(snapshot::ShellFixture& fx, float x, float y)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
    for (const auto value : {gui::touch::kDown, gui::touch::kUp})
    {
        e.value = static_cast<std::int16_t>(value);
        fx.now += 10;
        fx.shell->dispatch(e, fx.now);
    }
    fx.settle();
}

// Where the breadcrumb's first word and the first key's face start in the settled frame (-1: not found).
struct Edges
{
    float crumb = -1, key = -1;
};
Edges edges(const gui::DrawList& dl, float keyTop)
{
    Edges out;
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Text && out.crumb < 0 && dl.textOf(c) == "HOME")
            out.crumb = c.rect.x;
        // The first key's face: the leftmost fill that starts on the keys' top and is as tall as a key.
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.y == keyTop && c.rect.h > 60 && c.rect.w < 200 &&
            (out.key < 0 || c.rect.x < out.key))
            out.key = c.rect.x;
    }
    return out;
}
} // namespace

TEST_CASE("snapshot.header: the Classic header starts at the body's left edge", "[snapshot]")
{
    using gui::theme::Skin;
    constexpr float keyMidY = 97;
    for (const auto skin : {Skin::Classic, Skin::Hdslave})
    {
        CAPTURE(static_cast<int>(skin));
        for (const std::string_view stockPlaces : {"home", "trackSetting", "mixer"})
        {
            CAPTURE(stockPlaces);
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            if (stockPlaces != "home")
                REQUIRE(fx.shell->open(stockPlaces));
            const auto e = edges(fx.settle(), 58);
            CHECK(e.crumb == 29);
            CHECK(e.key == 29);
            tap(fx, 20, keyMidY); // left of the key: nothing
            CHECK(fx.shell->current().id == stockPlaces);
            tap(fx, 40, keyMidY); // PROJECT
            CHECK(fx.shell->current().id == "project");
        }
        for (const std::string_view atMargin : {"utility", "arranger", "xyfx", "sceneManager"})
        {
            CAPTURE(atMargin);
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            REQUIRE(fx.shell->open(atMargin));
            const auto e = edges(fx.settle(), 58);
            CHECK(e.crumb == gui::layout::breadcrumbX);
            CHECK(e.key == gui::layout::slotA.x);
            tap(fx, 20, keyMidY); // inside the key now: PROJECT
            CHECK(fx.shell->current().id == "project");
        }
        // A track screen: the key is BACK and reaches the margin too.
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        REQUIRE(fx.shell->open("track.menu"));
        REQUIRE(fx.shell->open("track.playback"));
        CHECK(edges(fx.settle(), 58).key == gui::layout::slotA.x);
        tap(fx, 20, keyMidY);
        CHECK(fx.shell->current().id == "track.menu");
    }
    for (const auto skin : {Skin::Dark, Skin::Light})
        for (const std::string_view screen : {"home", "utility"})
        {
            CAPTURE(static_cast<int>(skin), screen);
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            if (screen != "home")
                REQUIRE(fx.shell->open(screen));
            const auto e = edges(fx.settle(), gui::layout::ctlY);
            CHECK(e.crumb == gui::layout::breadcrumbX);
            CHECK(e.key == gui::layout::slotA.x);
            tap(fx, 20, keyMidY);
            CHECK(fx.shell->current().id == "project");
        }
}


TEST_CASE("snapshot.header: DARK and LIGHT use the wide header and matching touch regions only on MIXER",
          "[snapshot][wide-mixer]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = GENERATE(gui::theme::Skin::Light, gui::theme::Skin::Dark);
    for (const bool onRelease : {false, true})
    {
        fx.values.set("ui.touchRelease", 0, onRelease ? 1.0f : 0.0f);
        fx.shell->home();
        CHECK(edges(fx.settle(), gui::layout::ctlY).key == gui::layout::slotA.x);
        REQUIRE(fx.shell->open("mixer"));
        const auto e = edges(fx.settle(), 58);
        CHECK(e.crumb == 29);
        CHECK(e.key == 29);
        tap(fx, 20, 97);
        CHECK(fx.shell->current().id == "mixer");
        tap(fx, 40, 97);
        CHECK(fx.shell->current().id == "project");
    }
}
