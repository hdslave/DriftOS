// Damage tracking: the tracker merges rects; the frame diff finds exactly the commands that
// changed (also when commands are inserted or removed); a partial redraw is pixel-identical to a full redraw of the
// same frame, over random edit sequences. Ported from v1 tests/unit/render/test_damage.cpp (the JUCE backend dropped).
#include "unit/gui/RenderFixtures.h"
#include "gui/render/Damage.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/render/OffscreenRenderer.h"
#include "gui/render/Renderer.h"

#include <catch_amalgamated.hpp>

#include <random>

namespace
{
bool contains(std::span<const gui::RectF> rects, gui::RectF r)
{
    for (const auto& d : rects)
        if (d.x <= r.x && d.y <= r.y && d.right() >= r.right() && d.bottom() >= r.bottom())
            return true;
    return false;
}

// A frame with `n` tiles; tile `changed` gets another colour, tile `extra` an extra overlay (inserted command).
void tiles(gui::DrawList& dl, int changed = -1, int extra = -1, int skip = -1)
{
    dl.clear();
    dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
    for (int i = 0; i < 40; ++i)
    {
        if (i == skip)
            continue;
        const gui::RectF r{20.0f + 150.0f * (i % 8), 20.0f + 140.0f * static_cast<float>(i / 8), 120, 100};
        dl.fill(r, i == changed ? 0xFFFF0000u : 0xFF1A1E25u, 8);
        if (i == extra)
            dl.fill({r.x + 10, r.y + 10, 30, 30}, 0x80FFFFFFu, 4);
        dl.text(r.x + 60, r.y + 50, gui::Align::Centre, gui::TextStyleId::Label, 0xFFE8ECF2u, "TILE");
    }
}
} // namespace

TEST_CASE("render damage: tracker merges near rects, caps the count and reports full", "[render][damage]")
{
    gui::DamageTracker t;
    CHECK(t.empty());
    t.invalidate({10, 10, 20, 20});
    t.invalidate({32, 10, 20, 20}); // 2 lpx apart: merged
    REQUIRE(t.rects().size() == 1);
    CHECK(t.rects()[0].x == 10);
    CHECK(t.rects()[0].right() == 52);
    for (int i = 0; i < 20; ++i)
        t.invalidate({100.0f + 50.0f * i, 300, 10, 10});
    CHECK(t.rects().size() <= static_cast<std::size_t>(gui::DamageTracker::kMaxRects));
    for (int i = 0; i < 20; ++i)
        CHECK(contains(t.rects(), {100.0f + 50.0f * i, 300, 10, 10}));
    t.invalidate({-50, -50, 10, 10}); // off canvas: ignored
    auto taken = t.take();
    CHECK(! taken.empty());
    CHECK(t.empty());
    t.invalidateAll();
    taken = t.take();
    REQUIRE(taken.size() == 1);
    CHECK(taken[0].w == 1280);
    CHECK(taken[0].h == 768);
}

TEST_CASE("render damage: the frame diff damages only changed, inserted and removed commands", "[render][damage]")
{
    gui::FrameDiff diff;
    gui::DamageTracker t;
    gui::DrawList a;
    tiles(a);
    diff.diff(a, t);
    CHECK(t.full()); // first frame
    t.take();
    diff.diff(a, t);
    CHECK(t.empty()); // identical frame

    gui::DrawList b;
    tiles(b, 12);
    diff.diff(b, t);
    REQUIRE(t.rects().size() == 1);
    const gui::RectF tile12{20.0f + 150.0f * 4, 20.0f + 140.0f, 120, 100};
    CHECK(contains(t.rects(), tile12));
    CHECK(t.rects()[0].w < 140); // only that tile (+ margins)
    t.take();

    tiles(b, 12, 30); // insertion in tile 30: no cascade over the following commands
    diff.diff(b, t);
    REQUIRE(t.rects().size() == 1);
    CHECK(t.rects()[0].w < 60);
    t.take();

    tiles(b, 12, -1, 5); // tile 5 removed, tile 30's overlay removed
    diff.diff(b, t);
    CHECK(t.rects().size() == 2);
    t.take();

    // The same frame again: nothing.
    tiles(b, 12, -1, 5);
    diff.diff(b, t);
    CHECK(t.empty());
}

