// Fills drawn together (DrawList::Together, DrawCmd::Op::Fills), which the oscilloscope's traces are: the same pixels
// as so many fills on the soft rasteriser and by the GPU's shader (worked out here from the vertices that GlesRenderer
// hands over, on a stub GLES2 table), any change among them found, and no more of the GPU's work than they need.
#include "gui/render/Damage.h"
#include "gui/render/DrawList.h"
#include "gui/render/GlesRenderer.h"
#include "gui/render/Renderer.h"
#include "unit/gui/FakeGles.h"
#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace
{
constexpr int kW = 800, kH = 480;
constexpr float kScale = 0.625f, kPixel = 1.0f / kScale; // a pixel of the panel in canvas lpx

struct Vertex // as GlesRenderer has it
{
    float x, y, u, v, lx, ly, hw, hh, radius, strokeW;
    std::array<std::uint8_t, 4> rgba;
    float pad;
};
static_assert(sizeof(Vertex) == 48);
// What the fragment shader makes of the fills among some quads, on a target of 8 bits a channel, inside the scissor.
struct Shaded
{
    gui::IRect scissor {0, 0, kW, kH};
    std::vector<std::uint8_t> rgb = std::vector<std::uint8_t>(static_cast<std::size_t>(kW * kH) * 3, 0);
    long worked = 0, drawn = 0; // pixels the shader ran for, and those that it changed anything of

    void quads(std::span<const Vertex> vertices)
    {
        for (std::size_t i = 0; i + 4 <= vertices.size(); i += 4)
        {
            const auto &from = vertices[i], &to = vertices[i + 3];
            if (from.u >= 0.0f)
                continue; // a glyph
            for (int y = std::max(static_cast<int>(std::ceil(from.y - 0.5f)), scissor.y0); y < scissor.y1; ++y)
            {
                const float py = static_cast<float>(y) + 0.5f;
                if (py >= to.y)
                    break;
                for (int x = std::max(static_cast<int>(std::ceil(from.x - 0.5f)), scissor.x0); x < scissor.x1; ++x)
                {
                    const float px = static_cast<float>(x) + 0.5f;
                    if (px >= to.x)
                        break;
                    pixel(x, y, from, from.lx + (px - from.x), from.ly + (py - from.y));
                }
            }
        }
    }
    void pixel(int x, int y, const Vertex& v, float lx, float ly)
    {
        const float qx = std::abs(lx) - (v.hw - v.radius), qy = std::abs(ly) - (v.hh - v.radius);
        const float outside = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f));
        const float d = outside + std::min(std::max(qx, qy), 0.0f) - v.radius;
        const float cover = v.strokeW > 0.0f ? std::clamp(0.5f - (std::abs(d) - 0.5f * v.strokeW), 0.0f, 1.0f)
                                             : std::clamp(0.5f - d, 0.0f, 1.0f);
        const float a = cover * static_cast<float>(v.rgba[3]) / 255.0f;
        ++worked;
        drawn += a * 255.0f >= 0.5f ? 1 : 0;
        for (std::size_t c = 0; c < 3; ++c)
        {
            auto& to = rgb[static_cast<std::size_t>(y * kW + x) * 3 + c];
            to = static_cast<std::uint8_t>(
                std::lround(static_cast<float>(v.rgba[c]) * a + static_cast<float>(to) * (1.0f - a)));
        }
    }
};
// A GPU that does so with what GlesRenderer hands it, when it is told to draw: the quads of that draw, inside the
// scissor as it is then. What it has drawn stays, as in the renderer's stored copy of the screen.
class Gpu
{
public:
    Gpu()
    {
        screen() = {};
        auto& gl = surface_.table();
        gl.disable = [](unsigned what)
        {
            if (what == hal::gl::kScissorTest)
                screen().scissor = {0, 0, kW, kH};
        };
        gl.scissor = [](int x, int y, int w, int h) { screen().scissor = {x, kH - y - h, x + w, kH - y}; };
        gl.bufferSubData = [](unsigned target, std::ptrdiff_t, std::ptrdiff_t size, const void* data)
        {
            if (target != hal::gl::kArrayBuffer)
                return;
            buffer().resize(static_cast<std::size_t>(size) / sizeof(Vertex));
            std::memcpy(buffer().data(), data, static_cast<std::size_t>(size));
        };
        gl.vertexAttribPointer = [](unsigned index, int, unsigned, unsigned char, int, const void* at)
        {
            if (index == 0)
                firstVertex() = reinterpret_cast<std::uintptr_t>(at) / sizeof(Vertex);
        };
        gl.drawElements = [](unsigned, int count, unsigned, const void* indices)
        {
            constexpr std::size_t kIndices = 6; // a quad's, of 16 bits
            const auto quad = reinterpret_cast<std::uintptr_t>(indices) / (kIndices * sizeof(std::uint16_t));
            screen().quads(std::span<const Vertex>(buffer()).subspan(firstVertex() + quad * 4,
                                                                     static_cast<std::size_t>(count) / kIndices * 4));
        };
        std::string error;
        renderer_ = gui::makeGlesRenderer(surface_, rendertest::atlas(kScale), error);
        INFO(error);
        REQUIRE(renderer_);
    }
    gui::FrameTiming show(const gui::DrawList& dl)
    {
        gui::FrameTiming t;
        REQUIRE(renderer_->render(dl, t));
        return t;
    }
    static Shaded& screen()
    {
        static Shaded all;
        return all;
    }

private:
    static std::vector<Vertex>& buffer()
    {
        static std::vector<Vertex> bound;
        return bound;
    }
    static std::size_t& firstVertex()
    {
        static std::size_t first = 0;
        return first;
    }

