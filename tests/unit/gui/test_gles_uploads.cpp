// What a GLES2 frame hands the driver (gui::FrameTiming's textureBytes, textureAllocs, vertexBytes), on a stub GLES2
// table (unit/gui/FakeGles.h): an image goes up whole the first time and when its size changes (a reallocation), only
// its dirty rectangles on the next serial, nothing while its serial holds; persistent images (static theme art) keep
// textures of their own, so later frames upload none of them and a plug-in's screen keeps the shared texture; every
// draw pass hands over the frame's vertices; a frame with nothing to redraw hands over nothing. The counts match what
// the stubs received.
#include "gui/render/GlesRenderer.h"
#include "gui/render/Renderer.h"
#include "unit/gui/FakeGles.h"
#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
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

// Static theme art: pixels that never change, at an address that lasts.
struct Art
{
    std::vector<std::uint32_t> px;
    gui::Image image {};
    Art(int w, int h, std::uint32_t colour) : px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), colour)
    {
        image = {px.data(), static_cast<std::uint16_t>(w), static_cast<std::uint16_t>(h), static_cast<std::uint16_t>(w),
                 1, {}, true};
    }
    std::size_t bytes() const { return px.size() * 4; }
};

// A full frame showing `images` side by side, after the background and one box (drawn before any image).
void artFrame(gui::DrawList& dl, std::initializer_list<const gui::Image*> images)
{
    dl.clear();
    dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
    dl.fill({600, 300, 200, 40}, 0xFF262B33u, 6);
    float x = 16;
    for (const auto* img : images)
    {
        dl.image({x, 100, 96, 64}, *img);
        x += 100;
    }
}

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

