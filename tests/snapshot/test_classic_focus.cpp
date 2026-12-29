// Check the Classic selector at panel resolution, including controls that also mark an action in other themes.
#include "snapshot/Fixture.h"

#include "gui/theme/Draw.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

TEST_CASE("snapshot.classic focus: the frame, gap and filled tip move together on TRACK MENU",
          "[snapshot][theme][classic-focus]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->open("track.menu"));
    constexpr auto frame = gui::tokens::classic.text1 & 0x00FFFFFFu;
    constexpr auto gap = gui::tokens::classic.bg & 0x00FFFFFFu;
    const auto check = [&](int right, int previous) {
        const auto image = snapshot::render(fx.settle(), 800, 480);
        const auto pixel = [&](int x, int y) { return image.px[static_cast<std::size_t>(y * image.w + x)]; };
        CHECK(pixel(right - 1, 120) == frame);
        CHECK(pixel(right - 2, 120) == frame);
        CHECK(pixel(right - 3, 120) != frame);
        CHECK(pixel(right, 120) != frame);
        // Five rows from the foot the diagonal, the gap and the tip must be distinct.
        CHECK(pixel(right - 9, 145) == frame);
        CHECK(pixel(right - 8, 145) == gap);
        CHECK(pixel(right - 7, 145) == gap);
        CHECK(pixel(right - 6, 145) == frame);
        CHECK(pixel(right - 1, 149) == frame);
        CHECK(pixel(previous - 1, 149) != frame);
        CHECK(pixel(previous - 1, 120) != frame);
    };
    check(675, 780); // BROWSE
    fx.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, fx.now);
    check(780, 675); // SAMPLING/EDIT
}

TEST_CASE("snapshot.classic focus: small and fading controls keep their outlines inside their bounds",
          "[snapshot][theme][classic-focus]")
{
    const auto p = gui::theme::faded(gui::tokens::classic, 0.5f);
    for (const auto r : {gui::RectF{13, 13, 16, 16}, gui::RectF{12, 15, 40, 28}, gui::RectF{0, 0, 300, 100}})
    {
        gui::DrawList dl;
        gui::draw::focusRing(dl, p, r, gui::tokens::radiusM);
        REQUIRE_FALSE(dl.commands().empty());
        for (const auto& cmd : dl.commands())
        {
            CHECK((cmd.argb >> 24) == (p.text1 >> 24));
            CHECK(cmd.rect.x >= r.x);
            CHECK(cmd.rect.y >= r.y);
            CHECK(cmd.rect.right() <= r.right() + 0.001f);
            CHECK(cmd.rect.bottom() <= r.bottom() + 0.001f);
        }
        const auto image = snapshot::render(dl, 800, 480);
        // A double-painted edge at half opacity would approach 75% brightness.
        CHECK(std::none_of(image.px.begin(), image.px.end(), [](auto px) { return (px & 0xffu) > 150; }));
    }
}
