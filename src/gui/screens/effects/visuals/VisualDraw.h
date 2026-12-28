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

// Distortion clamps the first part of its knob range to 50 Hz. A finger starts at
// the audible edge, so neither pickup nor reversal has to traverse that flat region.
struct BandPlot
{
    static constexpr float floor = 0.13264667f; // log10(50 / 20) / 3
    float left, right, top, bottom;
    explicit BandPlot(RectF r) : left(r.x + 78), right(r.right() - 24), top(r.y + 32), bottom(r.bottom() - 30) {}
    static float position(float v) { return std::max(0.0f, (v - floor) / (1 - floor)); }
    static float value(float pos) { return pos <= 0 ? 0 : floor + pos * (1 - floor); }
    float travel() const { return (right - left) * (1 - floor); }
    float x(float v) const { return left + std::max(floor, v) * (right - left); }
    float y(int i) const { return i == 0 ? top - 4 : bottom - 6; }
};
void drawBand(DrawList&, const UiContext&, RectF, float low, float high, int grabbed, std::uint32_t colour);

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

// Leave 82% of each gesture for the times up to 400 ms. The attack grid
// begins with 20 steps through 1 ms. Release starts at 10 ms. Both curves
// accelerate continuously through the join and keep the full encoder ranges.
struct TimingPoints
{
    float start, turn;
    std::array<float, 2> travel, x, y;
    static constexpr float knee = 0.82f;
    static constexpr float at400(bool release) { return release ? 390.0f / 3990 : 418.0f / 1018; }
    // Match the short-time curve's slope at 400 ms in the tail's local coordinates.
    static constexpr float tailSlope(float limit) { return 1.5f * limit * (1 - knee) / knee; }
    static float position(float v, bool release)
    {
        if (v == 0 || v == 1)
            return v;
        const float limit = at400(release);
        if (v <= limit)
            return knee * (std::sqrt(0.25f + 2 * v / limit) - 0.5f);
        const float slope = tailSlope(limit);
        const float d = v - limit;
        const float t = 2 * d / (slope + std::sqrt(slope * slope + 4 * (1 - limit - slope) * d));
        return knee + (1 - knee) * t;
    }
    static float value(float pos, bool release)
    {
        if (pos == 0 || pos == 1)
            return pos;
        const float limit = at400(release);
        if (pos <= knee)
        {
            const float t = pos / knee;
            return limit * t * (0.5f + 0.5f * t);
        }
        const float slope = tailSlope(limit);
        const float t = (pos - knee) / (1 - knee);
        return limit + t * (slope + (1 - limit - slope) * t);
    }
    TimingPoints(RectF r, float attack, float release)
        : start(r.x + 48), turn(r.x + r.w * 0.5f), travel{turn - start - 112, r.right() - turn - 128},
          x{start + 64 + travel[0] * position(attack, false),
            turn + 80 + travel[1] * position(release, true)},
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
