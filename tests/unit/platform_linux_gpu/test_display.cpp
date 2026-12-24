// The desktop window's surfaces, on a real X display. Skipped (passes without checks) when there is no display.
#include "base/os/Process.h"
#include "gui/render/Damage.h"
#include "gui/render/GlesRenderer.h"
#include "gui/render/Renderer.h"
#include "gui/theme/ThemeArt.h"
#include "platform/shared/linux/display/EglSurface.h"
#include "platform/shared/linux/display/X11Window.h"

#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>
#include <vector>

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

long captureDifferences(const gui::FrameCapture& raw, const std::vector<std::uint32_t>& pixels)
{
    REQUIRE(raw.layout == gui::FrameCapture::Layout::Rgba8888BottomUp);
    const int w = raw.width, h = raw.height;
    REQUIRE(pixels.size() == static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    long count = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const auto* p = raw.bytes() + (static_cast<std::size_t>(h - 1 - y) * static_cast<std::size_t>(w) +
                                           static_cast<std::size_t>(x)) * 4;
            const auto rgb = static_cast<std::uint32_t>(p[0]) << 16 | static_cast<std::uint32_t>(p[1]) << 8 | p[2];
            count += rgb != (pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x)] & 0xFFFFFFu);
        }
    return count;
}

class GeometrySurface final : public hal::RenderSurface
{
public:
    GeometrySurface(hal::RenderSurface& surface, std::string_view path)
        : surface_(surface), api_(*surface.gles())
    {
        if (path == "indexed-client")
            api_.genBuffers = nullptr;
        if (path == "triangles")
            api_.drawElements = nullptr;
        if (path == "upload-error")
        {
            nativeUpload_ = api_.bufferSubData;
            api_.bufferSubData = [](unsigned target, std::ptrdiff_t, std::ptrdiff_t size, const void* vertices)
            {
                nativeUpload_(target, -1, size, vertices); // Mesa returns GL_INVALID_VALUE.
            };
        }
    }
    hal::RenderBackend backend() const noexcept override { return surface_.backend(); }
    hal::Size size() const noexcept override { return surface_.size(); }
    bool makeCurrent() noexcept override { return surface_.makeCurrent(); }
    const hal::Gles2Api* gles() const noexcept override { return &api_; }
    void present(std::span<const hal::Rect> damage) override { surface_.present(damage); }
private:
    hal::RenderSurface& surface_;
    hal::Gles2Api api_;
    static inline thread_local decltype(hal::Gles2Api::bufferSubData) nativeUpload_ = nullptr;
};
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
    std::vector<std::uint32_t> captured;
    REQUIRE(gles->renderAndRead(dl, t, captured));
    REQUIRE(t.damagedPixels == static_cast<long>(w) * h);
    std::vector<std::uint32_t> a, b;
    REQUIRE(gles->readPixels(a));
    CHECK(captured == a);

    auto soft = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);
    REQUIRE(soft->render(dl, t));
    REQUIRE(soft->readPixels(b));
    const auto c = rendertest::compare(rendertest::rgbOnly(a), rendertest::rgbOnly(b), w, h);
    INFO("match " << c.match << " maxDiff " << c.maxDiff << " exact diffs " << c.exactDiffs);
    CHECK(c.match >= 0.995);

    // Nothing changed. A viewer can still request the last presented image.
    captured.clear();
    REQUIRE(gles->renderAndRead(dl, t, captured));
    REQUIRE(t.damagedPixels == 0);
    CHECK(captured == a);

    // A viewer's capture is the same image as the driver reads it: RGBA bytes, bottom row first, on this window.
    gui::FrameCapture raw;
    REQUIRE(gles->renderAndCapture(dl, t, raw));
    REQUIRE(raw.width == w);
    REQUIRE(raw.height == h);
    REQUIRE(raw.layout == gui::FrameCapture::Layout::Rgba8888BottomUp);
    CHECK(captureDifferences(raw, a) == 0);
    CHECK(gles->describe().find(" capture rgba8888 after-show") != std::string::npos);

    // A small change: the same capture is read again only in the bands the frame drew, from the stored copy after the
    // frame was shown, and still holds the window's pixels.
    dl.fill({100, 100, 60, 30}, 0xFF20C040u);
    REQUIRE(gles->renderAndCapture(dl, t, raw));
    REQUIRE(t.damagedPixels > 0);
    REQUIRE(t.damagedPixels < static_cast<long>(w) * h);
    const auto fresh = std::count(raw.changed.begin(), raw.changed.end(), std::uint8_t {1});
    CHECK(fresh > 0);
    CHECK(fresh < raw.bands());
    REQUIRE(gles->readPixels(b));
    CHECK(b != a);
    CHECK(captureDifferences(raw, b) == 0);
    // Nothing drawn since: nothing read, the same pixels.
    REQUIRE(gles->captureLast(raw));
    CHECK(std::count(raw.changed.begin(), raw.changed.end(), std::uint8_t {1}) == 0);
    CHECK(captureDifferences(raw, b) == 0);
}