TEST_CASE("GlesRenderer: compact and expanded panels share pixels but change filtering", "[render][gles-uploads]")
{
    Rig rig;
    Canvas c;
    gui::DrawList dl;
    const auto draw = [&](gui::ImageFilter filter)
    {
        dl.clear();
        dl.image({44, 300, 864, 316}, c.image, 0xFFFFFFFFu, filter);
        return rig.render(dl);
    };
    const auto filters = [](int mode)
    {
        return std::vector<std::pair<unsigned, int>> {{hal::gl::kTextureMinFilter, mode},
                                                      {hal::gl::kTextureMagFilter, mode}};
    };
    CHECK(draw(gui::ImageFilter::Linear).textureBytes == c.px.size() * 4);
    CHECK(fakegles::record().imageFilters == filters(hal::gl::kLinear));
    c.touch({300, 140, 4, 5});
    CHECK(draw(gui::ImageFilter::Linear).textureBytes == 4 * 5 * 4);
    CHECK(fakegles::record().imageFilters.empty());
    CHECK(draw(gui::ImageFilter::Nearest).textureBytes == 0);
    CHECK(fakegles::record().imageFilters == filters(hal::gl::kNearest));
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

TEST_CASE("GlesRenderer: a ring is drawn in two parts, and only its new columns go up", "[render][gles-uploads]")
{
    Rig rig;
    Canvas c;
    gui::DrawList dl;
    const auto images = [&] { // x, y, u and v of the images' corners, four in turn
        std::vector<std::array<float, 4>> out;
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
        dl.image({16, 152, 1248, 456}, c.image); // 1:1 from {10, 95}
        const auto t = rig.render(dl);
        const auto& v = fakegles::record().vertices;
        for (std::size_t i = 4 * kVertexBytes; i + kVertexBytes <= v.size(); i += kVertexBytes) // after the ground
        {
            std::array<float, 4> corner;
            std::memcpy(corner.data(), v.data() + i, sizeof corner);
            out.push_back(corner);
        }
        return std::pair {out, t.textureBytes};
    };
    const auto [whole, first] = images();
    REQUIRE(whole.size() == 4);
    CHECK(first == std::size_t {kW} * kH * 4);
    c.touch({193, 0, 2, kH});
    c.image.turn = 195;
    const auto [parts, moved] = images();
    CHECK(moved == 2 * kH * 4);
    REQUIRE(parts.size() == 8);
    const float seam = 10 + kW - 195;
    const float turn = 195.0f / kW;
    const std::array<std::array<float, 4>, 8> want {{{10, 95, turn, 0}, {seam, 95, 1, 0}, {10, 380, turn, 1}, {seam, 380, 1, 1},
                                                     {seam, 95, 0, 0}, {790, 95, turn, 0}, {seam, 380, 0, 1}, {790, 380, turn, 1}}};
    for (std::size_t i = 0; i < want.size(); ++i)
        for (std::size_t k = 0; k < 4; ++k)
        {
            CAPTURE(i, k);
            CHECK(parts[i][k] == Catch::Approx(want[i][k]).margin(1e-3));
        }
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

    frame(dl, nullptr, 0xFF445566u); // one box changes colour: only the quads that reach it are drawn again
    const auto next = rig.render(dl);
    CHECK(next.vertexBytes == 2 * 4 * kVertexBytes); // the background and the box
    if (vertexBuffers)
        CHECK(next.vertexBytes == fakegles::record().bufferBytes);
}

TEST_CASE("GlesRenderer: the areas a frame repairs share one vertex upload", "[render][gles-uploads]")
{
    const auto boxes = [](gui::DrawList& dl, std::uint32_t a, std::uint32_t b)
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
        dl.fill({40, 40, 200, 40}, a, 6);
        dl.text(140, 60, gui::Align::Centre, gui::TextStyleId::Label, 0xFFE8ECF2u, "LEFT");
        dl.fill({1000, 600, 200, 40}, b, 6);
        dl.text(1100, 620, gui::Align::Centre, gui::TextStyleId::Label, 0xFFE8ECF2u, "RIGHT");
        dl.text(640, 300, gui::Align::Centre, gui::TextStyleId::Label, 0xFFE8ECF2u, "BETWEEN");
    };
    constexpr std::uint32_t kGrey = 0xFF262B33u, kLit = 0xFF445566u;
    constexpr std::size_t kQuad = 4 * kVertexBytes;
    const auto change = [&](std::uint32_t a, std::uint32_t b)
    {
        Rig rig;
        gui::DrawList dl;
        boxes(dl, kGrey, kGrey);
        rig.render(dl);
        boxes(dl, a, b);
        return rig.render(dl).vertexBytes;
    };
    // Each area draws the background, its box and its own word, nothing of the others.
    CHECK(change(kLit, kGrey) == (2 + 4) * kQuad); // LEFT
    CHECK(change(kGrey, kLit) == (2 + 5) * kQuad); // RIGHT
    CHECK(change(kLit, kLit) == (4 + 9) * kQuad);
    CHECK(fakegles::record().scissors.size() == 2);
    CHECK(fakegles::record().bufferUploads == 1);
    CHECK(fakegles::record().bufferBytes == (4 + 9) * kQuad);
    CHECK(fakegles::record().imageAtDraw.size() == 2); // a draw for each area
    CHECK(fakegles::record().copies == 1);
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

TEST_CASE("GlesRenderer: the stored copy is made with the renderer, never by a frame", "[render][gles-uploads]")
{
    fakegles::record().reset();
    Rig rig;
    CHECK(fakegles::record().texturesMade == 3); // the atlas, the shared image texture, the stored copy
    CHECK(rig.renderer->describe().find(" stored-copy rgba8888") != std::string::npos);
    gui::DrawList dl;
    const auto scrolled = [&](int pixels)
    {
        frame(dl, nullptr);
        dl.text(40, 150, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                "An Analog Percussion rehearsal take.wav", 0, gui::TextClip {40, 250}, pixels, true);
        REQUIRE(dl.scrollingText());
    };
    for (int step = 0; step <= 4; ++step)
    {
        scrolled(step);
        const auto t = rig.render(dl);
        CHECK(t.textureAllocs == 0);
        CHECK(fakegles::record().texImageCalls == 0);
        CHECK(t.vertexBytes == fakegles::record().bufferBytes);
    }
}

TEST_CASE("GlesRenderer: the log says which stored copy the window gets, or why there is none",
          "[render][gles-uploads]")
{
    const auto describe = [](fakegles::Surface& surface)
    {
        std::string error;
        auto renderer = gui::makeGlesRenderer(surface, rendertest::atlas(0.625f), error);
        INFO(error);
        REQUIRE(renderer);
        return renderer->describe();
    };
    fakegles::Surface rgb565({800, 480});
    rgb565.table().getIntegerv = [](unsigned name, int* bits)
    { *bits = name == 0x0D53u ? 6 : 5; }; // GL_GREEN_BITS 6, red and blue 5: a 16-bit window like the unit's
    CHECK(describe(rgb565).find(" stored-copy rgb565") != std::string::npos);
    fakegles::Surface small({160, 96});
    CHECK(describe(small).find(" stored-copy off (the surface is not the canvas)") != std::string::npos);
    fakegles::Surface incomplete({800, 480});
    incomplete.table().checkFramebufferStatus = [](unsigned) -> unsigned { return 0x8CDD; }; // UNSUPPORTED
    fakegles::record().reset();
    CHECK(describe(incomplete).find(" stored-copy off (framebuffer incomplete)") != std::string::npos);
    CHECK(fakegles::record().texturesDeleted == fakegles::record().texturesMade); // the texture went back at once
}

TEST_CASE("GlesRenderer: a viewer's capture is one read, as 5:6:5 when that loses nothing", "[render][gles-uploads]")
{
    using Layout = gui::FrameCapture::Layout;
    constexpr unsigned kRgb = 0x1907, kRgba = 0x1908, kShort565 = 0x8363, kByte = 0x1401;
    gui::DrawList dl;
    frame(dl, nullptr);
    const auto check = [&](fakegles::Surface& surface, Layout layout, unsigned format, unsigned type, const char* log)
    {
        std::string error;
        auto renderer = gui::makeGlesRenderer(surface, rendertest::atlas(0.625f), error);
        INFO(error);
        REQUIRE(renderer);
        CHECK(renderer->describe().find(log) != std::string::npos);
        for (const bool drawn : {true, false}) // a drawn frame, then the same list: nothing to draw, the last frame
        {
            CAPTURE(drawn);
            fakegles::record().reset();
            gui::FrameTiming t;
            gui::FrameCapture out;
            REQUIRE(renderer->renderAndCapture(dl, t, out));
            CHECK((t.damagedPixels != 0) == drawn);
            CHECK(out.layout == layout);
            CHECK(out.width == 800);
            CHECK(out.height == 480);
            CHECK(out.words.size() == (layout == Layout::Rgb565BottomUp ? 800u * 480u / 2u : 800u * 480u));
            REQUIRE(fakegles::record().reads.size() == 1);
            CHECK(fakegles::record().reads[0] == std::pair {format, type});
        }
        fakegles::record().reset();
        gui::FrameCapture last;
        REQUIRE(renderer->captureLast(last));
        CHECK(last.layout == layout);
        CHECK(fakegles::record().reads.size() == 1);
    };
    // The unit: a 16-bit window whose driver prefers RGB 5:6:5 reads.
    fakegles::Surface unit({800, 480});
    unit.table().getIntegerv = [](unsigned name, int* value)
    { *value = name == 0x0D53u ? 6 : name == 0x8B9Bu ? 0x1907 : name == 0x8B9Au ? 0x8363 : 5; };
    check(unit, Layout::Rgb565BottomUp, kRgb, kShort565, " capture rgb565");
    // A 16-bit window whose driver prefers another format, and a 24-bit window offering 5:6:5 (it would lose colour).
    fakegles::Surface other({800, 480});
    other.table().getIntegerv = [](unsigned name, int* value) { *value = name == 0x0D53u ? 6 : 5; };
    check(other, Layout::Rgba8888BottomUp, kRgba, kByte, " capture rgba8888");
    fakegles::Surface wide({800, 480});
    wide.table().getIntegerv = [](unsigned name, int* value)
    { *value = name == 0x8B9Bu ? 0x1907 : name == 0x8B9Au ? 0x8363 : 8; };
    check(wide, Layout::Rgba8888BottomUp, kRgba, kByte, " capture rgba8888");
}

TEST_CASE("GlesRenderer: a viewer's capture re-reads only the bands drawn since its last fill, after it is shown",
          "[render][gles-uploads]")
{
    // The unit's driver: a 16-bit window and stored copy that both prefer 5:6:5 reads.
    fakegles::Surface unit({800, 480});
    unit.table().getIntegerv = [](unsigned name, int* value)
    { *value = name == 0x0D53u ? 6 : name == 0x8B9Bu ? 0x1907 : name == 0x8B9Au ? 0x8363 : 5; };
    std::string error;
    auto renderer = gui::makeGlesRenderer(unit, rendertest::atlas(0.625f), error);
    INFO(error);
    REQUIRE(renderer);
    CHECK(renderer->describe().find(" capture rgb565 after-show") != std::string::npos);
    constexpr int kBand = gui::FrameCapture::kBand, kBands = 480 / kBand;
    gui::DrawList dl;
    // Two boxes far apart: the top one in bands 2-4, the bottom one in bands 23-25 (canvas rows x 0.625, plus
    // anti-aliasing).
    const auto boxes = [&](std::uint32_t top, std::uint32_t bottom)
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
        dl.fill({100, 64, 200, 40}, top);
        dl.fill({100, 600, 200, 40}, bottom);
    };
    const auto bandsOf = [](const gui::FrameCapture& c)
    {
        std::vector<int> bands;
        for (std::size_t k = 0; k < c.changed.size(); ++k)
            if (c.changed[k] != 0)
                bands.push_back(static_cast<int>(k));
        return bands;
    };
    // The reads match the bands marked new: one read per run of neighbouring bands, from the stored copy.
    const auto checkReads = [&](const gui::FrameCapture& c, int presents)
    {
        const auto bands = bandsOf(c);
        std::vector<fakegles::Record::Read> runs;
        for (std::size_t i = 0; i < bands.size(); ++i)
            if (i == 0 || bands[i] != bands[i - 1] + 1)
                runs.push_back({1, 480 - (bands[i] + 1) * kBand, kBand, presents});
            else
            {
                runs.back().y -= kBand;
                runs.back().height += kBand;
            }
        const auto& reads = fakegles::record().readAt;
        REQUIRE(reads.size() == runs.size());
        for (std::size_t i = 0; i < runs.size(); ++i)
        {
            CAPTURE(i);
            CHECK(reads[i].framebuffer != 0);
            CHECK(reads[i].y == runs[i].y); // the top run first; GL counts rows from the bottom
            CHECK(reads[i].height == runs[i].height);
            CHECK(reads[i].presents == presents);
        }
    };
    gui::FrameCapture out;
    const auto capture = [&](std::uint32_t top, std::uint32_t bottom)
    {
        boxes(top, bottom);
        fakegles::record().reset();
        gui::FrameTiming t;
        REQUIRE(renderer->renderAndCapture(dl, t, out));
        CHECK(out.layout == gui::FrameCapture::Layout::Rgb565BottomUp);
        checkReads(out, 1); // after the frame was presented
    };
    capture(0xFF262B33u, 0xFF262B33u);
    CHECK(bandsOf(out).size() == kBands); // the first capture is whole: one read of all 480 rows
    capture(0xFF262B33u, 0xFF262B33u);
    CHECK(bandsOf(out).empty()); // nothing drawn, nothing read
    capture(0xFF445566u, 0xFF262B33u);
    const auto top = bandsOf(out);
    CHECK(top == std::vector<int> {2, 3, 4});
    capture(0xFF445566u, 0xFF445566u);
    const auto bottom = bandsOf(out);
    CHECK(bottom == std::vector<int> {23, 24, 25});

    // Frames drawn while no one captured: the next capture reads what each of them drew, and nothing else.
    for (const auto colour : {0xFF778899u, 0xFF262B33u})
    {
        boxes(colour, 0xFF445566u);
        fakegles::record().reset();
        gui::FrameTiming t;
        REQUIRE(renderer->render(dl, t));
    }
    boxes(0xFF262B33u, 0xFF262B33u);
    fakegles::record().reset();
    gui::FrameTiming t;
    REQUIRE(renderer->render(dl, t));
    fakegles::record().reset();
    REQUIRE(renderer->captureLast(out));
    CHECK(bandsOf(out) == std::vector<int> {2, 3, 4, 23, 24, 25});
    checkReads(out, 0);
    fakegles::record().reset();
    REQUIRE(renderer->captureLast(out));
    CHECK(bandsOf(out).empty());
    CHECK(fakegles::record().readAt.empty());

    // Another buffer, or this one from another renderer, is read whole.
    gui::FrameCapture other;
    fakegles::record().reset();
    REQUIRE(renderer->captureLast(other));
    CHECK(bandsOf(other).size() == kBands);
    checkReads(other, 0);
    auto second = gui::makeGlesRenderer(unit, rendertest::atlas(0.625f), error);
    REQUIRE(second);
    REQUIRE(second->render(dl, t));
    fakegles::record().reset();
    REQUIRE(second->captureLast(out));
    CHECK(bandsOf(out).size() == kBands);
    checkReads(out, 0);

    // The window is read before the swap. After the first backdrop, only the rows of the moving name are read.
    gui::FrameCapture names;
    bool window = false;
    for (int step = 0; step <= 6; ++step)
    {
        CAPTURE(step);
        frame(dl, nullptr);
        dl.text(40, 150, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                "An Analog Percussion rehearsal take.wav", 0, gui::TextClip {40, 250}, step, true);
        fakegles::record().reset();
        REQUIRE(renderer->renderAndCapture(dl, t, names));
        const auto& reads = fakegles::record().readAt;
        REQUIRE(! reads.empty());
        const bool reused = window;
        window = reads[0].framebuffer == 0;
        if (window)
        {
            REQUIRE(reads.size() == 1);
            CHECK(reads[0].presents == 0);
            if (reused)
            {
                CHECK(reads[0].y > 0);
                CHECK(reads[0].height <= 4 * kBand);
                CHECK(bandsOf(names).size() <= 4);
            }
            else
                CHECK(bandsOf(names).size() == kBands);
        }
        else
            CHECK(reads[0].presents == 1);
    }
    REQUIRE(window); // the names went over the stored copy within a few frames
    CHECK(bandsOf(names).size() < kBands);
    gui::FrameCapture late;
    fakegles::record().reset();
    REQUIRE(renderer->captureLast(late));
    CHECK(bandsOf(late).size() == kBands);
    REQUIRE(fakegles::record().readAt.size() == 1);
    CHECK(fakegles::record().readAt.front().framebuffer == 0);
    CHECK(fakegles::record().readAt.front().height == 480);
}

