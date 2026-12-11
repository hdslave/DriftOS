// What a GLES2 frame hands the driver (gui::FrameTiming's textureBytes, textureAllocs, vertexBytes), on a stub GLES2
// table (unit/gui/FakeGles.h): an image goes up whole the first time and when its size changes (a reallocation), only
// its dirty rectangles on the next serial, nothing while its serial holds; every draw pass hands over the frame's
// vertices; a frame with nothing to redraw hands over nothing. The counts match what the stubs received.
#include "gui/render/GlesRenderer.h"
#include "gui/render/Renderer.h"
#include "unit/gui/FakeGles.h"
#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <vector>

namespace
{
constexpr int kW = 780, kH = 285; // a plug-in canvas, 1:1 on the 800 × 480 panel
constexpr std::size_t kVertexBytes = 48;

struct Canvas
{
    std::vector<std::uint32_t> px;
    std::vector<gui::ImageRect> dirty;
    gui::Image image {};
    Canvas(int w = kW, int h = kH) : px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0xFF336699u)
    {
        image = {px.data(), static_cast<std::uint16_t>(w), static_cast<std::uint16_t>(h), static_cast<std::uint16_t>(w),
                 1, {}};
    }
    void touch(gui::ImageRect r)
    {
        dirty.assign(1, r);
        image.dirty = dirty;
        ++image.serial;
    }
};

void frame(gui::DrawList& dl, const gui::Image* img, std::uint32_t box = 0xFF262B33u)
{
    dl.clear();
    dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
    dl.fill({600, 300, 200, 40}, box, 6);
    if (img != nullptr)
        dl.image({16, 152, 1248, 456}, *img);
    dl.text(640, 700, gui::Align::Centre, gui::TextStyleId::Label, 0xFFE8ECF2u, "UNDER THE CANVAS");
}

struct Rig
{
    fakegles::Surface surface;
    std::unique_ptr<gui::Renderer> renderer;
    explicit Rig(bool vertexBuffers = true) : surface({800, 480}, vertexBuffers)
    {
        std::string error;
        renderer = gui::makeGlesRenderer(surface, rendertest::atlas(0.625f), error);
        INFO(error);
        REQUIRE(renderer);
    }
    gui::FrameTiming render(const gui::DrawList& dl)
    {
        fakegles::record().reset();
        gui::FrameTiming t;
        REQUIRE(renderer->render(dl, t));
        return t;
    }
};
} // namespace

TEST_CASE("GlesRenderer: a frame uploads a new image whole, once", "[render][gles-uploads]")
{
    Rig rig;
    Canvas c;
    gui::DrawList dl;
    frame(dl, &c.image);
    const auto first = rig.render(dl);
    CHECK(first.textureBytes == std::size_t {kW} * kH * 4);
    CHECK(first.textureBytes == fakegles::record().texSubImageBytes);
    CHECK(first.textureAllocs == 1); // the 1 × 1 placeholder grows to the image's size
    CHECK(first.textureAllocs == fakegles::record().texImageCalls);

    rig.renderer->invalidate(); // a full redraw of the same serial: the texture already holds it
    const auto again = rig.render(dl);
    CHECK(again.damagedPixels == 800L * 480);
    CHECK(again.textureBytes == 0);
    CHECK(again.textureAllocs == 0);
    CHECK(again.vertexBytes > 0);
}

TEST_CASE("GlesRenderer: a frame uploads only the image's dirty rectangles", "[render][gles-uploads]")
{
    Rig rig;
    Canvas c;
    gui::DrawList dl;
    frame(dl, &c.image);
    rig.render(dl);
    c.touch({100, 40, 10, 20});
    frame(dl, &c.image);
    const auto t = rig.render(dl);
    CHECK(t.textureBytes == 10 * 20 * 4);
    CHECK(t.textureBytes == fakegles::record().texSubImageBytes);
    CHECK(t.textureAllocs == 0);

    c.touch({0, 0, 3, 2});
    c.touch({5, 5, 4, 4}); // two serials on: the whole image again
    frame(dl, &c.image);
    const auto skipped = rig.render(dl);
    CHECK(skipped.textureBytes == std::size_t {kW} * kH * 4);
    CHECK(skipped.textureAllocs == 0);
}