TEST_CASE("gles2 persistent images match the soft rasteriser across frames and texture reuse")
{
    auto window = openTestWindow(800, 480);
    if (! window)
        SKIP("no X window");
    auto surface = linux_gl::makeEglSurface(*window, linux_gl::kMesa);
    if (! surface)
        SKIP("no GLES2 driver: " + surface.error().detail);
    auto& s = *surface.value();
    if (s.size() != hal::Size {800, 480})
        SKIP("display did not provide the requested canvas size");
    const int w = 800, h = 480;
    const auto& atlas = rendertest::atlas(0.625f);
    std::string error;
    auto gles = gui::makeGlesRenderer(s, atlas, error);
    INFO(error);
    REQUIRE(gles);
    auto soft = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);

    // Ten persistent images, two more than the renderer keeps textures for, and a plug-in-style canvas between them.
    // Each image pixel lands on one surface pixel (40 x 30 px drawn into 64 x 48 lpx at 0.625), so a texture holding
    // the wrong image, or the wrong serial, changes pixels the comparison counts.
    constexpr int iw = 40, ih = 30;
    std::vector<std::vector<std::uint32_t>> art(10);
    std::vector<gui::Image> images(10);
    for (std::size_t i = 0; i < art.size(); ++i)
    {
        art[i].resize(static_cast<std::size_t>(iw) * ih);
        for (int y = 0; y < ih; ++y)
            for (int x = 0; x < iw; ++x)
                art[i][static_cast<std::size_t>(y) * iw + static_cast<std::size_t>(x)] =
                    0xFF000000u | static_cast<std::uint32_t>((x * 6 + static_cast<int>(i) * 23) & 0xFF) << 16 |
                    static_cast<std::uint32_t>((y * 8) & 0xFF) << 8 | static_cast<std::uint32_t>(i * 25);
        images[i] = {art[i].data(), iw, ih, iw, 1, {}, true};
    }
    std::vector<std::uint32_t> canvasPx(static_cast<std::size_t>(iw) * ih, 0xFF336699u);
    gui::Image canvas {canvasPx.data(), iw, ih, iw, 1, {}};
    gui::DrawList dl;
    std::array<std::size_t, 10> order {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}; // which image each place of the first row shows
    const auto build = [&]
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
        for (std::size_t i = 0; i < images.size(); ++i)
            dl.image({16.0f + 80.0f * static_cast<float>(i), 96, 64, 48}, images[order[i]]);
        dl.image({16, 240, 64, 48}, canvas);
        dl.image({96, 240, 64, 48}, images[0]); // replaced in this frame by the ninth and tenth image: whole again
        dl.image({176, 240, 64, 48}, images[9]);
    };
    // Pixels inside the drawn images (one pixel in from each edge) that differ by more than 8 in a channel: a wrong
    // texture changes nearly all of an image's, which the whole-screen share above would not notice (0.3 % each).
    const auto imageDiffs = [&](const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b)
    {
        long diffs = 0;
        const auto inside = [&](int x0, int y0)
        {
            for (int y = y0 + 1; y < y0 + ih - 1; ++y)
                for (int x = x0 + 1; x < x0 + iw - 1; ++x)
                {
                    const auto pa = a[static_cast<std::size_t>(y * w + x)], pb = b[static_cast<std::size_t>(y * w + x)];
                    for (const int shift : {16, 8, 0})
                        if (std::abs(static_cast<int>((pa >> shift) & 255u) - static_cast<int>((pb >> shift) & 255u)) > 8)
                        {
                            ++diffs;
                            break;
                        }
                }
        };
        for (int i = 0; i < 10; ++i)
            inside(10 + 50 * i, 60); // the first row: 16 + 80 i lpx, 96 lpx
        for (const int x0 : {10, 60, 110})
            inside(x0, 150); // the second row: the canvas, image 0, image 9
        return diffs;
    };
    const auto matches = [&](const char* what)
    {
        INFO(what);
        gui::FrameTiming t;
        std::vector<std::uint32_t> a, b;
        REQUIRE(gles->render(dl, t));
        REQUIRE(gles->readPixels(a));
        REQUIRE(soft->render(dl, t));
        REQUIRE(soft->readPixels(b));
        const auto c = rendertest::compare(rendertest::rgbOnly(a), rendertest::rgbOnly(b), w, h);
        INFO("match " << c.match << " maxDiff " << c.maxDiff << " exact diffs " << c.exactDiffs);
        CHECK(c.match >= 0.995);
        CHECK(imageDiffs(a, b) == 0);
    };
    build();
    matches("first frame: every image uploaded");
    gles->invalidate();
    soft->invalidate();
    matches("full redraw: the textures as the last frame left them");
    canvasPx.assign(canvasPx.size(), 0xFFCC8844u);
    ++canvas.serial;
    std::swap(order[1], order[2]); // two kept images change places (the damage follows each Image by address)
    build();
    matches("the canvas changed, two images moved");
}

