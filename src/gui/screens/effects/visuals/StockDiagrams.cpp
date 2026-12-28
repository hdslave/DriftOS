// Display-only illustrations for the STOCK touch views. No audio capture or changes to the signal path.
#include "gui/screens/effects/visuals/VisualDraw.h"

#include "base/Limits.h"
#include <array>

namespace gui::screens::fxvis
{
namespace
{
constexpr float kTau = 6.28318530718f;
constexpr float kRate = static_cast<float>(base::kEngineRate);
struct Point
{
    float x, y;
};

// Split on the shorter axis so steep clip transitions and almost horizontal rays stay inexpensive.
void line(DrawList& dl, Point a, Point b, std::uint32_t colour, float width = 2)
{
    const float dx = b.x - a.x, dy = b.y - a.y;
    const int n = std::max(1, static_cast<int>(std::ceil(std::min(std::abs(dx), std::abs(dy)) / 1.6f)));
    const float sx = dx / static_cast<float>(n), sy = dy / static_cast<float>(n);
    for (int i = 0; i < n; ++i)
    {
        dl.fill({a.x + std::min(0.0f, sx) - width / 2, a.y + std::min(0.0f, sy) - width / 2,
                 std::abs(sx) + width, std::abs(sy) + width}, colour);
        a.x += sx;
        a.y += sy;
    }
}

float hz(float value)
{
    return std::clamp(20 * std::pow(1000.0f, value), 50.0f, 20000.0f);
}

float pole(float cutoff)
{
    return std::exp(-kTau * cutoff / kRate);
}
} // namespace

float TonePlot::warped(float hz)
{
    return std::log(std::tan(0.5f * kTau * hz / kRate));
}

float TonePlot::cut(float v)
{
    // Same 1,000 cutoff steps as HI CUT on the insert and bus.
    const float step = std::floor(999 * std::clamp(v, 0.0f, 1.0f));
    return warped(2000 * std::pow(10.0f, step / 999));
}

float TonePlot::position(float v)
{
    return (cut(v) - warped(2000)) / (warped(20000) - warped(2000));
}

float TonePlot::value(float position)
{
    if (position <= 0 || position >= 1)
        return position;
    const float w = warped(2000) + position * (warped(20000) - warped(2000));
    return std::log10(std::atan(std::exp(w)) * (kRate / (1000 * kTau)));
}

void drawTone(DrawList& dl, const UiContext& ctx, RectF r, float cutoff, float mix, std::uint32_t colour,
              bool grabbed)
{
    const auto& p = ctx.palette;
    zoneBox(dl, p, r);
    const TonePlot t(r);
    const float fc = t.cut(cutoff), cx = t.x(fc), cy = t.y(), h = t.bottom - t.top;
    constexpr std::string_view levels[] = {"0 dB", "-6", "-12", "-18"};
    for (int i = 0; i < 4; ++i)
    {
        const float y = t.top + h * static_cast<float>(i) / 3;
        dl.text(t.left - 12, CapMid{y}, Align::Right, TextStyleId::Caption, p.text3, levels[i]);
        hline(dl, t.left, t.right, y, i == 3 ? p.borderStrong : p.border);
    }
    static const float ticks[] = {t.warped(1000), t.warped(2000), t.warped(5000), t.warped(10000),
                                  t.warped(15000), t.warped(18000), t.warped(20000), t.warped(21500)};
    constexpr std::string_view labels[] = {"1k", "2k", "5k", "10k", "15k", "18k", "20k", "21.5k"};
    for (std::size_t i = 0; i < std::size(ticks); ++i)
    {
        const float x = t.x(ticks[i]);
        vline(dl, x, t.bottom, t.bottom + 6, p.text3, 2);
        dl.text(x, CapMid{t.bottom + 21}, Align::Centre, TextStyleId::Caption, p.text2, labels[i]);
    }
    // First-order low-pass magnitude is 1 / sqrt(1 + (tan(pi*f/fs) / tan(pi*fc/fs))^2).
    // Show the response of the echo even at 0% mix so it can be shaped before fading it in.
    constexpr int count = 256;
    static const auto squared = []
    {
        std::array<float, count + 1> bins{};
        for (int i = 0; i <= count; ++i)
            bins[i] = std::exp(-6.0f + 14.0f * static_cast<float>(i) / count);
        return bins;
    }();
    const auto shade = theme::withOpacity(colour, 0.16f);
    const float invCut = std::exp(-2 * fc);
    {
        DrawList::Together batch(dl);
        Point prev{};
        for (int i = 0; i <= count; ++i)
        {
            const float db = 10 * std::log10(1 + squared[i] * invCut);
            const Point pt{t.left + (t.right - t.left) * static_cast<float>(i) / count,
                           t.top + h * std::min(db / 18, 1.0f)};
            if (i > 0)
            {
                const float y = (prev.y + pt.y) / 2;
                dl.fill({prev.x, y, pt.x - prev.x, t.bottom - y}, shade);
                if (prev.y < t.bottom)
                    line(dl, prev, pt, colour, 3.5f);
            }
            prev = pt;
        }
        vline(dl, cx, cy, t.bottom, colour, 2);
    }
    const float radius = grabbed ? 19 : 15;
    const RectF dot{cx - radius, cy - radius, 2 * radius, 2 * radius};
    dl.fill(dot, p.bg, radius);
    dl.stroke(dot, colour, 3, radius);
    dl.fill({cx - 6, cy - 6, 12, 12}, p.text1, 6);

    // The delay adds its wet path up to 75%, then attenuates the dry path.
    vline(dl, t.split, r.y + 14, r.bottom() - 14, p.borderStrong, 2);
    const auto bar = [&](float x, std::string_view label, float gain, std::uint32_t ink)
    {
        const float y = t.bottom - h * gain;
        dl.fill({x - 21, t.top, 42, h}, p.surface2, 4);
        if (gain > 0)
            dl.fill({x - 21, y, 42, t.bottom - y}, theme::withOpacity(ink, 0.65f), 3);
        hline(dl, x - 22, x + 22, y, ink, 4);
        dl.text(x, CapMid{t.bottom + 21}, Align::Centre, TextStyleId::Label, p.text1, label);
    };
    bar(t.split + 48, "DRY", std::min(1.0f, 4 * (1 - mix)), p.mod);
    bar(t.split + 126, "WET", std::min(1.0f, mix / 0.75f), colour);
    const float rail = r.right() - 18, y = r.y + 16 + (1 - mix) * (r.h - 32);
    vline(dl, rail, r.y + 16, r.bottom() - 16, p.borderStrong, 3);
    dl.fill({rail - 6, y - 11, 12, 22}, p.mod, 5);
}

// A normalized gain-reduction envelope. The end of the input pulse stays fixed so moving
// the attack point does not move the release point. Both lengths use the same scale as touch.
void drawTiming(DrawList& dl, const UiContext& ctx, RectF r, const TimingPoints& t, int grabbed,
                std::uint32_t colour)
{
    const auto& p = ctx.palette;
    zoneBox(dl, p, r);
    const float top = t.y[1], bottom = t.y[0];
    const auto shade = theme::withOpacity(colour, 0.14f);
    {
        DrawList::Together batch(dl);
        hline(dl, r.x + 16, r.right() - 16, top, p.borderStrong);
        hline(dl, r.x + 16, r.right() - 16, bottom, p.border);
        // The dashed step is the target attenuation during the pulse.
        for (const float x : {t.start, t.turn})
            for (float y = top; y < bottom; y += 14)
                vline(dl, x, y, std::min(y + 7, bottom), p.text3, 2);
        hline(dl, r.x + 16, t.start, top, colour, 3);
        dl.fill({t.x[0], top, t.turn - t.x[0], bottom - top}, shade);
        hline(dl, t.x[0], t.turn, bottom, colour, 3);
        hline(dl, t.x[1], r.right() - 16, top, colour, 3);
        static const auto shape = []
        {
            std::array<float, 129> points{};
            for (int i = 0; i <= 128; ++i)
                points[i] = (1 - std::exp(-3.5f * static_cast<float>(i) / 128)) / (1 - std::exp(-3.5f));
            return points;
        }();
        for (int i = 0; i < 2; ++i)
        {
            const float x = i == 0 ? t.start : t.turn;
            const float y = t.y[1 - i];
            Point prev{x, y};
            for (int j = 1; j <= 128; ++j)
            {
                const Point pt{x + (t.x[i] - x) * static_cast<float>(j) / 128, y + (t.y[i] - y) * shape[j]};
                dl.fill({prev.x, top, pt.x - prev.x, (pt.y + prev.y) / 2 - top}, shade);
                line(dl, prev, pt, colour, 3);
                prev = pt;
            }
        }
    }
    for (int i = 0; i < 2; ++i)
    {
        const float x = t.x[i], y = t.y[i], rad = i == grabbed ? 21 : 17;
        const RectF face{x - rad, y - rad, rad * 2, rad * 2};
        const auto c = i == 0 ? p.accent : p.mod;
        dl.fill(face, i == grabbed ? c : p.surface2, rad);
        dl.stroke(face, c, 2.5f, rad);
        dl.text(x, CapMid{y}, Align::Centre, TextStyleId::Label,
                i == grabbed ? (i == 0 ? p.onAccent : p.bg) : p.text1, i == 0 ? "A" : "R");
        for (float side : {-1.0f, 1.0f})
            for (float dy : {-6.0f, 6.0f})
                line(dl, {x + side * 27, y + dy}, {x + side * 33, y}, c, 2);
    }
}

// One fixed test signal makes the width of the held samples and the height of the
// quantization steps easy to compare. The display exaggerates subtleties below a pixel.
void drawCrush(DrawList& dl, const UiContext& ctx, RectF r, float rate, float depth, std::uint32_t colour)
{
    const auto& p = ctx.palette;
    zoneBox(dl, p, r);
    constexpr int n = 384;
    static const auto wave = []
    {
        std::array<float, n + 1> data{};
        for (int j = 0; j <= n; ++j)
        {
            const float phase = kTau * static_cast<float>(j) / n;
            data[j] = 0.68f * std::sin(3 * phase) + 0.24f * std::sin(7 * phase) + 0.08f * std::sin(13 * phase);
        }
        return data;
    }();
    // Keep several captures visible even at 44 Hz. Compress the amplitude resolution
    // into screen levels, keeping the crusher's square-root quantizer and OFF position.
    const int captures = static_cast<int>(std::round(9 * std::pow(n / 9.0f, rate)));
    constexpr int k24BitIndex = 16, kOffIndex = k24BitIndex + 1;
    const int index = std::clamp(static_cast<int>(std::nearbyint(depth * kOffIndex)), 0, kOffIndex);
    const int bits = index == k24BitIndex ? 24 : index + 1;
    const float levels = std::round(2 * std::exp2(0.36f * static_cast<float>(bits - 1)));
    const bool clean = index == kOffIndex && captures == n;
    const float x0 = r.x + 20, width = r.w - 40, mid = r.y + r.h / 2, amp = (r.h - 44) / 2;
    const auto sample = [&](int i)
    {
        const float v = wave[i];
        if (index == kOffIndex)
            return v;
        const float q = std::floor(std::sqrt(std::abs(v)) * levels) / levels;
        return std::copysign(q * q, v);
    };
    const auto shade = theme::withOpacity(colour, 0.20f);
    DrawList::Together batch(dl);
    hline(dl, x0, x0 + width, mid, p.borderStrong, 1.5f);
    if (! clean)
    {
        Point prev{x0, mid};
        for (int i = 1; i <= n; ++i)
        {
            const Point pt{x0 + width * static_cast<float>(i) / n, mid - amp * wave[i]};
            line(dl, prev, pt, p.text3, 1.5f);
            prev = pt;
        }
    }
    Point prev{x0, mid};
    for (int j = 0; j < captures; ++j)
    {
        const float x = x0 + width * static_cast<float>(j) / static_cast<float>(captures);
        const float nextX = x0 + width * static_cast<float>(j + 1) / static_cast<float>(captures);
        const float y = mid - amp * sample(j * n / captures);
        dl.fill({x, std::min(mid, y), nextX - x, std::abs(y - mid)}, shade);
        if (clean)
            line(dl, {x, y}, {nextX, mid - amp * wave[j + 1]}, colour, 3);
        else
        {
            if (prev.y != y)
                vline(dl, x, std::min(y, prev.y), std::max(y, prev.y), colour, 3);
            hline(dl, x, nextX, y, colour, 3);
        }
        prev = {x, y};
    }
}

void drawSpace(DrawList& dl, const UiContext& ctx, RectF r, float preDelay, float size, std::uint32_t colour,
               float phase)
{
    const auto& p = ctx.palette;
    zoneBox(dl, p, r);
    const float cx = r.x + r.w / 2, cy = r.y + r.h * 0.45f;
    const auto project = [&](float x, float y, float z) -> Point
    {
        const float scale = 1 / (1 + z * (0.38f + size * 2.6f));
        return {cx + x * (r.w / 2 - 22) * scale, cy + y * (r.h - 28) * (y < 0 ? 0.44f : 0.56f) * scale};
    };
    const auto panel = [&](float z) -> RectF
    {
        const auto a = project(-1, -1, z), b = project(1, 1, z);
        return {a.x, a.y, b.x - a.x, b.y - a.y};
    };
    const auto rear = panel(1);
    const auto rail = theme::mix(p.bg, colour, 0.39f);
    const auto seam = theme::mix(p.bg, colour, 0.20f);
    dl.fill(panel(0), theme::withOpacity(colour, 0.055f), 4);
    dl.fill(rear, theme::withOpacity(colour, 0.08f), 3);
    {
        DrawList::Together batch(dl);
        for (int j = 0; j <= 8; ++j)
        {
            const float x = static_cast<float>(j) / 4 - 1;
            const auto c = j % 8 == 0 ? rail : seam;
            line(dl, project(x, 1, 0), project(x, 1, 1), c);
            if (j % 2 == 0)
                line(dl, project(x, -1, 0), project(x, -1, 1), c);
        }
        for (int side : {-1, 1})
        {
            const float x = static_cast<float>(side);
            for (float y : {-0.55f, 0.55f})
                line(dl, project(x, y, 0), project(x, y, 1), seam);
            for (int i = 0; i < 4; ++i)
            {
                const float z = static_cast<float>(i) * 0.25f;
                const auto a = project(x, -0.47f, z + 0.06f), b = project(x, 0.47f, z + 0.19f);
                dl.fill({std::min(a.x, b.x), b.y - (b.y - cy) * 1.8f, std::abs(a.x - b.x), (b.y - cy) * 1.8f},
                        theme::withOpacity(colour, 0.10f));
            }
        }
    }
    for (int i = 0; i <= 4; ++i)
        dl.stroke(panel(static_cast<float>(i) * 0.25f), i == 4 ? rail : seam, 2, 2);

    // The emitter travels across the room. Draw successive wavefronts in perspective on the floor.
    static const auto circle = []
    {
        std::array<Point, 65> pts{};
        for (int j = 0; j <= 64; ++j)
        {
            const float angle = kTau * static_cast<float>(j) / 64;
            pts[j] = {std::cos(angle), std::sin(angle)};
        }
        return pts;
    }();
    const float x = (preDelay - 0.5f) * 1.44f;
    const auto src = project(x, 0, 0.42f), foot = project(x, 1, 0.42f);
    {
        DrawList::Together batch(dl);
        for (int ring = 0; ring < 3; ++ring)
        {
            const float t = std::fmod(phase + static_cast<float>(ring) / 3, 1.0f);
            const auto c = theme::mix(p.bg, colour, 0.15f + 0.8f * (1 - t));
            Point last{};
            for (int j = 0; j <= 64; ++j)
            {
                const float px = x + 0.83f * t * circle[j].x;
                const auto pt = project(std::clamp(px, -1.0f, 1.0f), 1, 0.42f + 0.41f * t * circle[j].y);
                if (j > 0)
                    line(dl, last, pt, c, 2.5f);
                last = pt;
            }
        }
        vline(dl, src.x, src.y, foot.y, colour, 2);
        hline(dl, foot.x - 9, foot.x + 9, foot.y, p.text1, 3);
    }
    for (int i = 1; i <= 2; ++i)
    {
        const float t = std::fmod(phase + static_cast<float>(i) / 2, 1.0f);
        const float rad = 13 + 34 * t;
        dl.stroke({src.x - rad, src.y - rad, 2 * rad, 2 * rad}, theme::withOpacity(colour, 0.7f * (1 - t)), 2, rad);
    }
    dl.fill({src.x - 12, src.y - 12, 24, 24}, colour, 12);
    dl.fill({src.x - 5, src.y - 5, 10, 10}, p.text1, 5);
}

void drawDrive(DrawList& dl, const UiContext& ctx, RectF r, float drive, float tone, std::uint32_t colour)
{
    const auto& p = ctx.palette;
    zoneBox(dl, p, r);
    const float mid = r.y + r.h / 2 + 12, h = r.h / 2 - 32;
    const float x = r.x + 24, w = r.w * 0.4f - 48, right = x + w + 48, width = r.right() - right - 24;
    dl.text(x, CapMid{r.y + 21}, Align::Left, TextStyleId::Caption, p.text2, "TRANSFER");
    dl.text(right, CapMid{r.y + 21}, Align::Left, TextStyleId::Caption, p.text2, "TEST WAVE");
    vline(dl, right - 24, r.y + 16, r.bottom() - 16, p.borderStrong);
    const float gain = std::pow(10.0f, 2 * drive), blend = std::min(2 * drive, 1.0f);
    const auto clip = [&](float input)
    {
        const float v = std::clamp(input * gain, -1.0f, 1.0f);
        const float soft = v * (1.5f - 0.5f * v * v), t = 1 - std::abs(soft);
        return 0.7f * (soft + blend * t * t * t * (v * v * v - soft));
    };
    DrawList::Together batch(dl);
    hline(dl, x, x + w, mid, p.borderStrong);
    hline(dl, right, right + width, mid, p.borderStrong);
    vline(dl, x + w / 2, mid - h, mid + h, p.borderStrong);
    for (int i = 0; i < 20; ++i)
    {
        const float t = static_cast<float>(i) / 20;
        line(dl, {x + t * w, mid + (1 - 2 * t) * h}, {x + (t + 0.025f) * w, mid + (0.95f - 2 * t) * h}, p.text3);
    }
    for (const float sign : {-1.0f, 1.0f})
    {
        const float y = mid + sign * 0.7f * h;
        hline(dl, x, x + w, y, p.border);
        hline(dl, right, right + width, y, p.border);
    }
    Point prev{};
    for (int i = 0; i <= 192; ++i)
    {
        const float t = static_cast<float>(i) / 192;
        const Point pt{x + t * w, mid - h * clip(2.5f * t - 1.25f)};
        if (i > 0)
            line(dl, prev, pt, colour, 3.5f);
        prev = pt;
    }
    // Periodic one-pole state avoids a startup transient in the two-cycle test signal.
    constexpr int period = 128;
    static const auto sine = []
    {
        std::array<float, period> table{};
        for (int i = 0; i < period; ++i)
            table[i] = std::sin(kTau * static_cast<float>(i) / period);
        return table;
    }();
    const float a = pole(hz(tone));
    float wet = 0;
    for (float sample : sine)
        wet = a * wet + (1 - a) * clip(sample);
    wet /= 1 - std::pow(a, static_cast<float>(period));
    const auto fill = theme::withOpacity(colour, 0.18f);
    Point reference{};
    for (int i = 0; i <= 2 * period; ++i)
    {
        const float dry = sine[i % period], px = right + width * static_cast<float>(i) / (2 * period);
        wet = a * wet + (1 - a) * clip(dry);
        const Point pt{px, mid - wet * h}, input{px, mid - dry * h};
        if (i > 0)
        {
            dl.fill({prev.x, std::min(mid, pt.y), px - prev.x, std::abs(pt.y - mid)}, fill);
            line(dl, reference, input, p.text3, 1.5f);
            line(dl, prev, pt, colour, 3.5f);
        }
        reference = input;
        prev = pt;
    }
}

void drawBand(DrawList& dl, const UiContext& ctx, RectF r, float low, float high, int grabbed, std::uint32_t colour)
{
    const auto& p = ctx.palette;
    zoneBox(dl, p, r);
    const BandPlot band(r);
    const float x0 = band.left, x1 = band.right, top = band.top, bottom = band.bottom;
    constexpr std::string_view labels[] = {"0 dB", "-12", "-24", "-36", "-48"};
    for (int i = 0; i <= 4; ++i)
        dl.text(x0 - 10, CapMid{top + (bottom - top) * static_cast<float>(i) / 4}, Align::Right,
                TextStyleId::Caption, p.text3, labels[i]);
    freqGrid(dl, p, x0, x1, r.y, r.bottom());
    const float a = pole(hz(low)), b = pole(hz(high));
    const float a2 = a * a, lowTerm = (1 - a) * (1 - a), highTerm = (1 - b) * (1 - b);
    const float lx = band.x(low), hx = band.x(high);
    const auto fill = theme::withOpacity(colour, 0.17f);
    static const auto frequencies = []
    {
        std::array<float, 257> d{};
        for (int i = 0; i <= 256; ++i)
        {
            const float f = 20 * std::pow(1000.0f, static_cast<float>(i) / 256);
            const float sinHalf = std::sin(0.5f * kTau * f / kRate);
            d[i] = 4 * sinHalf * sinHalf;
        }
        return d;
    }();
    {
        DrawList::Together batch(dl);
        for (int i = 0; i <= 4; ++i)
            hline(dl, x0, x1, top + (bottom - top) * static_cast<float>(i) / 4, p.border);
        // Magnitude squared of (1 - LP(lo)) * LP(hi). Keep each pole on its own side even if crossed.
        Point prev{};
        for (int i = 0; i <= 256; ++i)
        {
            const float t = static_cast<float>(i) / 256;
            const float d = frequencies[i];
            const float hp = a2 * d / (lowTerm + a * d);
            const float lp = highTerm / (highTerm + b * d);
            const float drop = std::clamp(-10 * std::log10(std::max(hp * lp, 1e-8f)) / 48, 0.0f, 1.0f);
            const Point pt{x0 + t * (x1 - x0), top + drop * (bottom - top)};
            if (i > 0)
            {
                dl.fill({prev.x, pt.y, pt.x - prev.x, bottom - pt.y}, fill);
                line(dl, prev, pt, colour, 3.5f);
            }
            prev = pt;
        }
    }
    vline(dl, lx, top - 10, bottom, p.accent, 2);
    vline(dl, hx, top, bottom, p.mod, 2);
    for (int i = 0; i < 2; ++i)
    {
        const float cx = i == 0 ? lx : hx, cy = band.y(i);
        const float radius = grabbed == i ? 18 : 13;
        const auto c = i == 0 ? p.accent : p.mod;
        dl.fill({cx - radius, cy - radius, 2 * radius, 2 * radius}, c, radius);
        hline(dl, cx - 7, cx + 7, cy, p.bg, 3);
    }
}
} // namespace gui::screens::fxvis