    fakegles::Surface surface_ {{kW, kH}};
    std::unique_ptr<gui::Renderer> renderer_;
};
Shaded shaded(const gui::DrawList& dl)
{
    Gpu gpu;
    gpu.show(dl); // the first frame: one pass over all of it
    return Gpu::screen();
}
std::vector<std::uint32_t> soft(const gui::DrawList& dl)
{
    auto renderer = gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(kScale)),
                                         gui::makeMemoryPresenter(kW, kH), &rendertest::atlas(kScale));
    gui::FrameTiming t;
    std::vector<std::uint32_t> px;
    REQUIRE(renderer->render(dl, t));
    REQUIRE(renderer->readPixels(px));
    return rendertest::rgbOnly(px);
}

using Bars = std::vector<gui::Bar>;
// A curve as the oscilloscope has it: a column of the panel each, up to three rectangles a column, some see-through.
Bars curve(std::uint32_t seed, float top = 200.0f, int columns = 500)
{
    std::mt19937 rng(seed);
    const auto part = [&rng](float most) { return most * static_cast<float>(rng() % 4096) / 4096.0f; };
    Bars bars;
    for (int c = 0; c < columns; ++c)
        for (auto n = rng() % 3 + 1; n > 0; --n)
        {
            const float x = 96 + kPixel * static_cast<float>(c), y = top + part(250);
            const float h = part(rng() % 9 == 0 ? 120 : 6);
            bars.push_back({{x, y, kPixel, h}, rng() % 3 == 0 ? 0x80FF9E40u : 0xFFFF9E40u});
        }
    return bars;
}
void draw(gui::DrawList& dl, const Bars& bars, bool together)
{
    std::optional<gui::DrawList::Together> one;
    if (together)
        one.emplace(dl);
    for (const auto& b : bars)
        dl.fill(b.rect, b.argb);
}
void page(gui::DrawList& dl, const Bars& bars, bool together)
{
    dl.clear();
    dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
    dl.fill({96, 328, 1100, kPixel}, 0x38FFFFFFu);
    draw(dl, bars, together);
    dl.stroke({90, 190, 1112, 280}, 0xFF606870u, 2, 8); // over it
}
// Anywhere and of any size, over the edges of the canvas too.
Bars scattered(std::uint32_t seed)
{
    std::mt19937 rng(seed);
    const auto at = [&rng](float from, float to)
    { return from + (to - from) * static_cast<float>(rng() % 65536) / 65536.0f; };
    Bars bars;
    for (int i = 0; i < 300; ++i)
        bars.push_back({{at(-60, 1290), at(-60, 780), at(0, rng() % 4 == 0 ? 90 : 5), at(0, rng() % 4 == 0 ? 90 : 5)},
                        static_cast<std::uint32_t>(rng() % 256 << 24 | (rng() & 0xFFFFFFu))});
    return bars;
}
} // namespace