TEST_CASE("GlesRenderer: a 565 window can read changed bands when its stored copy cannot", "[render][gles-uploads]")
{
    fakegles::Surface unit({800, 480});
    unit.table().getIntegerv = [](unsigned name, int* value)
    {
        const bool window = fakegles::bindings().framebuffer == 0;
        if (name == 0x8B9Bu)
            *value = window ? 0x1907 : 0x1908; // RGB window, RGBA stored copy
        else if (name == 0x8B9Au)
            *value = window ? 0x8363 : 0x1401;
        else
            *value = name == 0x0D53u ? 6 : 5;
    };
    std::string error;
    auto renderer = gui::makeGlesRenderer(unit, rendertest::atlas(0.625f), error);
    REQUIRE(renderer);
    REQUIRE(renderer->describe().find(" capture rgb565 before-swap") != std::string::npos);
    gui::DrawList dl;
    gui::FrameCapture out;
    gui::FrameTiming timing;
    for (const auto colour : {0xFF222222u, 0xFF334455u})
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
        dl.fill({100, 64, 200, 40}, colour);
        fakegles::record().reset();
        REQUIRE(renderer->renderAndCapture(dl, timing, out));
        const auto& reads = fakegles::record().readAt;
        REQUIRE(reads.size() == 1);
        CHECK(reads[0].framebuffer == 0);
        CHECK(reads[0].presents == 0);
        CHECK(reads[0].height == (colour == 0xFF222222u ? 480 : 3 * gui::FrameCapture::kBand));
    }
}