TEST_CASE("gles2 DRIFTOS's art draws the same from its own textures as when first uploaded")
{
    auto window = openTestWindow(800, 480);
    if (! window)
        SKIP("no X window");
    auto surface = linux_gl::makeEglSurface(*window, linux_gl::kMesa);
    if (! surface)
        SKIP("no GLES2 driver: " + surface.error().detail);
    auto& s = *surface.value();
    if (s.size() != hal::Size {800, 480})
        SKIP("display did not provide the requested canvas size");
    const int w = 800, h = 480;
    const auto& atlas = rendertest::atlas(0.625f);
    std::string error;
    auto gles = gui::makeGlesRenderer(s, atlas, error);
    INFO(error);
    REQUIRE(gles);
    auto soft = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);

    // The backdrop, the knob wash and selection prints of three sizes (as HOME's pads and a menu row show them), with
    // a plug-in-style canvas between them on the shared texture.
    std::vector<std::uint32_t> canvasPx(static_cast<std::size_t>(120) * 80);
    for (std::size_t i = 0; i < canvasPx.size(); ++i)
        canvasPx[i] = 0xFF000000u | static_cast<std::uint32_t>(i * 2654435761u >> 8 & 0xFFFFFFu);
    gui::Image canvas {canvasPx.data(), 120, 80, 120, 1, {}};
    gui::DrawList dl;
    dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
    gui::theme::drawFlare(dl, {0, 0, 1280, 768});
    gui::theme::drawSelectionInk(dl, {16, 152, 148, 108}, 0xFF0B0D10u);
    dl.image({200, 160, 192, 128}, canvas);
    gui::theme::drawSelectionInk(dl, {420, 152, 300, 52}, 0xFF0B0D10u);
    gui::theme::drawSelectionInk(dl, {16, 280, 148, 108}, 0xFF0B0D10u); // the first size again: the same crop
    gui::theme::drawSelectionInk(dl, {760, 300, 220, 140}, 0x800B0D10u);
    gui::theme::drawKnobWash(dl, {0, 648, 1280, 120});
    std::size_t art = 0;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Image && c.image != nullptr && c.image->persistent)
            ++art;
    REQUIRE(art == 6);

    std::vector<std::uint32_t> first;
    for (int pass = 0; pass < 3; ++pass)
    {
        INFO("frame " << pass);
        gui::FrameTiming t;
        std::vector<std::uint32_t> a, b;
        gles->invalidate();
        soft->invalidate();
        REQUIRE(gles->render(dl, t));
        CHECK((pass == 0 ? t.textureBytes > 0 : t.textureBytes == 0));
        REQUIRE(gles->readPixels(a));
        REQUIRE(soft->render(dl, t));
        REQUIRE(soft->readPixels(b));
        const auto c = rendertest::compare(rendertest::rgbOnly(a), rendertest::rgbOnly(b), w, h);
        INFO("match " << c.match << " maxDiff " << c.maxDiff << " exact diffs " << c.exactDiffs);
        CHECK(c.match >= 0.995);
        if (pass == 0)
            first = a;
        else
            CHECK(a == first); // drawn from the kept textures: the same pixels as from the fresh upload
    }
}

