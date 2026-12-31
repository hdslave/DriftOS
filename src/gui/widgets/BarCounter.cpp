#include "gui/widgets/BarCounter.h"

#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace gui
{
namespace
{
// Sizes in whole pixels of the SP-16's 800 × 480 panel: marks this small blur off its grid.
constexpr float px = 1.6f;
constexpr int kGroup = 4;              // bars 1–4, 5–8: as the panel's BAR keys count them
constexpr int kCellW = 8, kCellH = 3;  // the widest a cell gets (a SHIFT header leaves less room)
constexpr int kGap = 2, kGroupGap = 5; // between cells, between the groups
constexpr int kWideGap = 3;            // between the four cells of 4 BARS
constexpr int kMarkGap = 1, kMarkH = 2;

struct Inks
{
    std::uint32_t past;
    std::uint32_t greenDim, greenActive;
    std::uint32_t blueDim, blueActive;
};

std::uint32_t muted(std::uint32_t surface, std::uint32_t ink, float f) noexcept
{
    return (surface & 0xFF000000u) | (theme::mix(surface, ink, f) & 0x00FFFFFFu);
}

// 4-bar mode uses blue; 8-bar mode uses green for bars 1–4 and blue for bars 5–8 (NOIR stays monochrome).
// Enabled bars use a muted bank colour on surface1; the playing bar uses the full bank colour.
Inks inks(const theme::tk::Palette& p) noexcept
{
    const bool dark = draw::flatFaces(p) && ! p.noir;
    const std::uint32_t past = dark ? p.borderStrong : p.border;
    if (p.noir)
        return {past, p.borderStrong, p.play, p.borderStrong, p.play};
    const std::uint32_t green = p.play;
    const std::uint32_t blue = p.driftos ? theme::trackColour(p, 11) : p.accent;
    constexpr float kDimMix = 0.55f;
    return {past, muted(p.surface1, green, kDimMix), green, muted(p.surface1, blue, kDimMix), blue};
}

struct Grid
{
    int w;
    bool wide;
    float left;
    float top;

    int offset(int bar) const noexcept
    {
        return wide ? bar * (w + kWideGap) : bar * (w + kGap) + bar / kGroup * (kGroupGap - kGap);
    }

    RectF cellAt(int bar) const noexcept
    {
        return {(left + static_cast<float>(offset(bar))) * px, top * px, static_cast<float>(w) * px, kCellH * px};
    }
};

// One texture holds the two rows, with a transparent gap for the live digits.
// Keep its address stable across all sixteen steps so the beat animation
// never evicts the much larger background and glass from the texture cache.
struct BubbleCounter
{
    static constexpr int diameter = 6, gap = 13;
    static constexpr int width = theme::cloud::barWidth + 1;
    static constexpr int height = theme::cloud::beatHeight + gap + diameter;
    static constexpr int firstRow = (height - diameter) * width;
    static constexpr int inset = (width - theme::cloud::beatWidth) / 2;
    static_assert(width >= theme::cloud::beatWidth);
    std::array<std::uint32_t, width * height> pixels {};
    std::array<ImageRect, 2> changed {};
    Image image {pixels.data(), width, height, width, 0, {}, true};
    const std::uint32_t* previous = nullptr;
    int cellWidth = 0, offset = 0;
    BarCounterModel last {};

    // At six pixels the reflection needs a distinct white point, a darker
    // equator and a coloured crescent at the foot. Keep the rim translucent.
    struct Glass
    {
        std::uint32_t rim, cap, shade, foot;
    };
    static constexpr Glass mint {0xff08605d, 0xffacfff0, 0xff159f96, 0xff65efd0};
    static constexpr Glass ocean {0xff154b7f, 0xffb4e3ff, 0xff236bab, 0xff66b6ef};
    static constexpr Glass lime {0xff347405, 0xfff2ff9c, 0xff70cd00, 0xffa2ef19};
    static constexpr Glass cyan {0xff0055bc, 0xffecffff, 0xff00bfff, 0xff17dfff};
    static constexpr Glass paused {0xff052b4c, 0xff9cd3f4, 0xff104974, 0xff052b4c};
    static constexpr Glass empty {0xa9327797, 0xffedffff, 0x70a9e6fc, 0x92edffff};

    void paint(int x, int cell, int fill, const Glass& glass)
    {
        auto* row = pixels.data() + firstRow;
        const auto [rim, cap, shade, foot] = glass;
        const auto edge = theme::withOpacity(rim, 0.46f);
        constexpr auto white = 0xffffffffu;
        const std::uint32_t bead[diameter][diameter] {
            {0, edge, rim, rim, edge, 0},
            {edge, white, cap, cap, shade, edge},
            {rim, cap, shade, shade, shade, rim},
            {rim, shade, shade, shade, foot, rim},
            {edge, shade, foot, foot, foot, edge},
            {0, edge, rim, rim, edge, 0},
        };
        // A short final bar has a tail. Even a single step keeps its pixel.
        const bool partial = fill > 0 && fill < cell;
        const int span = partial ? fill : cell;
        const int size = std::min(span, fill ? diameter : 4);
        const int left = x + (span - size) / 2;
        const int top = (diameter - size + 1) / 2;
        if (partial)
            for (int i = 0; i < cell; ++i)
                row[(diameter / 2) * width + x + i] = i < fill ? shade : empty.rim;
        if (size <= 2)
        {
            for (int i = 0; i < size; ++i)
            {
                row[width * 2 + x + i] = rim;
                row[width * 3 + x + i] = foot;
                row[width * 4 + x + i] = rim;
            }
            return;
        }
        // Drop the middle rows and columns symmetrically in the narrower SHIFT headers.
        const auto sample = [size](int i) { return i < (size + 1) / 2 ? i : i + diameter - size; };
        for (int j = 0; j < size; ++j)
            for (int i = 0; i < size; ++i)
                row[(top + j) * width + left + i] = size == 3 && i == 1 && j == 1 ? foot : bead[sample(j)][sample(i)];
    }

    void update(const Grid& grid, int left, const BarCounterModel& m, std::string_view position)
    {
        std::size_t count = 0;
        const auto* frame = theme::cloud::beatFrame(position);
        if (frame && frame != previous)
        {
            constexpr int w = theme::cloud::beatWidth, h = theme::cloud::beatHeight;
            for (int y = 0; y < h; ++y)
                std::copy_n(frame + y * w, w, pixels.data() + y * width + inset);
            previous = frame;
            changed[count++] = {inset, 0, w, h};
        }
        // The edit underline moves independently of both rows.
        if (grid.w != cellWidth || left != offset || m.bars != last.bars || m.steps != last.steps ||
            m.play != last.play || m.playing != last.playing)
        {
            cellWidth = grid.w;
            offset = left;
            last = m;
            std::fill(pixels.begin() + firstRow, pixels.end(), 0u);
            for (int bar = 0; bar < m.bars; ++bar)
            {
                const bool green = ! grid.wide && bar < kGroup;
                const int fill = static_cast<int>(std::lround(BarCounter::filled(grid.cellAt(bar), m.steps, bar) / px));
                const Glass& bank = bar == m.play ? (green ? lime : cyan) : (green ? mint : ocean);
                const Glass& glass = fill == 0 ? empty : (bar == m.play && ! m.playing ? paused : bank);
                paint(left + grid.offset(bar), grid.w, fill, glass);
            }
            changed[count++] = {0, height - diameter, width, diameter};
        }
        if (count)
        {
            image.dirty = {changed.data(), count};
            ++image.serial;
        }
    }
};

Grid makeGrid(RectF slot, int bars) noexcept
{
    const int room = static_cast<int>(slot.w / px);
    const int gaps = (base::kBarsPerPattern - 2) * kGap + kGroupGap;
    const int narrow = std::clamp((room - gaps) / base::kBarsPerPattern, 1, kCellW);
    const int total = base::kBarsPerPattern * narrow + gaps;
    const bool wide = bars <= kGroup;
    const int w = wide ? (total - (kGroup - 1) * kWideGap) / kGroup : narrow;
    const float left = std::round((slot.x + slot.w / 2) / px - static_cast<float>(total) / 2);
    // The mark ends a pixel above the slot's lower edge.
    const float top = std::round(slot.bottom() / px) - 1 - kMarkH - kMarkGap - kCellH;
    return {w, wide, left, top};
}
} // namespace

RectF BarCounter::cell(RectF slot, int bars, int bar) noexcept
{
    return makeGrid(slot, bars).cellAt(bar);
}

RectF BarCounter::viewMark(RectF c) noexcept
{
    return {c.x, c.bottom() + kMarkGap * px, c.w, kMarkH * px};
}

float BarCounter::filled(RectF c, int steps, int bar) noexcept
{
    const int inBar = std::clamp(steps - bar * base::kStepsPerBar, 0, base::kStepsPerBar);
    if (inBar <= 0)
        return 0.0f;
    if (inBar >= base::kStepsPerBar)
        return c.w;
    // Whole pixels, and at least one of them for a bar that plays at all.
    return std::ceil(c.w / px * static_cast<float>(inBar) / base::kStepsPerBar - 0.01f) * px;
}

void BarCounter::build(DrawList& dl, const theme::tk::Palette& p, RectF slot, const BarCounterModel& m,
                       std::string_view position)
{
    const auto grid = makeGrid(p.cloudPop ? theme::cloud::barStrip(slot) : slot, m.bars);
    if (p.cloudPop && m.bars > 0 && m.bars <= base::kBarsPerPattern)
    {
        static BubbleCounter bubbles;
        const float x = std::round((slot.x + slot.w / 2) / px) - BubbleCounter::width / 2;
        const float h = BubbleCounter::height * px;
        bubbles.update(grid, static_cast<int>(grid.left - x), m, position);
        dl.image({x * px, grid.cellAt(0).bottom() - h, BubbleCounter::width * px, h}, bubbles.image, p.onAccent);
        if (m.shown >= 0 && m.shown < m.bars)
            dl.fill(viewMark(grid.cellAt(m.shown)), p.accent, px);
        return;
    }
    const auto ink = inks(p);
    for (int bar = 0; bar < m.bars; ++bar)
    {
        const auto c = grid.cellAt(bar);
        const float w = filled(c, m.steps, bar);
        const bool greenBank = m.bars > kGroup && bar < kGroup;
        const std::uint32_t dim = greenBank ? ink.greenDim : ink.blueDim;
        const std::uint32_t active = greenBank ? ink.greenActive : ink.blueActive;
        if (w < c.w)
            dl.fill({c.x + w, c.y + px, c.w - w, px}, ink.past);
        if (w > 0)
            dl.fill({c.x, c.y, w, c.h}, bar != m.play ? dim : m.playing ? active : p.text1);
        if (bar == m.shown)
            dl.fill(viewMark(c), p.accent);
    }
}
} // namespace gui