TEST_CASE("GlesRenderer: without a stored copy every drawn frame goes to the window whole", "[render][gles-uploads]")
{
    fakegles::Surface surface({800, 480});
    surface.table().checkFramebufferStatus = [](unsigned) -> unsigned { return 0x8CDD; };
    std::string error;
    auto renderer = gui::makeGlesRenderer(surface, rendertest::atlas(0.625f), error);
    REQUIRE(renderer);
    gui::DrawList dl;
    for (const auto box : {0xFF262B33u, 0xFF445566u, 0xFF778899u})
    {
        frame(dl, nullptr, box);
        fakegles::record().reset();
        gui::FrameTiming t;
        REQUIRE(renderer->render(dl, t));
        CHECK(t.damagedPixels == 800L * 480);
        CHECK(fakegles::record().copies == 0);
        CHECK(std::ranges::all_of(fakegles::record().framebufferAtDraw, [](unsigned fb) { return fb == 0; }));
    }
}

TEST_CASE("GlesRenderer: a screen without scrolling names repairs what changed in the stored copy",
          "[render][gles-uploads]")
{
    Rig rig;
    gui::DrawList dl;
    const auto intoStoredCopy = []
    {
        const auto& at = fakegles::record().framebufferAtDraw;
        return ! at.empty() && std::ranges::all_of(at, [](unsigned fb) { return fb != 0; });
    };
    frame(dl, nullptr);
    REQUIRE(! dl.scrollingText());
    const auto first = rig.render(dl); // whole, into the stored copy, which is then copied to the window
    CHECK(first.damagedPixels == 800L * 480);
    CHECK(intoStoredCopy());
    CHECK(fakegles::record().copies == 1);

    frame(dl, nullptr, 0xFF445566u);
    const auto box = rig.render(dl);
    CHECK(box.damagedPixels > 0);
    CHECK(box.damagedPixels < 800L * 480 / 40); // the 125 x 25 px box and its margin
    CHECK(intoStoredCopy());
    CHECK(fakegles::record().copies == 1);
    CHECK(rig.surface.presents() == 2);
}