TEST_CASE("gles2 indexed quads keep their order across index ranges and buffer rotations")
{
    const std::string_view path = GENERATE("indexed-vbo", "indexed-client", "triangles", "upload-error");
    auto window = openTestWindow(800, 480);
    if (! window)
        SKIP("no X window");
    auto surface = linux_gl::makeEglSurface(*window, linux_gl::kMesa);
    if (! surface)
        SKIP("no GLES2 driver: " + surface.error().detail);
    GeometrySurface s(*surface.value(), path);
    std::string error;
    auto renderer = gui::makeGlesRenderer(s, rendertest::atlas(0.625f), error);
    INFO(error);
    REQUIRE(renderer);
    if (path == "triangles")
        CHECK(renderer->describe().find("indexed-") == std::string::npos);
    else
        CHECK(renderer->describe().find(path == "upload-error" ? "indexed-vbo" : path) != std::string::npos);
    renderer->setDamageTracking(false);
    for (const auto colour : {0xff806040u, 0xff204060u, 0xff604020u, 0xff406080u})
    {
        gui::DrawList list;
        list.fill({0, 0, 1280, 768}, 0xff000000u);
        for (int i = 0; i < 4100; ++i)
            list.fill({0, 0, 4, 4}, 0xff404040u);
        list.fill({160, 160, 64, 64}, colour);
        gui::FrameTiming timing;
        REQUIRE(renderer->render(list, timing));
        if (path == "upload-error")
            CHECK(renderer->describe().find("indexed-client") != std::string::npos);
        std::vector<std::uint32_t> pixels;
        REQUIRE(renderer->readPixels(pixels));
        CHECK((pixels[110 * 800 + 110] & 0xffffffu) == (colour & 0xffffffu));
        CHECK(s.gles()->getError() == hal::gl::kNoError);
    }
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
    gui::FrameCapture raw;
    for (std::size_t frame = 0; frame < frames; ++frame)
    {
        CAPTURE(frame, scale);
        gui::FrameTiming timing;
        build(frame);
        REQUIRE(renderer->renderAndCapture(dl, timing, raw));
        CHECK(captureDifferences(raw, full[frame]) == 0);
        std::vector<std::uint32_t> retained;
        REQUIRE(renderer->readPixels(retained));
        REQUIRE(retained == full[frame]);
        if (frame == 5)
            CHECK(timing.damagedPixels == 0);
        if (frame == 6)
            CHECK(timing.damagedPixels < static_cast<long>(size.width) * size.height / 80);
    }
}

