// Drawing helpers shared by the visual renderers (screens/effects.md "Visual kinds"; v1 visuals/VisualDraw.h). The
// DrawList carries rounded rectangles and text only, so a curve is cached as rectangles: each segment of the polyline
// becomes 1–16 small stroke rectangles (about 3 lpx long and at least the stroke width wide, so steep and flat parts
// look equally thick) and each column a 12–16 % fill rectangle to the baseline. The cache is rebuilt only when the
// model changes; appending it is a copy.
#pragma once

#include "gui/render/DrawList.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gui::screens::fxvis
{
namespace tk = ::gui::tokens;

void drawSpace(DrawList&, const UiContext&, RectF, float preDelay, float size, std::uint32_t colour, float phase);
void drawDrive(DrawList&, const UiContext&, RectF, float drive, float tone, std::uint32_t colour);
void drawBand(DrawList&, const UiContext&, RectF, float low, float high, std::uint32_t colour);

// Logarithmic frequency axis after the delay filter's bilinear transform. This leaves
// a visible roll-off even at 20 kHz. The cutoff dot and its drag use the same scale.
struct TonePlot
{
    float left, right, top, bottom, split;
    explicit TonePlot(RectF r)
        : left(r.x + 64), right(r.right() - 228), top(r.y + 28), bottom(r.bottom() - 38),
          split(r.right() - 200) {}
    static float warped(float hz);
    static float cut(float v);
    static float position(float v);
    static float value(float position);
    float x(float logHz) const { return left + (right - left) * ((logHz + 3) / 7); }
    float y() const { return top + (bottom - top) * (3.0103f / 18); }
};
void drawTone(DrawList&, const UiContext&, RectF r, float cutoff, float mix, std::uint32_t colour,
              bool grabbed);

// A and R get separate, non-overlapping time ranges. Use the same logarithmic scale
// for drawing and pickup. The first parameter step takes about 4 and 2 panel pixels
// respectively, so even the shortest time responds just beyond the drag threshold.
struct TimingPoints
{
    float start, turn;
    std::array<float, 2> travel, x, y;
    static float position(float v, bool release)
    {
        const float span = release ? 256.0f : 100.0f;
        return std::log1p(v * span) / std::log1p(span);
    }
    static float value(float pos, bool release)
    {
        if (pos == 0 || pos == 1)
            return pos;
        const float span = release ? 256.0f : 100.0f;
        return std::expm1(pos * std::log1p(span)) / span;
    }
    TimingPoints(RectF r, float attack, float release)
        : start(r.x + 48), turn(r.x + r.w * 0.5f), travel{turn - start - 234, r.right() - turn - 264},
          x{start + 164 + travel[0] * position(attack, false),
            turn + 210 + travel[1] * position(release, true)},
          y{r.bottom() - 30, r.y + 30} {}
};
void drawTiming(DrawList&, const UiContext&, RectF, const TimingPoints&, int grabbed, std::uint32_t colour);
void drawCrush(DrawList&, const UiContext&, RectF, float rate, float depth, std::uint32_t colour);

// One layout for the audible envelope and the touch points, including locked or automated values.
// Leave a finger-width on either side of each bend at the shortest time, even at zero depth.
inline constexpr float kDuckStart = 256, kDuckMinSegment = 158;
inline constexpr float kAttackTravel = 210, kReleaseTravel = 448;
struct DuckPoints
{
    float top, floor, attack, release;
    DuckPoints(RectF r, const VisualModel& m)
        : top(r.y + 20), floor(top + (r.h - 40) * std::clamp(m.duckDepth, 0.0f, 1.0f)),
          attack(kDuckStart + kDuckMinSegment + kAttackTravel * std::clamp(m.attackFraction / 0.2f, 0.0f, 1.0f)),
          release(attack + kDuckMinSegment +
                  kReleaseTravel * std::clamp((m.releaseFraction - 0.05f) / 0.6f, 0.0f, 1.0f)) {}
};

class Polyline
{
public:
    explicit Polyline(std::size_t points = 257);
    // (xs[i], ys[i]), i < n; fillTo = baseline of the fill (NaN = no fill).
    void build(const float* xs, const float* ys, int n, float width, float fillTo);
    void emit(DrawList&, std::uint32_t stroke, std::uint32_t fill) const;
    std::size_t rects() const noexcept { return stroke_.size() + fill_.size(); }

private:
    std::vector<RectF> stroke_, fill_;
};

// The visual zone's inset box (bg, radius 6).
void zoneBox(DrawList&, const tk::Palette&, RectF zone);
// Log-frequency x of f (20 Hz … 20 kHz across x0…x1).
inline float logX(float f, float x0, float x1) noexcept
{
    return x0 + (std::log10(std::max(f, 1.0f)) - 1.30103f) / 3.0f * (x1 - x0);
}
// 100 / 1K / 10K grid lines with captions.
void freqGrid(DrawList&, const tk::Palette&, float x0, float x1, float y0, float y1);
// A 1 lpx line between two points (axis-aligned only).
inline void hline(DrawList& dl, float xa, float xb, float y, std::uint32_t c, float w = 1)
{
    dl.fill({xa, y - w / 2, xb - xa, w}, c);
}
inline void vline(DrawList& dl, float x, float ya, float yb, std::uint32_t c, float w = 1)
{
    dl.fill({x - w / 2, ya, w, yb - ya}, c);
}
// The slot ink with the model's opacity applied.
inline std::uint32_t ink(const VisualModel& m, const tk::Palette& p, float alpha = 1) noexcept
{
    return theme::withOpacity(m.colour != 0 ? m.colour : p.accent, alpha * m.opacity);
}
} // namespace gui::screens::fxvis