TEST_CASE("render damage: changing letter spacing invalidates the whole centred label", "[render][damage]")
{
    const auto& atlas = rendertest::atlas(0.625f);
    constexpr auto style = gui::TextStyleId::Title;
    constexpr std::string_view label = "MIDI · 16";
    CHECK(atlas.measure(style, label, 1) == atlas.measure(style, label) + 8);

    gui::DrawList compact, spaced;
    compact.text(120, 60, gui::Align::Centre, style, 0xFFFFFFFFu, label);
    spaced.text(120, 60, gui::Align::Centre, style, 0xFFFFFFFFu, label, 2);
    gui::FrameDiff diff(&atlas);
    const auto old = diff.bounds(compact, compact.commands()[0]);
    const auto next = diff.bounds(spaced, spaced.commands()[0]);
    CHECK(next.w == old.w + 16);
    CHECK(next.x == old.x - 8);
    gui::DamageTracker damage;
    diff.diff(compact, damage);
    damage.take();
    diff.diff(spaced, damage);
    CHECK(contains(damage.rects(), next));
}

TEST_CASE("render damage: partial redraws are pixel-identical to full redraws", "[render][damage]")
{
    const auto& atlas = rendertest::atlas(0.625f);
    {
        auto raster = [&] { return gui::makeSoftRasterizer(atlas); };
        auto damaged = gui::makeCpuRenderer(raster(), gui::makeMemoryPresenter(800, 480), &atlas);
        auto full = gui::makeCpuRenderer(raster(), gui::makeMemoryPresenter(800, 480), &atlas);
        full->setDamageTracking(false);
        std::mt19937 rng(1234);
        long partialFrames = 0, skipped = 0;
        for (int frame = 0; frame < 120; ++frame)
        {
            gui::DrawList dl;
            const int pick = static_cast<int>(rng() % 6);
            if (pick == 0)
                rendertest::referenceList(dl, static_cast<int>(rng() % 5));
            else
                tiles(dl, static_cast<int>(rng() % 48) - 4, static_cast<int>(rng() % 48) - 4,
                      static_cast<int>(rng() % 60) - 10);
            if (rng() % 7 == 0)
                dl.invalidate({static_cast<float>(rng() % 1200), static_cast<float>(rng() % 700), 50, 40});
            gui::FrameTiming t1, t2;
            REQUIRE(damaged->render(dl, t1));
            REQUIRE(full->render(dl, t2));
            partialFrames += t1.damagedPixels > 0 && t1.damagedPixels < 800L * 480;
            skipped += t1.damagedPixels == 0;
            std::vector<std::uint32_t> a, b;
            REQUIRE(damaged->readPixels(a));
            REQUIRE(full->readPixels(b));
            INFO("frame " << frame);
            REQUIRE(rendertest::rgbOnly(a) == rendertest::rgbOnly(b));
        }
        CHECK(partialFrames > 10);
        CHECK(skipped > 0);
    }
}

TEST_CASE("render damage: OffscreenRenderer skips unchanged frames and redraws the changed rect only",
          "[render][damage]")
{
    gui::render::OffscreenRenderer off;
    std::string error;
    REQUIRE(off.open(800, 480, rendertest::atlasDir(), error));
    gui::DrawList dl;
    tiles(dl);
    gui::FrameTiming t;
    const auto first = off.draw(dl, &t);
    CHECK(t.damagedPixels == 800L * 480);
    off.draw(dl, &t);
    CHECK(t.damagedPixels == 0);
    tiles(dl, 3);
    const auto second = off.draw(dl, &t);
    CHECK(t.damagedPixels > 0);
    CHECK(t.damagedPixels < 800L * 480 / 20);
    CHECK(first != second);
    CHECK(off.measure()(gui::TextStyleId::Label, "TILE") > 10.0f);
}