// Screens without scrolling names repair the stored screen too, and every frame must equal a whole redraw of the same
// stored screen, pixel for pixel: a box that changes (one), nothing changed (two), an image's dirty rectangle
// (three), a label (four), an overlay put up and taken down (five, six), an image's new serial (seven), three whole
// frames in a row (eight to ten), a repair after them (eleven, twelve), a new background (thirteen), a repair
// (fourteen), then a scrolling name that comes, is stored under and goes (fifteen to twenty), and a repair after it
// (twenty-one). Each frame is read as the window gets it, before the swap. The whole redraws are made through the
// stored screen as well: Mesa samples the scaled image here a texel row apart in its window and in a texture, which
// is not what this compares.
TEST_CASE("gles2 partial redraws without scrolling names match full frames")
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
    REQUIRE(renderer->describe().find(" stored-copy rgba8888") != std::string::npos);

    constexpr int imageW = 120, imageH = 80;
    std::vector<std::uint32_t> px(static_cast<std::size_t>(imageW) * imageH);
    std::vector<gui::ImageRect> dirty;
    gui::Image canvas {px.data(), imageW, imageH, imageW, 1, {}};
    int shown = -1;
    const auto showImage = [&](int version) // 0, then a patch (its dirty rectangle), then new pixels (a new serial)
    {
        if (version == shown)
            return;
        for (std::size_t i = 0; i < px.size(); ++i)
            px[i] = 0xFF000000u | static_cast<std::uint32_t>(i * 2654435761u >> 8 & 0xFFFFFFu);
        if (version >= 1)
            for (int y = 20; y < 30; ++y)
                for (int x = 10; x < 30; ++x)
                    px[static_cast<std::size_t>(y * imageW + x)] = 0xFFE0C040u;
        if (version >= 2)
            for (auto& p : px)
                p ^= 0x00303030u;
        if (version == 1 && shown == 0)
            dirty.assign(1, {10, 20, 20, 10});
        else
            dirty.clear();
        canvas.dirty = dirty;
        ++canvas.serial;
        shown = version;
    };

    constexpr std::size_t frames = 22;
    std::vector<std::vector<std::uint32_t>> full(frames);
    gui::DrawList dl;
    const auto build = [&](std::size_t f)
    {
        showImage(f >= 7 ? 2 : f >= 3 ? 1 : 0);
        dl.clear();
        dl.fill({0, 0, 1280, 768}, f >= 13 ? 0xff101820u : 0xff182327u);
        const std::uint32_t panel[] {0xff20303cu, 0xff2c2440u, 0xff40302cu, 0xff283c30u};
        dl.fill({0, 60, 1280, 640}, panel[f < 8 ? 0 : f > 10 ? 3 : f - 7], 12);
        const bool lit = f == 1 || f == 2 || f == 11 || f == 14 || f == 21;
        dl.fill({30, 105, 220, 31}, lit ? 0xff9b6621u : f == 12 || f == 20 ? 0xff3b8f5au : 0xff624133u);
        dl.image({300, 200, 240, 160}, canvas);
        dl.text(640, 600, gui::Align::Centre, gui::TextStyleId::Label, 0xffe8edf7u, f >= 4 ? "PATTERN 2" : "PATTERN 1");
        if (f == 5)
            dl.fill({500, 300, 400, 200}, 0xaa2040ffu, 8); // an overlay over the image and the label
        if (f >= 15 && f < 20)
            dl.text(30, 480, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                    "An Analog Percussion rehearsal take.wav", 0, {30, 250}, static_cast<int>(f - 15), true);
    };
    for (std::size_t f = 0; f < frames; ++f)
    {
        gui::FrameTiming timing;
        build(f);
        renderer->invalidate();
        REQUIRE(renderer->renderAndRead(dl, timing, full[f])); // the frame as presented
        REQUIRE(timing.damagedPixels == static_cast<long>(size.width) * size.height);
    }

    renderer->invalidate();
    shown = -1; // the image starts over at a new serial
    const long screen = static_cast<long>(size.width) * size.height;
    for (std::size_t f = 0; f < frames; ++f)
    {
        CAPTURE(f, scale);
        gui::FrameTiming timing;
        build(f);
        std::vector<std::uint32_t> retained;
        REQUIRE(renderer->renderAndRead(dl, timing, retained)); // what goes to the window, not the stored copy
        REQUIRE(retained.size() == full[f].size());
        long differing = 0; // exact: the same commands on the same pixels
        for (std::size_t i = 0; i < retained.size(); ++i)
            differing += retained[i] != full[f][i] ? 1 : 0;
        CHECK(differing == 0);
        if (f == 1 || f == 3 || f == 4 || f == 7 || f == 11 || f == 12 || f == 14 || f == 21)
            CHECK(timing.damagedPixels > 0);
        if (f == 1 || f == 3 || f == 11 || f == 12 || f == 14 || f == 21)
            CHECK(timing.damagedPixels < screen / 40);
        if (f == 2)
            CHECK(timing.damagedPixels == 0);
        if (f == 0 || (f >= 8 && f <= 10) || f == 13)
            CHECK(timing.damagedPixels == screen);
    }
}