TEST_CASE("GlesRenderer: the display is told what changed, although all of the window is copied",
          "[render][gles-uploads]")
{
    Rig rig;
    gui::DrawList dl;
    const auto& told = rig.surface.damage();
    const auto everything = [&]
    { return told.empty() || (told.size() == 1 && told[0].width == 800 && told[0].height == 480); };
    // Everything told is in these rows, and it reaches from the first to the last of them, give or take a few.
    const auto rows = [&](int top, int bottom)
    {
        REQUIRE_FALSE(told.empty());
        int first = 480, last = 0;
        for (const auto& r : told)
        {
            first = std::min(first, r.y);
            last = std::max(last, r.y + r.height);
        }
        CHECK(first <= top);
        CHECK(first >= top - 4);
        CHECK(last >= bottom);
        CHECK(last <= bottom + 4);
    };
    std::uint32_t small = 0xFF445566u, large = 0xFF101010u, ground = 0xFF0B0D10u;
    int offset = 0;
    bool name = false;
    const auto show = [&]
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, ground);
        dl.fill({0, 256, 1280, 480}, large); // rows 160 to 460
        dl.fill({600, 32, 200, 40}, small);  // 20 to 45
        if (name)
            dl.text(40, 150, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                    "An Analog Percussion rehearsal take.wav", 0, gui::TextClip {40, 250}, offset, true);
        const auto presents = rig.surface.presents();
        rig.render(dl);
        REQUIRE(rig.surface.presents() == presents + 1);
        REQUIRE(fakegles::record().copies == 1);
    };
    show(); // the first one: everything
    CHECK(everything());
    small = 0xFF556677u;
    show();
    rows(20, 45);
    large = 0xFF202020u; // most of the screen, so that all of it is redrawn
    show();
    rows(160, 460);
    large = 0xFF303030u;
    small = 0xFF667788u;
    show();
    rows(20, 460);
    ground = 0xFF0B0D11u;
    show();
    CHECK(everything());

    // A name that scrolls: first redrawn with what is under it, then drawn over it.
    name = true;
    show();
    int top = 480, bottom = 0;
    for (const auto& r : told)
    {
        top = std::min(top, r.y);
        bottom = std::max(bottom, r.y + r.height);
    }
    CHECK(top > 60);
    CHECK(bottom < 130);
    for (offset = 1; offset < 40; ++offset)
    {
        show();
        REQUIRE_FALSE(told.empty());
        for (const auto& r : told)
        {
            CHECK(r.y >= top - 1);
            CHECK(r.y + r.height <= bottom + 1);
        }
    }
    small = 0xFF778899u; // both
    ++offset;
    show();
    REQUIRE_FALSE(told.empty());
    CHECK(std::ranges::any_of(told, [](const hal::Rect& r) { return r.y <= 20 && r.y + r.height >= 45; }));
    CHECK(std::ranges::any_of(told, [&](const hal::Rect& r) { return r.y > 60 && r.y + r.height <= bottom + 1; }));
    large = 0xFF404040u; // and where the copy without the name is given up, everything
    ++offset;
    show();
    CHECK(everything());

    rig.renderer->invalidate();
    show();
    CHECK(everything());
}

