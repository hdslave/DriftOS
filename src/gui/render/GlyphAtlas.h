// Pre-rasterised glyphs for every token text style at one surface scale, packed into one 8-bit coverage atlas, shared
// by the software rasteriser (alpha blits) and the GLES2 backend (one GL_ALPHA texture, one draw call). No font work
// happens at run time: the atlases are built offline (resources/atlas/README.md) and layout is a table lookup per code
// point.
//
// Format 6 adds NOIR after the base and Classic styles. Missing faces fall back to the base style.
// Format 5 adds per-style kerning after the glyph tables. Formats 3 and 4 remain readable without kerning.
// Glyphs land on whole pixels, so letters stay crisp; layout() picks those pixels for a whole run of letters at once so
// the gaps between them stay even (formats 3 and 4 round each letter on its own, as v1 did).
// load() allocates (message thread); find/measure/layout never do.
#pragma once

#include "gui/render/DrawList.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gui
{
class GlyphAtlas
{
public:
    struct Glyph
    {
        std::uint16_t x = 0, y = 0, w = 0, h = 0; // atlas rect (pixels)
        float left = 0;                           // bitmap left edge relative to the pen position
        float top = 0;                            // bitmap top relative to the baseline (negative = above)
        float advance = 0;                        // pen advance in surface pixels, tracking included
    };
    struct StyleMetrics
    {
        float ascent = 0, descent = 0, sizePx = 0;
        float xHeight = 0; // ink height of "x" in surface px (the primary face)
        // The alphabetic baseline below a text command's centre line: CSS dominant-baseline="middle" (the mockups,
        // DrawList.h) puts the baseline half the x-height below y. Every backend places text with this.
        float baselineBelowCentre() const noexcept { return xHeight * 0.5f; }
    };

    // Loads an atlas file written for `scale` (surface px per lpx); false (and the atlas unchanged) when the file is
    // missing, truncated, corrupt, of another format or for another scale.
    bool load(const std::string& path, float scale, std::string& error);
    // The same from bytes in memory; `name` is what errors and path() call them.
    bool loadBytes(std::span<const unsigned char> bytes, float scale, const std::string& name, std::string& error);
    // <dir>/<fileName(scale)>; when that file is missing, the copy built into the program for that scale (embedded()).
    bool loadFrom(std::string_view dir, float scale, std::string& error);
    // The atlas built into the program for `scale` (empty: none). The unit's build carries its 0.625 atlas, so it draws
    // text wherever it is started from (a boot menu runs it from a RAM disk, far from resources/). It is unpacked here.
    static std::vector<unsigned char> embedded(float scale);
    static std::string fileName(float scale); // "atlas-inter-4.1-0.625.bin"
    // The scales resources/atlas carries, ascending.
    static constexpr float kScales[] = {0.625f, 1.0f};

    const Glyph* find(TextStyleId style, char32_t cp) const noexcept;
    float kerning(TextStyleId style, char32_t left, char32_t right) const noexcept
    {
        const auto a = static_cast<std::size_t>(left - kDirectFirst);
        const auto b = static_cast<std::size_t>(right - kDirectFirst);
        if (a >= kKernLetters || b >= kKernLetters)
            return 0;
        const auto i = styleIndex(style);
        const auto& pairs = styles_[i].kerning;
        return pairs.empty() ? 0.0f : static_cast<float>(pairs[a * kKernLetters + b]) * (metrics_[i].sizePx / 256.0f);
    }
    const StyleMetrics& metrics(TextStyleId s) const noexcept { return metrics_[styleIndex(s)]; }
    float measure(TextStyleId style, std::string_view utf8, float trackingPx = 0) const noexcept; // surface pixels

    // Where a string's glyphs are drawn, its pen starting at surface x `pen`: draw(glyph, x) for each glyph with ink, x
    // being the whole surface pixel its bitmap's left edge lands on. Every renderer places text with this. Rounding
    // each edge on its own leaves neighbouring gaps up to a pixel apart at the unit's sizes ("S MPL"); a format 5 atlas
    // fits the edges of a run together instead (fitRun). The pen advances as measure() counts.
    struct Placed
    {
        const Glyph* glyph;
        float edge; // the bitmap's left edge as the font places it (pen + left)
        int x;      // the whole pixel it is drawn at
    };
    static constexpr std::size_t kRun = 128; // glyphs fitted together; a longer string is fitted in pieces this long
    template <typename Draw>
    void layout(TextStyleId style, std::string_view utf8, float pen, float trackingPx, Draw&& draw) const noexcept
    {
        std::array<Placed, kRun> run;
        std::size_t n = 0;
        auto flush = [&]() noexcept {
            fitRun(run.data(), n, fitted_);
            for (std::size_t k = 0; k < n; ++k)
                draw(*run[k].glyph, run[k].x);
            n = 0;
        };
        // NOIR can draw a moving figure separately from the rest of the value. Give each tabular digit
        // the same pixel in either case, independent of how its neighbours are fitted.
        const bool fixedFigures = style >= TextStyleId::NoirValueS && style <= TextStyleId::NoirDisplay;
        char32_t previous = 0;
        for (std::size_t i = 0; i < utf8.size();)
        {
            const auto cp = nextCodepoint(utf8, i);
            pen += kerning(style, previous, cp);
            previous = cp;
            const auto* g = find(style, cp);
            if (g == nullptr)
                continue;
            if (fixedFigures && cp >= U'0' && cp <= U'9' && g->w != 0)
            {
                if (n != 0)
                    flush();
                draw(*g, static_cast<int>(std::lround(pen + g->left)));
            }
            else if (g->w != 0)
            {
                if (n == run.size())
                    flush();
                run[n++] = {g, pen + g->left, 0};
            }
            pen += g->advance + trackingPx;
        }
        if (n != 0)
            flush();
    }
    // Sets run[k].x for k < n. Unfitted: the nearest pixel to each edge. Fitted: each edge goes to the pixel at or just
    // after it, whichever keeps the gaps to its neighbours nearest the font's (least squared gap error over the run,
    // with a light pull toward each edge so the run does not drift): no edge moves more than a pixel, and a gap is rarely
    // off by more than half a pixel, where rounding puts a quarter of them there.
    static void fitRun(Placed* run, std::size_t n, bool fitted) noexcept;
    // Format 5 on: layout() fits runs and the renderers fade clipped text at its cut edges (ClipFade); v1's atlases
    // (formats 3 and 4) draw as v1 did.
    bool refined() const noexcept { return fitted_; }
    float scale() const noexcept { return scale_; }

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    const std::uint8_t* pixels() const noexcept { return pixels_.data(); }
    bool loaded() const noexcept { return ! pixels_.empty(); }

    // Provenance, for logs and tests.
    std::uint64_t key() const noexcept { return key_; } // the builder's key (fonts, styles, scale, its version)
    std::size_t glyphCount() const noexcept;
    std::string describe() const; // "1024x512 inter-4.1 3573 glyphs, /path"

    // Code points every style carries in a direct table; Charset.h's symbols follow in a sorted list.
    static constexpr char32_t kDirectFirst = 0x20, kDirectLast = 0x17F;
    static constexpr std::string_view kFontSet = "inter-4.1";

private:
    static constexpr std::size_t kKernLetters = 0x7F - kDirectFirst; // printable ASCII

    std::size_t styleIndex(TextStyleId style) const noexcept
    {
        const auto index = static_cast<std::size_t>(style);
        return index < styleCount_ ? index : static_cast<std::size_t>(baseTextStyle(style));
    }

    struct StyleGlyphs
    {
        std::array<Glyph, kDirectLast - kDirectFirst + 1> direct{};
        std::vector<std::pair<char32_t, Glyph>> symbols; // sorted by code point
        std::vector<std::int8_t> kerning;                // 1/256 em, indexed by left and right code point
    };

    std::array<StyleGlyphs, static_cast<std::size_t>(TextStyleId::Count)> styles_{};
    std::array<StyleMetrics, static_cast<std::size_t>(TextStyleId::Count)> metrics_{};
    std::vector<std::uint8_t> pixels_;
    int width_ = 0, height_ = 0;
    std::size_t styleCount_ = kBaseTextStyles;
    bool fitted_ = false; // format 5 on: layout() fits runs of glyphs (v1's formats draw as v1 did)
    float scale_ = 1;
    std::uint64_t key_ = 0;
    std::string path_;
};
} // namespace gui
