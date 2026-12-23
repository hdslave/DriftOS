// Damage tracking: the tracker merges rects; the frame diff finds exactly the commands that
// changed (also when commands are inserted or removed); a partial redraw is pixel-identical to a full redraw of the
// same frame, over random edit sequences. Ported from v1 tests/unit/render/test_damage.cpp (the JUCE backend dropped).
#include "unit/gui/RenderFixtures.h"
#include "gui/render/Damage.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/render/OffscreenRenderer.h"
#include "gui/render/Renderer.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <random>
#include <span>
#include <vector>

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

TEST_CASE("render damage: where most of the screen changes, all is redrawn, but what changed is known",
          "[render][damage]")
{
    gui::FrameDamage damage(&rendertest::atlas(0.625f));
    gui::DrawList dl;
    const auto build = [&](std::uint32_t large, std::uint32_t small)
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xff182327u);
        dl.fill({0, 160, 1280, 560}, large);
        dl.fill({40, 40, 80, 40}, small);
    };
    build(0xff00ff00u, 0xff00ff00u);
    REQUIRE(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::Full);
    REQUIRE(damage.changed().size() == 1); // the first one: everything
    CHECK(damage.changed()[0].area() == 800L * 480);

    build(0xff0000ffu, 0xff00ff00u);
    REQUIRE(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::Full);
    CHECK(damage.rects()[0].area() == 800L * 480);
    CHECK(damage.pixels() == 800L * 480);
    REQUIRE(damage.changed().size() == 1);
    CHECK(damage.changed()[0].y0 <= 100);
    CHECK(damage.changed()[0].y0 >= 97);
    CHECK(damage.changed()[0].y1 >= 450);
    CHECK(damage.changed()[0].y1 <= 453);

    build(0xff0000ffu, 0xff0000ffu); // a small one after it
    REQUIRE(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::Partial);
    REQUIRE(damage.changed().size() == damage.rects().size());
    CHECK(damage.changed()[0].y1 < 60);

    build(0xff00ff00u, 0xff0000ffu);
    dl.invalidateAll();
    REQUIRE(damage.compute(dl, 800, 480) == gui::FrameDamage::Kind::Full);
    CHECK(damage.changed()[0].area() == 800L * 480);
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

namespace
{
// The frame of a name scrolling on a panel, and what marqueesOnTop says of it.
struct NameFrame
{
    gui::DrawList dl;
    gui::FrameDiff diff{&rendertest::atlas(0.625f)};
    std::array<std::size_t, 4> indices{};
    long pixels = -1;
    static constexpr gui::TextClip kViewport{40, 250};

    void begin()
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xff182327u);
        dl.fill({24, 90, 260, 100}, 0xff303840u, 8);
    }
    void name(float y = 150)
    {
        dl.text(40, y, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                "An Analog Percussion rehearsal take.wav", 0, kViewport, 3, true);
    }
    std::size_t onTop(std::size_t room = 4)
    {
        gui::DamageTracker out;
        diff.reset();
        diff.diff(dl, out);
        return gui::marqueesOnTop(dl, diff.commandBounds(), 0.625f, std::span(indices).first(room), pixels);
    }
};
} // namespace