// Many fills as one command (DrawList::Together) have quads of their own, with no margin where an edge lies between two
// pixels: the driver has to draw every pixel that it draws for the fills one by one, as strong, but for the last bit
// of a weight that it works out along another quad. (None of these fills lies over another: there, two last bits could
// add up.) Where only a part is redrawn, not even that may differ.
TEST_CASE("gles2 fills drawn together match fills one by one")
{
    const std::string path = GENERATE("buffered", "indexed-client", "triangles");
    const float scale = GENERATE(0.625f, 1.0f);
    CAPTURE(path, scale);
    const hal::Size size = scale == 1.0f ? hal::Size {1280, 768} : hal::Size {800, 480};
    auto window = openTestWindow(size.width, size.height);
    if (! window)
        SKIP("no X window");
    auto surface = linux_gl::makeEglSurface(*window, linux_gl::kMesa);
    if (! surface)
        SKIP("no GLES2 driver: " + surface.error().detail);
    if (surface.value()->size() != size)
        SKIP("display did not provide the requested canvas size");
    GeometrySurface s(*surface.value(), path);
    std::string error;
    auto renderer = gui::makeGlesRenderer(s, rendertest::atlas(scale), error);
    INFO(error);
    REQUIRE(renderer);

    const float px = 1.0f / scale;
    gui::DrawList dl;
    const auto build = [&](int f, bool together)
    {
        std::uint32_t seed = 77u + static_cast<std::uint32_t>(f / 3); // the curve moves every third frame
        const auto part = [&seed](float most)
        {
            seed = seed * 1664525u + 1013904223u;
            return most * static_cast<float>(seed >> 16) / 65536.0f;
        };
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xff0b0d10u);
        dl.fill({96, 328, 1100, px}, 0x38ffffffu);
        {
            std::optional<gui::DrawList::Together> one;
            if (together)
                one.emplace(dl);
            for (int c = 0; c < 600; ++c) // a curve: columns of the screen, some see-through
            {
                const float top = 180 + part(140), high = part(c % 11 == 0 ? 150 : 7);
                dl.fill({96 + px * static_cast<float>(c), top, px, high}, c % 5 == 0 ? 0x80ff9e40u : 0xffff9e40u);
            }
            for (int i = 0; i < 80; ++i) // and below it anywhere in a cell each, with edges between the pixels
            {
                const float x = 79.0f * static_cast<float>(i % 16) + part(20);
                const float y = 480 + 57.0f * static_cast<float>(i / 16) + part(24), w = part(55);
                dl.fill({x, y, w, part(30)}, 0xa0408060u + static_cast<std::uint32_t>(i));
            }
        }
        dl.fill({150 + 90.0f * static_cast<float>(f), 250, 40, 60}, 0x8040a0ffu, 6); // something else over it
    };
    struct Difference
    {
        int most = 0; // of a channel
        long pixels = 0, first = -1;
    };
    const auto between = [](const std::vector<std::uint32_t>& x, const std::vector<std::uint32_t>& y)
    {
        Difference d;
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            int most = 0;
            for (const int shift : {16, 8, 0})
                most = std::max(most, std::abs(static_cast<int>(x[i] >> shift & 255u) -
                                               static_cast<int>(y[i] >> shift & 255u)));
            if (most > 0 && d.pixels++ == 0)
                d.first = static_cast<long>(i);
            d.most = std::max(d.most, most);
        }
        return d;
    };
    auto soft = gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(scale)),
                                     gui::makeMemoryPresenter(size.width, size.height), &rendertest::atlas(scale));
    constexpr int frames = 9;
    std::vector<std::vector<std::uint32_t>> together(frames);
    std::vector<std::uint32_t> single, exact, redrawn;
    gui::FrameTiming t;
    for (int f = 0; f < frames; ++f)
    {
        CAPTURE(f);
        auto& joined = together[static_cast<std::size_t>(f)];
        build(f, true);
        renderer->invalidate();
        REQUIRE(renderer->renderAndRead(dl, t, joined));
        build(f, false);
        renderer->invalidate();
        REQUIRE(renderer->renderAndRead(dl, t, single));
        soft->invalidate();
        REQUIRE(soft->render(dl, t));
        REQUIRE(soft->readPixels(exact));
        REQUIRE((joined.size() == single.size() && joined.size() == exact.size()));
        const auto d = between(joined, single), j = between(joined, exact), o = between(single, exact);
        INFO("joined and single: " << d.most << " in " << d.pixels << " pixels, the first at " << d.first % size.width
                                   << ", " << d.first / size.width);
        INFO("joined and soft: " << j.most << " in " << j.pixels << "; single and soft: " << o.most << " in "
                                 << o.pixels);
        CHECK(d.most <= 1);
        CHECK(d.pixels < 100);
        CHECK(j.most <= o.most);
    }
    renderer->invalidate();
    for (int f = 0; f < frames; ++f)
    {
        CAPTURE(f);
        build(f, true);
        REQUIRE(renderer->renderAndRead(dl, t, redrawn));
        CHECK(between(redrawn, together[static_cast<std::size_t>(f)]).pixels == 0);
        if (f % 3 != 0)
            CHECK(t.damagedPixels < static_cast<long>(size.width) * size.height / 20);
    }
}

