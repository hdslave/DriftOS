// Measuring every text of a frame for layout work: where it stands on its panel, and whether it is crowded. Used by
// the hidden test `tests_snapshot '[text-audit]'` (test_text_audit.cpp: every registered screen and popup in each
// theme) and, with SNAPSHOT_TEXT_AUDIT set, by every frame a ShellFixture settles (Fixture.h: the states the whole
// suite opens). The numbers are device pixels at the unit's 800 x 480, for a person to read.
//
// The ink: left and right are the first and last columns the string's glyphs cover; top and bottom are those of a
// capital H at the same baseline (labels and readouts are capitals and figures, and a row of them shares that band
// whatever the letters). The panel: the smallest rectangle drawn before the text that holds its ink, looking back as
// far as the nearest opaque one (what lies under that is hidden).
//
// For crowding: `glyphs` is the box of the glyphs' own ink (descenders and all, inside the text's viewport when it has
// one). `home` is the surface under the text's anchor point, the latest opaque fill there that is at least as tall as
// the capitals, and `over` how far the glyphs reach outside it on each side (negative: the room they keep inside).
// `hidden` is 1 for a text a later opaque fill covers (the screen under a popup).
#pragma once

#include "gui/render/DrawList.h"
#include "gui/render/GlyphAtlas.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace snapshot::textaudit
{
inline constexpr float kScale = 0.625f;
inline constexpr int kInk = 96; // coverage that counts as ink (of 255)

struct Box
{
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool has(float x, float y) const noexcept { return x >= x0 && x < x1 && y >= y0 && y < y1; }
    bool holds(const Box& b, float slack) const noexcept
    {
        return b.x0 >= x0 - slack && b.x1 <= x1 + slack && b.y0 >= y0 - slack && b.y1 <= y1 + slack;
    }
    float area() const noexcept { return (x1 - x0) * (y1 - y0); }
};

// The rows and columns of a glyph's bitmap that carry ink: {first column, last column + 1, first row, last row + 1}.
inline bool inkOf(const gui::GlyphAtlas& atlas, const gui::GlyphAtlas::Glyph& g, int out[4])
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

// The text command's ink box in device pixels (see the header), and the box of its glyphs' own ink.
inline bool inkBox(const gui::GlyphAtlas& atlas, const gui::DrawCmd& c, std::string_view s, Box& out, Box& glyphs)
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
    char32_t previous = 0;
    for (std::size_t i = 0; i < s.size();)
    {
        const auto cp = gui::nextCodepoint(s, i);
        pen += atlas.kerning(c.style, previous, cp);
        previous = cp;
        const auto* g = atlas.find(c.style, cp);
        int ink[4];
        if (g->w != 0 && inkOf(atlas, *g, ink))
        {
            const auto gx = static_cast<float>(std::lround(pen + g->left) - c.scrollPixels);
            const auto top = static_cast<float>(std::lround(baseline + g->top));
            const float a = gx + static_cast<float>(ink[0]), b = gx + static_cast<float>(ink[1]);
            const float ya = top + static_cast<float>(ink[2]), yb = top + static_cast<float>(ink[3]);
            out.x0 = any ? std::min(out.x0, a) : a;
            out.x1 = any ? std::max(out.x1, b) : b;
            glyphs.y0 = any ? std::min(glyphs.y0, ya) : ya;
            glyphs.y1 = any ? std::max(glyphs.y1, yb) : yb;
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
    glyphs.x0 = out.x0;
    glyphs.x1 = out.x1;
    if (c.textClip.active()) // a name in its viewport: what shows of it
    {
        glyphs.x0 = std::max(glyphs.x0, std::round(c.textClip.left * kScale));
        glyphs.x1 = std::min(glyphs.x1, std::round(c.textClip.right * kScale));
    }
    return glyphs.x1 > glyphs.x0;
}

inline void header(std::FILE* f)
{
    std::fprintf(f, "screen\tpanel\ttext\tstyle\talign\tx\ty\tpx\tpy\tpw\tph\tleft\tright\ttop\tbottom\tdx\tdy"
                    "\thidden\tgx0\tgy0\tgx1\tgy1\thome\thx\thy\thw\thh\toverL\toverR\toverT\toverB\tnote\n");
}

// One row per text of the frame. `seen`, when given, holds the rows written so far (without their note): a row
// already there is not written again, so the frames of a whole suite stay a readable file.
inline void rows(std::FILE* f, const gui::GlyphAtlas& atlas, std::string_view screen, const gui::DrawList& dl,
                 std::string_view note = {}, std::unordered_set<std::string>* seen = nullptr)
{
    const auto cmds = dl.commands();
    for (std::size_t i = 0; i < cmds.size(); ++i)
    {
        const auto& c = cmds[i];
        if (c.op != gui::DrawCmd::Op::Text || (c.argb >> 24) < 40)
            continue;
        const auto s = dl.textOf(c);
        Box ink, glyphs;
        if (! inkBox(atlas, c, s, ink, glyphs))
            continue;
        // The surface under the anchor (the middle of the capitals at the text's x), and what covers the text later.
        const float anchorX = std::clamp(c.rect.x * kScale, glyphs.x0, glyphs.x1 - 0.01f);
        const float anchorY = (ink.y0 + ink.y1) / 2;
        Box home{0, 0, 800, 480};
        long homeAt = -1;
        for (std::size_t k = i; k-- > 0 && homeAt < 0;)
        {
            const auto& r = cmds[k];
            if (r.op != gui::DrawCmd::Op::Fill || (r.argb >> 24) != 255)
                continue;
            const Box b{r.rect.x * kScale, r.rect.y * kScale, r.rect.right() * kScale, r.rect.bottom() * kScale};
            if (b.has(anchorX, anchorY) && b.y1 - b.y0 >= ink.y1 - ink.y0 && b.x1 - b.x0 >= 6)
            {
                home = b;
                homeAt = static_cast<long>(k);
            }
        }
        bool hidden = false;
        for (std::size_t k = i + 1; k < cmds.size() && ! hidden; ++k)
        {
            const auto& r = cmds[k];
            const Box b{r.rect.x * kScale, r.rect.y * kScale, r.rect.right() * kScale, r.rect.bottom() * kScale};
            hidden = r.op == gui::DrawCmd::Op::Fill && (r.argb >> 24) == 255 && b.holds(glyphs, 0.6f);
        }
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
        char line[1024]; // lint-ok: a text buffer
        std::snprintf(
            line, sizeof line,
            "%.*s\t%ld\t%s\t%d\t%d\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.2f\t%.2f"
            "\t%d\t%.1f\t%.1f\t%.1f\t%.1f\t%ld\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f",
            static_cast<int>(screen.size()), screen.data(), panelAt, text.c_str(), static_cast<int>(c.style),
            static_cast<int>(c.align), static_cast<double>(c.rect.x), static_cast<double>(c.rect.y),
            static_cast<double>(panel.x0), static_cast<double>(panel.y0), static_cast<double>(panel.x1 - panel.x0),
            static_cast<double>(panel.y1 - panel.y0), static_cast<double>(left), static_cast<double>(right),
            static_cast<double>(top), static_cast<double>(bottom), static_cast<double>((left - right) / 2),
            static_cast<double>((top - bottom) / 2), hidden ? 1 : 0, static_cast<double>(glyphs.x0),
            static_cast<double>(glyphs.y0), static_cast<double>(glyphs.x1), static_cast<double>(glyphs.y1), homeAt,
            static_cast<double>(home.x0), static_cast<double>(home.y0), static_cast<double>(home.x1 - home.x0),
            static_cast<double>(home.y1 - home.y0), static_cast<double>(home.x0 - glyphs.x0),
            static_cast<double>(glyphs.x1 - home.x1), static_cast<double>(home.y0 - glyphs.y0),
            static_cast<double>(glyphs.y1 - home.y1));
        if (seen != nullptr && ! seen->insert(line).second)
            continue;
        std::fprintf(f, "%s\t%.*s\n", line, static_cast<int>(note.size()), note.data());
    }
}

// Texts of one frame that meet: `overlap` (their glyphs share pixels), `side` (on one line, less than 3 px apart) or
// `stack` (one over the other, less than 1.5 px apart), one row per pair with the size of the overlap or the gap. A
// pair whose meeting place a later opaque fill covers (the screen under a popup) is left out. Returns how many pairs
// overlap; `f` may be null (the count alone), and `first` takes the first overlapping pair's two texts.
inline void pairsHeader(std::FILE* f)
{
    std::fprintf(f, "screen\tkind\ta\tb\tx\ty\tatX\tatY\tstyleA\tstyleB\tnote\n");
}

inline int pairs(std::FILE* f, const gui::GlyphAtlas& atlas, std::string_view screen, const gui::DrawList& dl,
                 std::string_view note = {}, std::unordered_set<std::string>* seen = nullptr,
                 std::string* first = nullptr)
{
    int overlapping = 0;
    struct Text
    {
        std::size_t at;
        Box glyphs;
    };
    const auto cmds = dl.commands();
    std::vector<Text> texts;
    for (std::size_t i = 0; i < cmds.size(); ++i)
    {
        const auto& c = cmds[i];
        Box ink, glyphs;
        if (c.op == gui::DrawCmd::Op::Text && (c.argb >> 24) >= 40 && inkBox(atlas, c, dl.textOf(c), ink, glyphs))
            texts.push_back({i, glyphs});
    }
    const auto covered = [&](std::size_t after, const Box& where)
    {
        for (std::size_t k = after + 1; k < cmds.size(); ++k)
        {
            const auto& r = cmds[k];
            const Box b{r.rect.x * kScale, r.rect.y * kScale, r.rect.right() * kScale, r.rect.bottom() * kScale};
            if (r.op == gui::DrawCmd::Op::Fill && (r.argb >> 24) == 255 && b.holds(where, 0.6f))
                return true;
        }
        return false;
    };
    for (std::size_t i = 0; i < texts.size(); ++i)
        for (std::size_t j = i + 1; j < texts.size(); ++j)
        {
            const auto& a = texts[i].glyphs;
            const auto& b = texts[j].glyphs;
            const float xo = std::min(a.x1, b.x1) - std::max(a.x0, b.x0), yo = std::min(a.y1, b.y1) - std::max(a.y0, b.y0);
            const char* kind = xo > 0.5f && yo > 0.5f               ? "overlap"
                               : yo > 1 && xo > -3.0f && xo <= 0.5f ? "side"
                               : xo > 2 && yo > -1.5f && yo <= 0.5f ? "stack"
                                                                    : nullptr;
            if (kind == nullptr)
                continue;
            const auto ta = dl.textOf(cmds[texts[i].at]), tb = dl.textOf(cmds[texts[j].at]);
            if (ta == tb && std::abs(a.x0 - b.x0) < 2 && std::abs(a.y0 - b.y0) < 2)
                continue; // the same text drawn twice (a shadow, a highlight)
            // Where they meet (or the strip between them), and whether something drawn after the first covers it.
            const Box meet{std::min(std::max(a.x0, b.x0), std::min(a.x1, b.x1)),
                           std::min(std::max(a.y0, b.y0), std::min(a.y1, b.y1)),
                           std::max(std::max(a.x0, b.x0), std::min(a.x1, b.x1)),
                           std::max(std::max(a.y0, b.y0), std::min(a.y1, b.y1))};
            if (covered(texts[i].at, a) || covered(texts[i].at, meet) || covered(texts[j].at, b))
                continue;
            if (xo > 0.5f && yo > 0.5f && overlapping++ == 0 && first != nullptr)
                *first = std::string(ta) + " / " + std::string(tb);
            if (f == nullptr)
                continue;
            char line[512]; // lint-ok: a text buffer
            std::snprintf(line, sizeof line, "%.*s\t%s\t%.*s\t%.*s\t%.1f\t%.1f\t%.0f\t%.0f\t%d\t%d",
                          static_cast<int>(screen.size()), screen.data(), kind, static_cast<int>(ta.size()), ta.data(),
                          static_cast<int>(tb.size()), tb.data(), static_cast<double>(xo), static_cast<double>(yo),
                          static_cast<double>(std::max(a.x0, b.x0)), static_cast<double>(std::max(a.y0, b.y0)),
                          static_cast<int>(cmds[texts[i].at].style), static_cast<int>(cmds[texts[j].at].style));
            if (seen != nullptr && ! seen->insert(line).second)
                continue;
            std::fprintf(f, "%s\t%.*s\n", line, static_cast<int>(note.size()), note.data());
        }
    return overlapping;
}
} // namespace snapshot::textaudit