TEST_CASE("render damage: a scroll changes ink rows while the backdrop stays valid", "[render][damage]")
{
    const auto& atlas = rendertest::atlas(0.625f);
    gui::FrameDamage damage(&atlas);
    gui::DrawList dl;
    constexpr gui::TextClip viewport{30, 250};
    const auto build = [&](std::string_view name, int offset, bool offscreen = false)
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xff182327u);
        if (offscreen)
            dl.fill({1400, 1400, 10, 10}, 0xffffffffu);
        dl.text(30, 120, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffffffffu, name, 0, viewport, offset,
                true);
    };

    build("Bass Stem 24", 0);
    REQUIRE(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::Full);
    CHECK_FALSE(damage.sceneUnchanged());
    build("Bass Stem 24", 1);
    REQUIRE(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::Partial);
    CHECK(damage.sceneUnchanged());
    REQUIRE(damage.rects().size() == 1);
    CHECK(damage.rects()[0].y1 - damage.rects()[0].y0 < 28);
    CHECK(damage.rects()[0].x0 <= 19);
    CHECK(damage.rects()[0].x1 >= 156);

    build("Bass Stem 24", 2);
    CHECK(damage.compute(dl, 800, 480, true) == gui::FrameDamage::Kind::Marquees);
    CHECK(damage.rects().empty());
    CHECK(damage.compute(dl, 800, 480, true) == gui::FrameDamage::Kind::None);

    build("Bass Stem 25", 2);
    CHECK(damage.compute(dl, 800, 480, true) == gui::FrameDamage::Kind::Partial);
    CHECK_FALSE(damage.sceneUnchanged());
    CHECK(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::None);
    CHECK(damage.sceneUnchanged());

    build("Bass Stem 25", 2, true);
    CHECK(damage.compute(dl, 800, 480, true) == gui::FrameDamage::Kind::None);
    CHECK_FALSE(damage.sceneUnchanged()); // no visible damage, but the marquee command changed index

    dl.invalidate({10, 10, 20, 20});
    CHECK(damage.compute(dl, 800, 480, true) == gui::FrameDamage::Kind::Partial);
    CHECK_FALSE(damage.sceneUnchanged());
}

TEST_CASE("render damage: repaint of a retained backdrop excludes matched scrolling names", "[render][damage]")
{
    const auto& atlas = rendertest::atlas(0.625f);
    gui::FrameDamage damage(&atlas);
    gui::DrawList dl;
    const auto build = [&](int offset, gui::RectF control, std::uint32_t colour)
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xff182327u);
        dl.fill(control, colour);
        dl.text(30, 120, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffffffffu, "Bass Stem 24", 0, {30, 250},
                offset, true);
    };
    const gui::RectF chip{28, 200, 12, 6};
    build(0, chip, 0xff00ff00u);
    REQUIRE(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::Full);
    build(1, chip, 0xff0000ffu);
    REQUIRE(damage.compute(dl, 800, 480, true) == gui::FrameDamage::Kind::Partial);
    REQUIRE(damage.rects().size() == 1);
    CHECK(damage.rects()[0].y0 >= 120);
    CHECK(damage.rects()[0].area() < 100);
    CHECK_FALSE(damage.sceneUnchanged());

    build(2, {1400, 1400, 12, 6}, 0xff0000ffu);
    REQUIRE(damage.compute(dl, 800, 480, true) == gui::FrameDamage::Kind::Partial);
    build(3, {1400, 1400, 12, 6}, 0xff00ff00u);
    CHECK(damage.compute(dl, 800, 480, true) == gui::FrameDamage::Kind::Marquees);
    CHECK(damage.rects().empty());
    CHECK_FALSE(damage.sceneUnchanged());

    build(4, chip, 0xff00ff00u);
    REQUIRE(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::Partial);
    REQUIRE(damage.rects().size() == 2); // complete framebuffer still needs the scrolling name's old pixels cleared
    CHECK((damage.rects()[0].y0 < 80 || damage.rects()[1].y0 < 80));
}