TEST_CASE("GlesRenderer: a new ground reaches the edges beside the canvas, and the display is told",
          "[render][gles-uploads]")
{
    fakegles::Surface window({800, 600}); // 60 rows above the canvas and 60 below
    std::string error;
    auto renderer = gui::makeGlesRenderer(window, rendertest::atlas(0.625f), error);
    INFO(error);
    REQUIRE(renderer);
    gui::DrawList dl;
    const auto show = [&](std::uint32_t ground, std::uint32_t box)
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, ground);
        dl.fill({600, 32, 200, 40}, box);
        gui::FrameTiming t;
        REQUIRE(renderer->render(dl, t));
    };
    show(0xFF0B0D10u, 0xFF445566u);
    show(0xFF0B0D10u, 0xFF556677u);
    REQUIRE(window.damage().size() == 1);
    CHECK(window.damage()[0].y > 60);
    show(0xFF0B0D11u, 0xFF556677u);
    CHECK(window.damage().empty());
}

TEST_CASE("GlesRenderer: whole frames go through the stored copy too; after frames without it, the next is whole",
          "[render][gles-uploads]")
{
    Rig rig;
    gui::DrawList dl;
    const auto into = [](bool storedCopy)
    {
        const auto& at = fakegles::record().framebufferAtDraw;
        return ! at.empty() && std::ranges::all_of(at, [&](unsigned fb) { return (fb != 0) == storedCopy; });
    };
    frame(dl, nullptr);
    for (int i = 0; i < 3; ++i) // whole frames in a row: each into the stored copy, then copied
    {
        rig.renderer->invalidate();
        CHECK(rig.render(dl).damagedPixels == 800L * 480);
        CHECK(into(true));
        CHECK(fakegles::record().copies == 1);
    }
    frame(dl, nullptr, 0xFF445566u);
    CHECK(rig.render(dl).damagedPixels < 800L * 480 / 40);
    CHECK(into(true));

    rig.renderer->setDamageTracking(false); // every frame whole, straight to the window: the stored copy falls behind
    for (const auto box : {0xFF778899u, 0xFF262B33u})
    {
        frame(dl, nullptr, box);
        CHECK(rig.render(dl).damagedPixels == 800L * 480);
        CHECK(into(false));
        CHECK(fakegles::record().copies == 0);
    }
    rig.renderer->setDamageTracking(true);
    frame(dl, nullptr, 0xFF445566u); // a partial change, but the stored copy is stale: drawn whole first
    CHECK(rig.render(dl).damagedPixels == 800L * 480);
    CHECK(into(true));
    CHECK(fakegles::record().copies == 1);
    frame(dl, nullptr, 0xFF778899u); // current again: repaired
    CHECK(rig.render(dl).damagedPixels < 800L * 480 / 40);
    CHECK(into(true));
}

