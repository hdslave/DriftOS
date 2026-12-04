// A measuring aid for layout work (hidden: run it by its tag, `tests_snapshot '[text-audit]'`): every text of every
// registered screen and popup, in each skin at the unit's 800 × 480, with the panel it stands on and how far its ink
// is from that panel's centre, written as <artifacts>/text-audit-<skin>.tsv (device pixels). It checks only that the
// atlas loads; the numbers are for a person to read.
//
// The ink: left and right are the first and last columns the string's glyphs cover; top and bottom are those of a
// capital H at the same baseline (labels and readouts are capitals and figures, and a row of them shares that band
// whatever the letters). The panel: the smallest rectangle drawn before the text that holds its ink, looking back as
// far as the nearest opaque one (what lies under that is hidden).
#include "snapshot/Fixture.h"

#include "gui/render/GlyphAtlas.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdio>
#include <string>

namespace
{
constexpr float kScale = 0.625f;
constexpr int kInk = 96; // coverage that counts as ink (of 255)

struct Box
{
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool holds(const Box& b, float slack) const noexcept
    {
        return b.x0 >= x0 - slack && b.x1 <= x1 + slack && b.y0 >= y0 - slack && b.y1 <= y1 + slack;
    }
    float area() const noexcept { return (x1 - x0) * (y1 - y0); }
};

// The rows and columns of a glyph's bitmap that carry ink: {first column, last column + 1, first row, last row + 1}.
bool inkOf(const gui::GlyphAtlas& atlas, const gui::GlyphAtlas::Glyph& g, int out[4])
{
    int c0 = g.w, c1 = -1, r0 = g.h, r1 = -1;
    for (int y = 0; y < g.h; ++y)
        for (int x = 0; x < g.w; ++x)
            if (atlas.pixels()[(g.y + y) * atlas.width() + g.x + x] >= kInk)
            {
                c0 = std::min(c0, x);
                c1 = std::max(c1, x);
                r0 = std::min(r0, y);
                r1 = std::max(r1, y);
            }
    if (c1 < 0)
        return false;
    out[0] = c0;
    out[1] = c1 + 1;
    out[2] = r0;
    out[3] = r1 + 1;
    return true;
}

// The text command's ink box in device pixels (see the header).
bool inkBox(const gui::GlyphAtlas& atlas, const gui::DrawCmd& c, std::string_view s, Box& out)
{
    const auto& m = atlas.metrics(c.style);
    float pen = c.rect.x * kScale;
    const float tracking = c.tracking * kScale;
    if (c.align != gui::Align::Left)
    {
        const float w = atlas.measure(c.style, s, tracking);
        pen -= c.align == gui::Align::Centre ? w * 0.5f : w;
    }
    const float baseline = c.rect.y * kScale + m.baselineBelowCentre();
    bool any = false;
    for (std::size_t i = 0; i < s.size();)
    {
        const auto* g = atlas.find(c.style, gui::nextCodepoint(s, i));
        int ink[4];
        if (g->w != 0 && inkOf(atlas, *g, ink))
        {
            const auto gx = static_cast<float>(std::lround(pen + g->left));
            const float a = gx + static_cast<float>(ink[0]), b = gx + static_cast<float>(ink[1]);
            out.x0 = any ? std::min(out.x0, a) : a;
            out.x1 = any ? std::max(out.x1, b) : b;
            any = true;
        }
        pen += g->advance + tracking;
    }
    const auto* h = atlas.find(c.style, U'H');
    int ink[4];
    if (! any || h->w == 0 || ! inkOf(atlas, *h, ink))
        return false;
    const auto gy = static_cast<float>(std::lround(baseline + h->top));
    out.y0 = gy + static_cast<float>(ink[2]);
    out.y1 = gy + static_cast<float>(ink[3]);
    return true;
}

void audit(std::FILE* f, const gui::GlyphAtlas& atlas, std::string_view screen, const gui::DrawList& dl)
{
    const auto cmds = dl.commands();
    for (std::size_t i = 0; i < cmds.size(); ++i)
    {
        const auto& c = cmds[i];
        if (c.op != gui::DrawCmd::Op::Text || (c.argb >> 24) < 40)
            continue;
        const auto s = dl.textOf(c);
        Box ink;
        if (! inkBox(atlas, c, s, ink))
            continue;
        Box panel{0, 0, 800, 480};
        long panelAt = -1;
        for (std::size_t k = i; k-- > 0;)
        {
            const auto& r = cmds[k];
            if (r.op == gui::DrawCmd::Op::Text)
                continue;
            const Box b{r.rect.x * kScale, r.rect.y * kScale, r.rect.right() * kScale, r.rect.bottom() * kScale};
            if (! b.holds(ink, 0.6f))
                continue;
            if (b.area() < panel.area())
            {
                panel = b;
                panelAt = static_cast<long>(k);
            }
            if (r.op != gui::DrawCmd::Op::Stroke && (r.argb >> 24) == 255)
                break;
        }
        const float left = ink.x0 - panel.x0, right = panel.x1 - ink.x1;
        const float top = ink.y0 - panel.y0, bottom = panel.y1 - ink.y1;
        std::string text(s);
        for (auto& ch : text)
            if (ch == '\t' || ch == '\n')
                ch = ' ';
        std::fprintf(
            f, "%.*s\t%ld\t%s\t%d\t%d\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.2f\t%.2f\n",
            static_cast<int>(screen.size()), screen.data(), panelAt, text.c_str(), static_cast<int>(c.style),
            static_cast<int>(c.align), static_cast<double>(c.rect.x), static_cast<double>(c.rect.y),
            static_cast<double>(panel.x0), static_cast<double>(panel.y0), static_cast<double>(panel.x1 - panel.x0),
            static_cast<double>(panel.y1 - panel.y0), static_cast<double>(left), static_cast<double>(right),
            static_cast<double>(top), static_cast<double>(bottom), static_cast<double>((left - right) / 2),
            static_cast<double>((top - bottom) / 2));
    }
}
} // namespace

TEST_CASE("snapshot.text audit: where every text stands on its panel", "[.][text-audit]")
{
    using gui::theme::Skin;
    gui::GlyphAtlas atlas;
    std::string error;
    REQUIRE(atlas.loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", kScale, error));
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::Hdslave, "hdslave"}, {Skin::Classic, "classic"}};
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);
    for (const auto& [skin, name] : skins)
    {
        const auto path = std::string(APP_ARTIFACT_DIR) + "/text-audit-" + std::string(name) + ".tsv";
        std::FILE* f = std::fopen(path.c_str(), "w");
        REQUIRE(f != nullptr);
        std::fprintf(f, "screen\tpanel\ttext\tstyle\talign\tx\ty\tpx\tpy\tpw\tph\tleft\tright\ttop\tbottom\tdx\tdy\n");
        for (const auto& spec : screens.all())
        {
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            if (spec.id != "home" && ! fx.shell->open(spec.id))
                continue;
            audit(f, atlas, spec.id, fx.settle());
        }
        for (const auto& spec : popups.all())
        {
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            if (! fx.shell->open(spec.id))
                continue;
            const auto& dl = fx.settle();
            audit(f, atlas, "popup-" + std::string(spec.id), dl);
            snapshot::writePpm(snapshot::render(dl, 800, 480), std::string(APP_ARTIFACT_DIR) + "/theme-" +
                                                                   std::string(name) + "-popup-" +
                                                                   std::string(spec.id) + ".ppm");
        }
        std::fclose(f);
    }
}
