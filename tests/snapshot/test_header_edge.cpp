// The breadcrumb follows the body edge. BACK and PROJECT use the wide key on every screen. The key's touch area is its face in every theme.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/widgets/ContextBar.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <set>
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
    float crumb = -1, key = -1, right = -1;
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
        {
            out.key = c.rect.x;
            out.right = c.rect.right();
        }
    }
    return out;
}
} // namespace

TEST_CASE("snapshot.header: TRACKS shows a 4x4 grid except for the pencil on TRACK SETTING", "[snapshot][theme]")
{
    using gui::theme::Skin;
    const auto key = gui::layout::menuButton(0);
    for (const auto skin : {Skin::Classic, Skin::DriftOS, Skin::Dark, Skin::Light, Skin::Noir})
    {
        CAPTURE(static_cast<int>(skin));
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        const auto checkIcon = [&](bool editing) {
            std::set<float> rows, columns;
            int squares = 0;
            bool pencil = false;
            for (const auto& c : fx.settle().commands())
            {
                const auto r = c.rect;
                if (c.op != gui::DrawCmd::Op::Fill || r.w != r.h || r.x < key.x || r.right() > key.right() ||
                    r.y < key.y || r.bottom() > key.bottom())
                    continue;
                if (r.w < 4) // the diagonal is a series of dots half the width of a grid square
                    pencil = true;
                else
                {
                    rows.insert(r.y);
                    columns.insert(r.x);
                    ++squares;
                }
            }
            CHECK(pencil == editing);
            CHECK(squares == (editing ? 9 : 16));
            CHECK(rows.size() == (editing ? 3u : 4u));
            CHECK(columns.size() == rows.size());
        };
        checkIcon(false);
        tap(fx, key.x + key.w / 2, key.y + key.h / 2);
        REQUIRE(fx.shell->current().id == "trackSetting");
        checkIcon(true);
        tap(fx, key.x + key.w / 2, key.y + key.h / 2);
        REQUIRE(fx.shell->current().id == "home");
        checkIcon(false);
    }
}

TEST_CASE("snapshot.header: the original four themes keep the same readout size at two- and three-digit tempos",
          "[snapshot][theme][header-size]")
{
    using gui::theme::Skin;
    snapshot::ShellFixture fx;
    for (const auto skin : {Skin::Classic, Skin::Dark, Skin::Light, Skin::DriftOS})
        for (const auto* tempo : {"90.0", "120.0"})
        {
            CAPTURE(static_cast<int>(skin), tempo);
            fx.shell->state().skin = skin;
            fx.shell->state().bpm.format("%s", tempo);
            const auto& dl = fx.settle();
            int found = 0;
            for (const auto& c : dl.commands())
                if (c.op == gui::DrawCmd::Op::Text && c.rect.y < gui::layout::slotA.bottom() && dl.textOf(c) == tempo)
                {
                    CHECK(gui::baseTextStyle(c.style) == gui::TextStyleId::Value);
                    ++found;
                }
            CHECK(found == 1);
        }
}

TEST_CASE("snapshot.header: BACK and PROJECT keep the wide face and touch area across screens", "[snapshot]")
{
    using gui::theme::Skin;
    constexpr float keyMidY = 97;
    for (const auto skin : {Skin::Classic, Skin::DriftOS, Skin::Dark, Skin::Light, Skin::Noir})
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
            CHECK(e.key == 16);
            CHECK(e.right == 142);
            tap(fx, 12, keyMidY); // outside the key
            CHECK(fx.shell->current().id == stockPlaces);
            tap(fx, 20, keyMidY); // PROJECT in the extended area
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
            CHECK(e.key == 16);
            CHECK(e.right == 142);
            tap(fx, 12, keyMidY);
            CHECK(fx.shell->current().id == atMargin);
            tap(fx, 20, keyMidY); // BACK on UTILITY, PROJECT on the others
            CHECK(fx.shell->current().id == (atMargin == "utility" ? "home" : "project"));
        }
        // A track screen has the same BACK hit area.
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        REQUIRE(fx.shell->open("track.menu"));
        REQUIRE(fx.shell->open("track.playback"));
        const auto e = edges(fx.settle(), 58);
        CHECK(e.key == 16);
        CHECK(e.right == 142);
        tap(fx, 12, keyMidY);
        CHECK(fx.shell->current().id == "track.playback");
        tap(fx, 20, keyMidY);
        CHECK(fx.shell->current().id == "track.menu");
    }
}