TEST_CASE("render damage: a scrolling name inside an outline is drawn on top; under a ring or a fill it is not",
          "[render][damage]")
{
    NameFrame f;
    f.begin();
    CHECK(f.onTop() == 0); // no name
    f.name();
    REQUIRE(f.onTop() == 1);
    CHECK(f.indices[0] == 2);
    const auto ink = f.diff.commandBounds()[2];
    CHECK(f.pixels == static_cast<long>(std::ceil(ink.w * 0.625f)) * static_cast<long>(std::ceil(ink.h * 0.625f)));
    CHECK(f.pixels > 0);

    SECTION("a selected tile's outline, drawn after its name")
    {
        f.dl.stroke({24.8f, 90.8f, 258.4f, 98.4f}, 0xffff7e72u, 1.6f, 8);
        CHECK(f.onTop() == 1);
        CHECK(f.indices[0] == 2);
    }
    SECTION("a focused card's two rings, and a ring outside the panel")
    {
        f.dl.stroke({25, 91, 258, 98}, 0xffff7e72u, 2);
        f.dl.stroke({28, 94, 252, 92}, 0xff8090a0u, 1);
        f.dl.stroke({19, 85, 270, 110}, 0xffff7e72u, 2, 12);
        CHECK(f.onTop() == 1);
    }
    SECTION("an outline whose side crosses the name's room: left, right, top, bottom")
    {
        const gui::RectF crossing[] = {{120, 90, 260, 100}, {-100, 90, 260, 100}, {24, 148, 260, 60},
                                       {24, 60, 260, 92}};
        for (const auto& ring : crossing)
        {
            CAPTURE(ring.x, ring.y);
            f.begin();
            f.name();
            f.dl.stroke(ring, 0xffff7e72u, 1.6f, 8);
            CHECK(f.onTop() == 0);
        }
    }
    SECTION("an outline that hugs the name's room")
    {
        f.dl.stroke({38, 120, 214, 60}, 0xffff7e72u, 2);
        CHECK(f.onTop() == 0);
    }
    SECTION("square corners leave the room clear where round ones may reach into it")
    {
        f.dl.stroke({36, 120, 222, 60}, 0xffff7e72u, 2);
        CHECK(f.onTop() == 1);
        f.begin();
        f.name();
        f.dl.stroke({36, 120, 222, 60}, 0xffff7e72u, 2, 30);
        CHECK(f.onTop() == 0);
    }
    SECTION("an outline of no width (the GPU fills it), and one with a negative radius")
    {
        f.dl.stroke({24.8f, 90.8f, 258.4f, 98.4f}, 0xffff7e72u, 0, 8);
        CHECK(f.onTop() == 0);
        f.begin();
        f.name();
        f.dl.stroke({39, 120, 220, 60}, 0xffff7e72u, 2, -10); // square to the shader: its side is too near
        CHECK(f.onTop() == 0);
        f.begin();
        f.name();
        f.dl.stroke({36, 120, 222, 60}, 0xffff7e72u, 2, -10);
        CHECK(f.onTop() == 1);
    }
    SECTION("a fill over the name, and one beside it")
    {
        f.dl.fill({60, 200, 70, 20}, 0xaa2040ffu, 3);
        CHECK(f.onTop() == 1);
        f.dl.fill({60, 142, 70, 20}, 0xaa2040ffu, 3);
        CHECK(f.onTop() == 0);
    }
    SECTION("a translucent fill over the whole panel, name and all")
    {
        f.dl.fill({24, 90, 260, 100}, 0x80000000u, 8);
        CHECK(f.onTop() == 0);
    }
    SECTION("an outline before the name never counts; a text over it does")
    {
        f.begin();
        f.dl.stroke({120, 90, 260, 100}, 0xffff7e72u, 1.6f, 8);
        f.name();
        REQUIRE(f.onTop() == 1);
        CHECK(f.indices[0] == 3);
        f.dl.text(100, 150, gui::Align::Left, gui::TextStyleId::Label, 0xffffffffu, "REC");
        CHECK(f.onTop() == 0);
    }
    SECTION("more names than there is room for; another frame's bounds")
    {
        f.name(170);
        REQUIRE(f.onTop() == 2);
        CHECK(f.indices[0] == 2);
        CHECK(f.indices[1] == 3);
        CHECK(f.onTop(2) == 2);
        CHECK(f.onTop(1) == 0);
        const std::vector<gui::RectF> other(f.dl.commands().size() + 1);
        CHECK(gui::marqueesOnTop(f.dl, other, 0.625f, f.indices, f.pixels) == 0);
    }
}

// The claim behind it: an outline that marqueesOnTop leaves a name on top of paints no pixel in the name's room.
// Checked on the software rasteriser here (the GPU backend: tests/unit/platform_linux_gpu), over outlines of every
// width and corner radius set close around the room.
TEST_CASE("render damage: an outline that leaves a name on top paints no pixel in the name's room", "[render][damage]")
{
    const float scale = GENERATE(0.625f, 1.0f);
    const int w = scale == 1.0f ? 1280 : 800, h = scale == 1.0f ? 768 : 480;
    const auto& atlas = rendertest::atlas(scale);
    auto renderer = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);
    renderer->setDamageTracking(false);
    gui::FrameTiming t;
    std::vector<std::uint32_t> ground, px;
    int onTop = 0, close = 0, refused = 0;
    for (int n = 0; n < 600; ++n)
    {
        const auto o = rendertest::outlinedName(atlas, scale, n);
        if (! o.onTop)
        {
            ++refused;
            continue;
        }
        // The software rasteriser does not clamp an outline's radius to its size as the GPU's shader does (and as
        // marqueesOnTop, which only the GPU backend asks, assumes): such outlines are checked on the GPU alone.
        if (o.pill)
            continue;
        ++onTop;
        close += o.gap < 6;
        if (ground.empty())
        {
            REQUIRE(renderer->render(o.ground, t));
            REQUIRE(renderer->readPixels(ground));
        }
        REQUIRE(renderer->render(o.alone, t));
        REQUIRE(renderer->readPixels(px));
        const auto& ring = o.alone.commands()[1];
        INFO("case " << n << " scale " << scale << " ring " << ring.rect.x << "," << ring.rect.y << " " << ring.rect.w
                     << "x" << ring.rect.h << " width " << ring.strokeWidth << " radius " << ring.radius);
        REQUIRE(rendertest::differInRoom(o, ground, px, w) == 0);
    }
    INFO("on top " << onTop << ", close " << close << ", refused " << refused);
    CHECK(onTop > 200);
    CHECK(close > 20); // outlines within 6 lpx of the room among them
    CHECK(refused > 100);
}