TEST_CASE("fills together: the same pixels as fills one by one", "[render][together]")
{
    const int seed = GENERATE(range(1, 7));
    const bool any = GENERATE(false, true);
    CAPTURE(seed, any);
    const auto bars = any ? scattered(static_cast<std::uint32_t>(seed)) : curve(static_cast<std::uint32_t>(seed));
    gui::DrawList apart, together;
    page(apart, bars, false);
    page(together, bars, true);
    CHECK(together.commands().size() == 4);
    CHECK(soft(together) == soft(apart));
    const auto a = shaded(apart), b = shaded(together);
    CHECK(b.rgb == a.rgb);
    CHECK(b.drawn == a.drawn);
}

TEST_CASE("fills together: a column of a curve is worked out once, not with its neighbours", "[render][together]")
{
    gui::DrawList none, apart, together;
    page(none, {}, true);
    const auto bars = curve(9);
    page(apart, bars, false);
    page(together, bars, true);
    const auto rest = shaded(none), a = shaded(apart), b = shaded(together);
    const long drawn = b.drawn - rest.drawn, worked = b.worked - rest.worked;
    CHECK(drawn > 3000);
    CHECK(worked < drawn + 2 * static_cast<long>(bars.size())); // a row at an end that has too little to show
    CHECK(3 * worked < a.worked - rest.worked);                 // (as fills: three columns for one, and a row more)
}

TEST_CASE("fills together: what is one command, and where it is", "[render][together]")
{
    gui::DrawList dl;
    dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
    {
        const gui::DrawList::Together one(dl);
        dl.fill({100, 50, 10, 20}, 0xFF111111u);
        dl.fill({40, 60, 10, 90}, 0xFF222222u);
        dl.fill({300, 55, 5, 5}, 0x00333333u); // not seen
        dl.fill({90, 40, 25, 5}, 0x80444444u);
        dl.fill({500, 400, 30, 30}, 0xFF555555u, 4); // rounded: itself, and the painter's order stays
        dl.fill({510, 390, 5, 40}, 0xFF666666u);
    }
    dl.fill({7, 7, 7, 7}, 0xFF777777u);
    {
        const gui::DrawList::Together nothing(dl);
    }
    {
        const gui::DrawList::Together one(dl); // right after another it is one of its own
        dl.fill({1, 2, 3, 4}, 0xFF888888u);
    }
    {
        const gui::DrawList::Together one(dl);
        dl.fill({5, 6, 7, 8}, 0xFF999999u);
    }
    using Op = gui::DrawCmd::Op;
    const auto cmds = dl.commands();
    REQUIRE(cmds.size() == 7);
    const std::array ops {Op::Fill, Op::Fills, Op::Fill, Op::Fills, Op::Fill, Op::Fills, Op::Fills};
    for (std::size_t i = 0; i < ops.size(); ++i)
        CHECK(cmds[i].op == ops[i]);
    const auto is = [](gui::RectF r, gui::RectF want)
    { return r.x == want.x && r.y == want.y && r.w == want.w && r.h == want.h; };
    REQUIRE(dl.barsOf(cmds[1]).size() == 3);
    CHECK(is(cmds[1].rect, {40, 40, 75, 110}));
    CHECK(dl.barsOf(cmds[1])[2].argb == 0x80444444u);
    REQUIRE(dl.barsOf(cmds[3]).size() == 1);
    CHECK(is(cmds[3].rect, {510, 390, 5, 40}));
    CHECK(dl.barsOf(cmds[5]).size() == 1);
    CHECK(is(cmds[6].rect, {5, 6, 7, 8}));
    dl.clear();
    CHECK(dl.commands().empty());
    {
        const gui::DrawList::Together one(dl);
        dl.fill({5, 6, 7, 8}, 0xFF999999u);
    }
    CHECK(dl.commands()[0].textOffset == 0); // those of the frame before are gone
    CHECK(dl.barsOf(dl.commands()[0]).size() == 1);
}