TEST_CASE("snapshot.header: the HOME and MIXER keys work on both press and release", "[snapshot][wide-mixer]")
{
    using gui::theme::Skin;
    snapshot::ShellFixture fx;
    fx.shell->state().skin = GENERATE(Skin::Classic, Skin::DriftOS, Skin::Light, Skin::Dark, Skin::Noir);
    for (const bool onRelease : {false, true})
    {
        fx.values.set("ui.touchRelease", 0, onRelease ? 1.0f : 0.0f);
        for (const std::string_view screen : {"home", "mixer"})
        {
            CAPTURE(onRelease, screen);
            fx.shell->home();
            if (screen != "home")
                REQUIRE(fx.shell->open(screen));
            CHECK(edges(fx.settle(), gui::layout::ctlY).key == 16);
            tap(fx, 12, 97);
            CHECK(fx.shell->current().id == screen);
            tap(fx, 20, 97);
            CHECK(fx.shell->current().id == "project");
        }
    }
}

TEST_CASE("snapshot.header: the menu and preset touch regions follow their visible keys", "[snapshot][theme]")
{
    using Bar = gui::ContextBar;
    namespace L = gui::layout;
    Bar bar;
    CHECK(bar.hit(15, 97) == Bar::None);
    CHECK(bar.hit(16, 97) == Bar::SlotA);
    CHECK(bar.hit(141, 97) == Bar::SlotA);
    CHECK(bar.hit(142, 97) == Bar::None);
    CHECK(bar.hit(265, 97) == Bar::Bpm);
    CHECK(bar.hit(266, 97) == Bar::Quantize);
    CHECK(bar.hit(485, 97) == Bar::Scene);
    CHECK(bar.hit(486, 97) == Bar::Pattern);
    for (int i = 0; i < L::menuCount; ++i)
    {
        const auto r = L::menuButton(i);
        CHECK(bar.hit(r.x + 1, r.y + 1) == Bar::Menu0 + i);
        CHECK(bar.hit(r.right() - 1, r.bottom() - 1) == Bar::Menu0 + i);
        CHECK(bar.hit(r.right() + 1, 97) == Bar::None);
    }
    gui::ContextBarModel m;
    m.preset = true;
    m.presetKey = "REPLACE";
    bar.set(m);
    CHECK(bar.hit(269, 97) == Bar::Bpm);
    CHECK(bar.hit(270, 97) == Bar::Quantize);
    CHECK(bar.hit(L::slotE.x + 10, 97) == Bar::PresetCard);
    const auto centre = [&](gui::RectF r) { return bar.hit(r.x + r.w / 2, r.y + r.h / 2); };
    CHECK(centre(Bar::presetKeyRect()) == Bar::PresetKey);
    CHECK(centre(Bar::presetPrevRect()) == Bar::PresetPrev);
    CHECK(centre(Bar::presetNextRect()) == Bar::PresetNext);
}

TEST_CASE("snapshot.header: NOIR opens Scene from its left edge and keeps the gap inactive", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = gui::theme::Skin::Noir;
    fx.values.set("ui.touchRelease", 0, GENERATE(0.0f, 1.0f));
    fx.settle();
    // NOIR's menu tempo ends at 362 and Scene starts at 372. The other themes start Scene at 390.
    tap(fx, 367, 97);
    REQUIRE(fx.shell->current().id == "home");
    tap(fx, 375, 97);
    CHECK(fx.shell->current().id == "sceneManager");
}

TEST_CASE("snapshot.header: the tempo and swing steppers respond at their drawn marks in every theme",
          "[snapshot][theme]")
{
    using gui::theme::Skin;
    snapshot::ShellFixture fx;
    fx.shell->state().skin = GENERATE(Skin::Classic, Skin::DriftOS, Skin::Light, Skin::Dark, Skin::Noir);
    REQUIRE(fx.shell->open("bpmQuantize"));
    const auto tapMark = [&](std::string_view mark)
    {
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == mark)
            {
                tap(fx, c.rect.x, c.rect.y);
                return;
            }
        FAIL("missing stepper mark " << mark);
    };
    const auto checkSteps = [&](std::string_view key)
    {
        const auto before = fx.values.get(key, 0);
        tapMark("+");
        CHECK(fx.values.get(key, 0) > before);
        tapMark("−");
        CHECK(fx.values.get(key, 0) == before);
    };
    checkSteps("project.tempo");
    tap(fx, 900, 244); // focus SWING
    checkSteps("project.swing");
}