TEST_CASE("GlesRenderer: persistent images keep textures of their own, uploaded once", "[render][gles-uploads]")
{
    Rig rig;
    const Art flare(400, 240, 0xFF203040u), wash(48, 48, 0x80FFFFFFu);
    gui::DrawList dl;
    artFrame(dl, {&flare.image, &wash.image, &flare.image});
    const auto first = rig.render(dl);
    CHECK(first.textureBytes == flare.bytes() + wash.bytes());
    CHECK(first.textureAllocs == 2);
    CHECK(fakegles::record().texturesMade == 2);
    const auto drawn = fakegles::record().imageAtDraw; // the fills (one draw), then the three images
    REQUIRE(drawn.size() == 4);
    const unsigned shared = drawn[0]; // the fills: unit 1 still holds the shared texture
    CHECK(drawn[1] != shared);
    CHECK(drawn[2] != shared);
    CHECK(drawn[1] != drawn[2]);
    CHECK(drawn[3] == drawn[1]); // the flare again: its own texture

    rig.renderer->invalidate(); // a full redraw: every image already in its texture
    const auto again = rig.render(dl);
    CHECK(again.textureBytes == 0);
    CHECK(again.textureAllocs == 0);
    CHECK(fakegles::record().texturesMade == 0);
    const auto redrawn = fakegles::record().imageAtDraw; // the fills sample nothing: whatever unit 1 still holds
    REQUIRE(redrawn.size() == drawn.size());
    CHECK(std::vector<unsigned>(redrawn.begin() + 1, redrawn.end()) ==
          std::vector<unsigned>(drawn.begin() + 1, drawn.end()));
}

TEST_CASE("GlesRenderer: a plug-in screen keeps its dirty-rectangle uploads beside persistent art",
          "[render][gles-uploads]")
{
    Rig rig;
    const Art flare(400, 240, 0xFF203040u), wash(48, 48, 0x80FFFFFFu);
    Canvas c;
    gui::DrawList dl;
    artFrame(dl, {&flare.image, &c.image, &wash.image});
    const auto first = rig.render(dl);
    CHECK(first.textureBytes == flare.bytes() + wash.bytes() + std::size_t {kW} * kH * 4);
    c.touch({100, 40, 10, 20});
    artFrame(dl, {&flare.image, &c.image, &wash.image});
    const auto t = rig.render(dl);
    CHECK(t.textureBytes == 10 * 20 * 4);
    CHECK(t.textureAllocs == 0);
}

TEST_CASE("GlesRenderer: past eight persistent images, the least recently drawn texture is replaced",
          "[render][gles-uploads]")
{
    Rig rig;
    rig.renderer->setDamageTracking(false); // whole frames: every image of a frame is drawn, in order
    std::vector<Art> art;
    art.reserve(9);
    for (std::uint32_t i = 0; i < 9; ++i)
        art.emplace_back(32, 32, 0xFF000000u | (i * 0x1F1F1Fu));
    const std::size_t one = art[0].bytes();
    gui::DrawList dl;
    artFrame(dl, {&art[0].image, &art[1].image, &art[2].image, &art[3].image, &art[4].image, &art[5].image,
                  &art[6].image, &art[7].image});
    const auto first = rig.render(dl);
    CHECK(first.textureBytes == 8 * one);
    CHECK(fakegles::record().texturesMade == 8);

    // art[0] drawn again first: the ninth image takes the texture drawn longest ago, art[1]'s, not art[0]'s.
    artFrame(dl, {&art[0].image, &art[8].image});
    const auto second = rig.render(dl);
    CHECK(second.textureBytes == one);
    CHECK(second.textureAllocs == 0); // same size: the texture's storage is reused
    CHECK(fakegles::record().texturesMade == 0);

    artFrame(dl, {&art[0].image, &art[2].image, &art[3].image, &art[4].image, &art[5].image, &art[6].image,
                  &art[7].image, &art[8].image});
    const auto third = rig.render(dl);
    CHECK(third.textureBytes == 0);
    CHECK(fakegles::record().texturesDeleted == 0);

    artFrame(dl, {&art[1].image}); // replaced above: whole again
    CHECK(rig.render(dl).textureBytes == one);
}