TEST_CASE("fills together: any change among them is found, and only then is there something to draw",
          "[render][together]")
{
    const auto& atlas = rendertest::atlas(kScale);
    const auto bars = curve(3);
    const auto changed = [&](const Bars& now)
    {
        gui::FrameDiff diff(&atlas);
        gui::DamageTracker before, damage;
        gui::DrawList a, b;
        page(a, bars, true);
        page(b, now, true);
        diff.diff(a, before);
        diff.diff(b, damage);
        std::vector<gui::IRect> rects;
        gui::toSurface(damage.rects(), {kScale, 0, 0}, kW, kH, rects);
        return rects;
    };
    CHECK(changed(bars).empty());
    std::mt19937 rng(5);
    for (int n = 0; n < 200; ++n)
    {
        auto now = bars;
        auto& bar = now[rng() % now.size()];
        const auto old = bar.rect;
        switch (n % 7)
        {
        case 0: bar.rect.x += 0.001f; break;
        case 1: bar.rect.y = std::nextafter(bar.rect.y, 1e9f); break;
        case 2: bar.rect.w *= 1.5f; break;
        case 3: bar.rect.h += 300.0f; break; // past all of the others
        case 4: bar.argb ^= 1u << rng() % 24; break;
        case 5: now.pop_back(); break;
        default: std::swap(bar, now[(static_cast<std::size_t>(&bar - now.data()) + 1) % now.size()]); break;
        }
        CAPTURE(n);
        const auto rects = changed(now);
        REQUIRE_FALSE(rects.empty());
        const auto covers = [&rects](gui::RectF r)
        {
            return std::ranges::any_of(rects,
                                       [&](const gui::IRect& d)
                                       {
                                           return static_cast<float>(d.x0) <= r.x * kScale &&
                                                  static_cast<float>(d.y0) <= r.y * kScale &&
                                                  static_cast<float>(d.x1) >= r.right() * kScale &&
                                                  static_cast<float>(d.y1) >= std::min(r.bottom() * kScale, 480.0f);
                                       });
        };
        CHECK(covers(old));
        CHECK(covers(bar.rect));
    }
}

TEST_CASE("fills together: a screen that redraws only what changed shows the same", "[render][together]")
{
    const auto& atlas = rendertest::atlas(kScale);
    auto part = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(kW, kH), &atlas);
    gui::DrawList dl;
    long partly = 0;
    for (std::uint32_t frame = 0; frame < 40; ++frame)
    {
        page(dl, curve(frame / 2, 180.0f + static_cast<float>(frame), 300 + static_cast<int>(frame) * 5), true);
        if (frame % 3 == 0)
            draw(dl, scattered(frame), true);
        gui::FrameTiming t;
        std::vector<std::uint32_t> px;
        REQUIRE(part->render(dl, t));
        REQUIRE(part->readPixels(px));
        CAPTURE(frame);
        REQUIRE(rendertest::rgbOnly(px) == soft(dl));
        partly += t.damagedPixels > 0 && t.damagedPixels < long {kW} * kH;
    }
    CHECK(partly > 10);
}

TEST_CASE("fills together: the GPU redraws a part of them where something else changed, and only that part",
          "[render][together]")
{
    std::vector<gui::DrawList> frames(24);
    std::mt19937 rng(11);
    const auto bars = curve(4);
    for (std::size_t f = 0; f < frames.size(); ++f)
    {
        page(frames[f], f < 16 ? bars : curve(static_cast<std::uint32_t>(f)), true);
        // A small thing over the curve, now here, now there: through a column and between two.
        const float x = 100 + static_cast<float>(rng() % 700), y = 200 + static_cast<float>(rng() % 240);
        frames[f].fill({x, y, 20, 30}, 0x8040A0FFu, f % 2 != 0 ? 5.0f : 0.0f);
    }
    std::vector<std::vector<std::uint8_t>> want;
    for (const auto& dl : frames)
        want.push_back(shaded(dl).rgb);
    Gpu gpu;
    const auto all = gpu.show(frames[0]).vertexBytes;
    REQUIRE(all > bars.size() * 4 * sizeof(Vertex) * 9 / 10);
    for (std::size_t f = 1; f < frames.size(); ++f)
    {
        CAPTURE(f);
        const auto t = gpu.show(frames[f]);
        CHECK(t.damagedPixels < long {kW} * kH);
        CHECK(Gpu::screen().rgb == want[f]);
        if (f < 16)
            CHECK(t.vertexBytes < all / 4); // not those that lie elsewhere
    }
}