// A selected tile's outline is drawn after the tile's name and around it. The renderer must still keep the name on
// top of its stored screen and redraw the name alone while it scrolls (gui::marqueesOnTop), pixel for pixel as a
// full redraw. The stored screen is repaired when the tile's face changes under the name (frame nine) and when the
// outline changes colour (twelve), given up while the outline stands across the name (fourteen, fifteen), and stored
// again three steady frames after the outline is back around it.
TEST_CASE("gles2 a scrolling name inside an outline is redrawn alone over the stored screen")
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

    constexpr std::size_t frames = 22;
    std::vector<std::vector<std::uint32_t>> full(frames);
    gui::DrawList dl;
    const auto build = [&](std::size_t frame)
    {
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xff182327u);
        dl.fill({24, 90, 260, 100}, frame >= 9 ? 0xff9b6621u : 0xff303840u, 8);
        dl.text(40, 150, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                "An Analog Percussion rehearsal take.wav", 0, {40, 250}, static_cast<int>(frame), true);
        const bool across = frame == 14 || frame == 15;
        dl.stroke({across ? 120.0f : 24.8f, 90.8f, 258.4f, 98.4f}, frame >= 12 ? 0xff72c8ffu : 0xffff7e72u, 1.6f, 8);
    };
    renderer->setDamageTracking(false);
    for (std::size_t frame = 0; frame < frames; ++frame)
    {
        gui::FrameTiming timing;
        build(frame);
        REQUIRE(renderer->render(dl, timing));
        REQUIRE(renderer->readPixels(full[frame]));
    }

    // The name's ink alone: what a frame that redraws only the name reports.
    gui::FrameDiff diff(&atlas);
    gui::DamageTracker damage;
    build(0);
    diff.diff(dl, damage);
    std::size_t index = 0;
    long nameAlone = 0;
    REQUIRE(gui::marqueesOnTop(dl, diff.commandBounds(), scale, {&index, 1}, nameAlone) == 1);
    REQUIRE(nameAlone > 0);

    renderer->setDamageTracking(true);
    renderer->invalidate();
    gui::FrameCapture raw;
    for (std::size_t frame = 0; frame < frames; ++frame)
    {
        CAPTURE(frame, scale);
        gui::FrameTiming timing;
        build(frame);
        REQUIRE(renderer->renderAndCapture(dl, timing, raw));
        CHECK(captureDifferences(raw, full[frame]) == 0);
        std::vector<std::uint32_t> retained;
        REQUIRE(renderer->readPixels(retained));
        REQUIRE(retained == full[frame]);
        // Stored at frame three and again at nineteen; from the next frame on the name alone, but for the two
        // frames that repair the stored screen. Across the name there is no stored screen without names.
        const bool alone = (frame >= 4 && frame <= 13 && frame != 9 && frame != 12) || frame >= 20;
        if (alone)
            CHECK(timing.damagedPixels == nameAlone);
        if (frame == 9 || frame == 12 || frame == 14)
            CHECK(timing.damagedPixels > nameAlone);
        if (frame >= 15 && frame <= 19)
            CHECK(timing.damagedPixels != nameAlone);
    }

    // The same through the stored screen with outlines as near the name as marqueesOnTop lets them be: the three
    // nearest of the cases the next test draws alone. The full frames go through the stored screen here too (a
    // forced full redraw each): a hairline outline between pixel rows can come out a few colour steps apart in the
    // window and in the texture (seen on Mesa's software driver, on a full frame), which is not this test's matter.
    std::array<int, 3> nearest{-1, -1, -1};
    std::array<float, 3> gaps{1e9f, 1e9f, 1e9f};
    for (int n = 0; n < 600; ++n)
    {
        const auto o = rendertest::outlinedName(atlas, scale, n);
        if (! o.onTop)
            continue;
        const auto worst = static_cast<std::size_t>(std::max_element(gaps.begin(), gaps.end()) - gaps.begin());
        if (o.gap < gaps[worst])
        {
            gaps[worst] = o.gap;
            nearest[worst] = n;
        }
    }
    for (const int n : nearest)
    {
        REQUIRE(n >= 0);
        const auto o = rendertest::outlinedName(atlas, scale, n);
        const auto ring = o.alone.commands()[1];
        const auto near = [&](std::size_t frame)
        {
            dl.clear();
            dl.fill({0, 0, 1280, 768}, 0xff182327u);
            dl.text(300, 300, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                    "An Analog Percussion rehearsal take.wav", 0, {300, 520}, static_cast<int>(frame), true);
            dl.stroke(ring.rect, 0xffff7e72u, ring.strokeWidth, ring.radius);
        };
        constexpr std::size_t steps = 8;
        std::vector<std::vector<std::uint32_t>> whole(steps);
        renderer->setDamageTracking(true);
        for (std::size_t frame = 0; frame < steps; ++frame)
        {
            gui::FrameTiming timing;
            near(frame);
            renderer->invalidate();
            REQUIRE(renderer->render(dl, timing));
            REQUIRE(timing.damagedPixels == static_cast<long>(size.width) * size.height);
            REQUIRE(renderer->readPixels(whole[frame]));
        }
        near(0);
        diff.reset();
        diff.diff(dl, damage);
        REQUIRE(gui::marqueesOnTop(dl, diff.commandBounds(), scale, {&index, 1}, nameAlone) == 1);
        renderer->setDamageTracking(true);
        renderer->invalidate();
        for (std::size_t frame = 0; frame < steps; ++frame)
        {
            CAPTURE(n, frame, scale, ring.rect.x, ring.rect.y, ring.rect.w, ring.rect.h, ring.strokeWidth, ring.radius);
            gui::FrameTiming timing;
            near(frame);
            REQUIRE(renderer->render(dl, timing));
            std::vector<std::uint32_t> retained;
            REQUIRE(renderer->readPixels(retained));
            REQUIRE(retained == whole[frame]);
            if (frame >= 4)
                CHECK(timing.damagedPixels == nameAlone);
        }
    }
}