TEST_CASE("GlesRenderer: deleting the renderer deletes every texture it made", "[render][gles-uploads]")
{
    fakegles::Surface surface({800, 480});
    fakegles::record().reset();
    {
        std::string error;
        auto renderer = gui::makeGlesRenderer(surface, rendertest::atlas(0.625f), error);
        REQUIRE(renderer);
        const Art flare(400, 240, 0xFF203040u), wash(48, 48, 0x80FFFFFFu);
        Canvas c;
        gui::DrawList dl;
        artFrame(dl, {&flare.image, &c.image, &wash.image});
        gui::FrameTiming t;
        REQUIRE(renderer->render(dl, t));
        CHECK(fakegles::record().texturesMade == 5); // the atlas, the shared texture, the stored copy, two of art
    }
    CHECK(fakegles::record().texturesDeleted == fakegles::record().texturesMade);
}

TEST_CASE("GlesRenderer: more persistent images in one frame than textures: the eight drawn first stay",
          "[render][gles-uploads]")
{
    Rig rig;
    std::vector<Art> art;
    art.reserve(10);
    for (std::uint32_t i = 0; i < 10; ++i)
        art.emplace_back(32, 32, 0xFF000000u | (i * 0x1F1F1Fu));
    const std::size_t one = art[0].bytes();
    gui::DrawList dl;
    artFrame(dl, {&art[0].image, &art[1].image, &art[2].image, &art[3].image, &art[4].image, &art[5].image,
                  &art[6].image, &art[7].image, &art[8].image, &art[9].image});
    const auto first = rig.render(dl);
    CHECK(first.textureBytes == 10 * one);
    CHECK(fakegles::record().texturesMade == 8);
    const auto drawn = fakegles::record().imageAtDraw; // the fills (one draw), then the ten images
    REQUIRE(drawn.size() == 11);
    const unsigned shared = drawn[0];
    CHECK(drawn[9] == shared); // the ninth and tenth: the shared texture, not one an earlier image of the frame holds
    CHECK(drawn[10] == shared);

    // The same frame again: the first eight from their textures, only the two past them uploaded.
    rig.renderer->invalidate();
    const auto again = rig.render(dl);
    CHECK(again.textureBytes == 2 * one);
    CHECK(again.textureAllocs == 0);
    CHECK(fakegles::record().texturesMade == 0);
    CHECK(fakegles::record().imageAtDraw == drawn);
}

TEST_CASE("GlesRenderer: a smooth ring shares the seam and changes phase without an upload", "[render][gles-uploads][deck]")
{
    Rig rig;
    Canvas c;
    c.image.turn = 195;
    c.image.phase = 0;
    gui::DrawList dl;
    dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
    dl.image({16, 152, (kW - 2) * 1.6f, 456}, c.image);
    REQUIRE(dl.commands().back().imageFilter == gui::ImageFilter::Linear);
    REQUIRE(rig.render(dl).textureBytes == std::size_t {kW} * kH * 4);
    c.image.phase = 64;
    const auto t = rig.render(dl);
    CHECK(t.textureBytes == 0);
    CHECK(t.textureAllocs == 0);
    const auto& v = fakegles::record().vertices;
    REQUIRE(v.size() == 12 * kVertexBytes);
    const auto corner = [&](std::size_t i) {
        std::array<float, 4> vertex;
        std::memcpy(vertex.data(), v.data() + (4 + i) * kVertexBytes, sizeof vertex);
        return vertex;
    };
    CHECK(corner(0)[2] * kW == Catch::Approx(195.25f).margin(0.001));
    CHECK(corner(1)[0] == Catch::Approx(10 + kW - 0.5f - 195.25f).margin(0.001));
    CHECK(corner(1)[0] == corner(4)[0]);
    CHECK(corner(1)[2] * kW == Catch::Approx(kW - 0.5f).margin(0.001));
    CHECK(corner(4)[2] * kW == Catch::Approx(0.5f).margin(0.001));
    CHECK(corner(5)[2] * kW == Catch::Approx(194.25f).margin(0.001));
}