TEST_CASE("GlesRenderer: a frame reallocates the image texture when the size changes", "[render][gles-uploads]")
{
    Rig rig;
    Canvas c;
    gui::DrawList dl;
    frame(dl, &c.image);
    rig.render(dl);
    Canvas smaller(400, 200);
    frame(dl, &smaller.image);
    const auto t = rig.render(dl);
    CHECK(t.textureAllocs == 1);
    CHECK(t.textureAllocs == fakegles::record().texImageCalls);
    CHECK(t.textureBytes == 400u * 200u * 4u);
}

TEST_CASE("GlesRenderer: a frame's vertex bytes are what its draws hand over", "[render][gles-uploads]")
{
    const bool vertexBuffers = GENERATE(true, false);
    CAPTURE(vertexBuffers);
    Rig rig(vertexBuffers);
    gui::DrawList dl;
    frame(dl, nullptr);
    const auto t = rig.render(dl);
    CHECK(t.textureBytes == 0);
    CHECK(t.textureAllocs == 0);
    REQUIRE(t.vertexBytes > 0);
    CHECK(t.vertexBytes % (4 * kVertexBytes) == 0); // whole quads
    if (vertexBuffers)
        CHECK(t.vertexBytes == fakegles::record().bufferBytes);
    else
        CHECK(fakegles::record().bufferBytes == 0);

    frame(dl, nullptr, 0xFF445566u); // one box changes colour: still one pass over the whole list
    const auto next = rig.render(dl);
    CHECK(next.vertexBytes == t.vertexBytes);
}

TEST_CASE("GlesRenderer: client arrays count the same vertex bytes a VBO is given", "[render][gles-uploads]")
{
    Rig vbo(true), arrays(false);
    gui::DrawList dl;
    frame(dl, nullptr);
    const auto given = vbo.render(dl);
    const auto vboBytes = fakegles::record().bufferBytes;
    REQUIRE(vboBytes > 0);
    CHECK(given.vertexBytes == vboBytes);
    CHECK(arrays.render(dl).vertexBytes == vboBytes);
}

TEST_CASE("GlesRenderer: a frame with nothing to redraw hands over nothing", "[render][gles-uploads]")
{
    Rig rig;
    Canvas c;
    gui::DrawList dl;
    frame(dl, &c.image);
    rig.render(dl);
    const int presents = rig.surface.presents();
    const auto t = rig.render(dl);
    CHECK(t.damagedPixels == 0);
    CHECK(t.textureBytes == 0);
    CHECK(t.textureAllocs == 0);
    CHECK(t.vertexBytes == 0);
    CHECK(rig.surface.presents() == presents);
}

TEST_CASE("GlesRenderer: a frame that first scrolls a name allocates the scroll backing, once", "[render][gles-uploads]")
{
    Rig rig;
    gui::DrawList dl;
    const auto scrolled = [&](int pixels)
    {
        frame(dl, nullptr);
        dl.text(40, 150, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                "An Analog Percussion rehearsal take.wav", 0, gui::TextClip {40, 250}, pixels, true);
        REQUIRE(dl.scrollingText());
    };
    scrolled(0);
    const auto first = rig.render(dl);
    CHECK(first.textureAllocs == 1); // the backing texture, made without pixels
    CHECK(first.textureAllocs == fakegles::record().texImageCalls);
    CHECK(first.textureBytes == 0);
    CHECK(first.vertexBytes > 0);
    for (int step = 1; step <= 4; ++step)
    {
        scrolled(step);
        const auto t = rig.render(dl);
        CHECK(t.textureAllocs == 0);
        CHECK(t.vertexBytes == fakegles::record().bufferBytes);
    }
}
