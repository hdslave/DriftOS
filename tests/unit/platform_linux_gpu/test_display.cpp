// The desktop window's surfaces, on a real X display. Skipped (passes without checks) when there is no display.
#include "base/os/Process.h"
#include "gui/render/GlesRenderer.h"
#include "gui/render/Renderer.h"
#include "platform/shared/linux/display/EglSurface.h"
#include "platform/shared/linux/display/X11Window.h"

#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

using namespace platform::shared;

namespace
{
std::unique_ptr<linux_x11::X11Window> openTestWindow(int width = 160, int height = 96)
{
    if (! base::os::environment("DISPLAY"))
        return nullptr;
    linux_x11::X11WindowOptions o;
    o.managed = true;
    o.width = width;
    o.height = height;
    o.title = "freesp16 test";
    auto w = linux_x11::X11Window::open(o);
    return w ? std::move(w.value()) : nullptr;
}
} // namespace

TEST_CASE("x11 soft surface presents")
{
    auto window = openTestWindow();
    if (! window)
        SKIP("no X display");
    auto surface = linux_x11::makeX11SoftSurface(*window);
    REQUIRE(surface.ok());
    auto* fb = surface.value()->backBuffer();
    REQUIRE(fb != nullptr);
    REQUIRE(fb->size == hal::Size {160, 96});
    static_cast<std::uint32_t*>(fb->pixels)[0] = 0x00FF0000u;
    surface.value()->present({});
}

TEST_CASE("egl surface clears and reads back through the GLES2 table")
{
    auto window = openTestWindow();
    if (! window)
        SKIP("no X display");
    auto surface = linux_gl::makeEglSurface(*window, linux_gl::kMesa);
    if (! surface)
        SKIP("no GLES2 driver: " + surface.error().detail);
    REQUIRE(std::string(linux_gl::loadedFlavour()) == "mesa");
    auto& s = *surface.value();
    REQUIRE(s.backend() == hal::RenderBackend::Gles2);
    REQUIRE(s.makeCurrent());
    const auto* gl = s.gles();
    REQUIRE(gl != nullptr);
    REQUIRE(gl->complete());
    gl->viewport(0, 0, 160, 96);
    gl->clearColor(1.0f, 0.5f, 0.0f, 1.0f);
    gl->clear(hal::gl::kColorBufferBit);
    std::uint8_t px[4] = {};
    gl->readPixels(10, 10, 1, 1, hal::gl::kRgba, hal::gl::kUnsignedByte, px);
    REQUIRE(gl->getError() == hal::gl::kNoError);
    REQUIRE(px[0] == 255);
    REQUIRE(int(px[1]) == Catch::Approx(128).margin(1));
    REQUIRE(px[2] == 0);
    s.present({});

    // A second flavour is refused in the same process.
    REQUIRE_FALSE(linux_gl::makeEglSurface(*window, linux_gl::kVivanteX11).ok());
}

// The GUI's GLES2 backend (gui/render/GlesRenderer) against the software rasteriser on the renderer contract's
// reference frame: the same picture within the snapshot metric (anti-aliasing differs at the last bit).
TEST_CASE("gles2 renderer matches the soft rasteriser")
{
    if (! base::os::environment("DISPLAY"))
        SKIP("no X display");
    linux_x11::X11WindowOptions o;
    o.managed = true;
    o.width = 800;
    o.height = 480;
    o.title = "freesp16 gles test";
    auto window = linux_x11::X11Window::open(o);
    if (! window)
        SKIP("no X window");
    auto surface = linux_gl::makeEglSurface(*window.value(), linux_gl::kMesa);
    if (! surface)
        SKIP("no GLES2 driver: " + surface.error().detail);
    auto& s = *surface.value();
    const int w = s.size().width, h = s.size().height;
    const auto& atlas = rendertest::atlas(0.625f);
    std::string error;
    auto gles = gui::makeGlesRenderer(s, atlas, error);
    INFO(error);
    REQUIRE(gles);
    REQUIRE(gles->name() == "gles2");
    REQUIRE(gles->width() == w);

    gui::DrawList dl;
    rendertest::referenceList(dl);
    gui::FrameTiming t;
    REQUIRE(gles->render(dl, t));
    REQUIRE(t.damagedPixels == static_cast<long>(w) * h);
    std::vector<std::uint32_t> a, b;
    REQUIRE(gles->readPixels(a));

    auto soft = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);
    REQUIRE(soft->render(dl, t));
    REQUIRE(soft->readPixels(b));
    const auto c = rendertest::compare(rendertest::rgbOnly(a), rendertest::rgbOnly(b), w, h);
    INFO("match " << c.match << " maxDiff " << c.maxDiff << " exact diffs " << c.exactDiffs);
    CHECK(c.match >= 0.995);

    // Nothing changed: neither drawn nor presented.
    REQUIRE(gles->render(dl, t));
    REQUIRE(t.damagedPixels == 0);
}

TEST_CASE("gles2 retained scrolling names match full frames through scene changes")
{
    const float scale = GENERATE(0.625f, 1.0f);
    const hal::Size size = scale == 1.0f ? hal::Size{1280, 768} : hal::Size{800, 480};
    auto window = openTestWindow(size.width, size.height);
    if (! window)
        SKIP("no X window");
    auto surface = linux_gl::makeEglSurface(*window, linux_gl::kMesa);
    if (! surface)
        SKIP("no GLES2 driver: " + surface.error().detail);
    auto& s = *surface.value();
    if (s.size() != size)
        SKIP("display did not provide the requested canvas size");
    const auto& atlas = rendertest::atlas(scale);
    std::string error;
    auto renderer = gui::makeGlesRenderer(s, atlas, error);
    INFO(error);
    REQUIRE(renderer);

    constexpr std::size_t frames = 12;
    std::vector<std::vector<std::uint32_t>> full(frames);
    gui::DrawList dl;
    const auto build = [&](std::size_t frame)
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xff182327u);
        dl.fill({30, 105, 220, 31}, frame == 6 ? 0xff9b6621u : 0xff624133u);
        if (frame >= 5 && frame < 8)
            dl.fill({1400, 1400, 10, 10}, 0xff00ff00u);
        // The insertion at frame five must skip presentation. The removal at frame eight includes a scroll step.
        const int offset = static_cast<int>(frame < 5 ? frame : frame - 1);
        dl.text(30, 120, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                "An Analog Percussion rehearsal take.wav", 0, {30, 250}, offset, true);
        if (frame >= 9)
            dl.fill({60, 112, 70, 20}, 0xaa2040ffu, 3); // a later overlay covers part of the name
    };
    renderer->setDamageTracking(false);
    for (std::size_t frame = 0; frame < frames; ++frame)
    {
        gui::FrameTiming timing;
        build(frame);
        REQUIRE(renderer->render(dl, timing));
        REQUIRE(renderer->readPixels(full[frame]));
    }

    renderer->setDamageTracking(true);
    renderer->invalidate();
    for (std::size_t frame = 0; frame < frames; ++frame)
    {
        CAPTURE(frame, scale);
        gui::FrameTiming timing;
        build(frame);
        REQUIRE(renderer->render(dl, timing));
        std::vector<std::uint32_t> retained;
        REQUIRE(renderer->readPixels(retained));
        REQUIRE(retained == full[frame]);
        if (frame == 5)
            CHECK(timing.damagedPixels == 0);
        if (frame == 6)
            CHECK(timing.damagedPixels < static_cast<long>(size.width) * size.height / 80);
    }
}