// The same claim as tests/unit/gui/test_damage.cpp checks on the software rasteriser, on the GPU's shader: an outline
// that leaves a name on top paints no pixel in the name's room.
TEST_CASE("gles2 an outline that leaves a name on top paints no pixel in the name's room")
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
    renderer->setDamageTracking(false);
    gui::FrameTiming t;
    std::vector<std::uint32_t> ground, px;
    int onTop = 0, close = 0, pills = 0;
    for (int n = 0; n < 600; ++n)
    {
        const auto o = rendertest::outlinedName(atlas, scale, n);
        if (! o.onTop)
            continue;
        ++onTop;
        close += o.gap < 6;
        pills += o.pill;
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
        REQUIRE(rendertest::differInRoom(o, ground, px, size.width) == 0);
    }
    INFO("on top " << onTop << ", close " << close << ", pills " << pills);
    CHECK(onTop > 200);
    CHECK(close > 20); // outlines within 6 lpx of the room among them
    CHECK(pills > 5);  // and ones whose radius the shader clamps
}

// The GPU fades a name cut by its room as the soft rasteriser does (render text: a name cut by its room fades out over
// its last 12 lpx): each glyph is split at the fade's ends and its quad's colour runs from one weight to the other.
// The fading columns match within the soft rasteriser's own rounding of each column's weight.
TEST_CASE("gles2 a name cut by its room fades out as the soft rasteriser fades it")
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
    auto gles = gui::makeGlesRenderer(s, atlas, error);
    INFO(error);
    REQUIRE(gles);
    gles->setDamageTracking(false);
    auto soft = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(size.width, size.height),
                                     &atlas);
    const auto build = [](gui::DrawList& dl, bool clipped)
    {
        using gui::Align;
        using gui::TextStyleId;
        constexpr std::string_view name = "Bass_Long_Name_Take_07.wav";
        const auto clip = [clipped](float left, float right) { return clipped ? gui::TextClip{left, right} : gui::TextClip{}; };
        dl.clear();
        dl.fill({0, 0, 1280, 768}, 0xff182327u);
        dl.text(96, 100, Align::Left, TextStyleId::Caption, 0xffe8edf7u, name, 0, clip(96, 216), 0);
        dl.text(96, 160, Align::Left, TextStyleId::Label, 0xffe8edf7u, name, 0, clip(96, 216), 9);
        dl.text(96, 220, Align::Left, TextStyleId::ClassicValue, 0xffe8edf7u, name, 0, clip(96, 260.4f), 40, true);
        dl.text(156, 280, Align::Centre, TextStyleId::Caption, 0xffe8edf7u, name, 0, clip(101.3f, 210.7f), 0);
        dl.text(216, 340, Align::Right, TextStyleId::Body, 0x80ffffffu, name, 0, clip(96, 216), 0);
        dl.text(96, 400, Align::Left, TextStyleId::Label, 0xffe8edf7u, "KICK", 0, clip(96, 216), 0);
    };
    gui::DrawList dl;
    gui::FrameTiming t;
    std::vector<std::uint32_t> a, b;
    int worst[2] = {};
    for (const bool clipped : {false, true})
    {
        build(dl, clipped);
        REQUIRE(gles->render(dl, t));
        REQUIRE(gles->readPixels(a));
        REQUIRE(soft->render(dl, t));
        REQUIRE(soft->readPixels(b));
        const auto c = rendertest::compare(rendertest::rgbOnly(a), rendertest::rgbOnly(b), size.width, size.height);
        worst[clipped] = c.maxDiff;
    }
    INFO("scale " << scale << " unclipped maxDiff " << worst[0] << ", clipped maxDiff " << worst[1]);
    CHECK(worst[0] <= 3); // on Mesa's llvmpipe both were 2 (2026-12-08)
    CHECK(worst[1] <= 3);
}
