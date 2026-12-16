#include "gui/screens/mixer/StereoPainter.h"

#include "gui/screens/mixer/MasterMeterRamp.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
namespace
{
constexpr float kPi = 3.14159265f;
constexpr int kUnit = 32; // radii in 1/32 pixel

std::uint64_t nextSerial() noexcept
{
    static std::uint64_t serials = 0;
    return ++serials;
}
// a + (b − a) · f / 256 in every channel, opaque.
std::uint32_t blended(std::uint32_t a, std::uint32_t b, std::uint32_t f) noexcept
{
    const std::uint32_t g = 256 - f;
    const std::uint32_t rb = ((a & 0xFF00FFu) * g + (b & 0xFF00FFu) * f) >> 8 & 0xFF00FFu;
    const std::uint32_t mid = ((a & 0x00FF00u) * g + (b & 0x00FF00u) * f) >> 8 & 0x00FF00u;
    return 0xFF000000u | rb | mid;
}
std::uint32_t part(float f) noexcept
{
    return static_cast<std::uint32_t>(std::clamp(f, 0.0f, 1.0f) * 256.0f + 0.5f);
}
// How much of a pixel `d` pixels from the middle of a line `wide` pixels across is covered.
float lineCover(float d, float wide) noexcept
{
    return std::clamp(0.5f * (wide + 1.0f) - std::abs(d), 0.0f, 1.0f);
}
// Up to 40° in phase, at 54° the edge's, from 84° the opposite's.
using DirectionInks = StereoPainter::DirectionInks;
DirectionInks directionInks(const StereoPainter::Inks& k) noexcept
{
    const auto eased = [](float t) { return t * t * (3.0f - 2.0f * t); };
    DirectionInks out {};
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        const float d = 0.25f * static_cast<float>(i);
        out[i] = d <= 40.0f  ? k.inPhase
                 : d < 54.0f ? blendInk(k.inPhase, k.edge, eased((d - 40.0f) / 14.0f))
                             : blendInk(k.edge, k.opposite, eased(std::min((d - 54.0f) / 30.0f, 1.0f)));
    }
    return out;
}
// `t`: the way to the picture's edge. Near its middle every direction has the in-phase ink.
std::uint32_t inkAt(const DirectionInks& inks, float degrees, float t) noexcept
{
    const auto ink = inks[static_cast<std::size_t>(std::clamp(std::abs(degrees) * 4.0f + 0.5f, 0.0f, 360.0f))];
    const float f = std::clamp((t - 0.05f) / 0.25f, 0.0f, 1.0f);
    return blended(inks[0] | 0xFF000000u, ink, part(f * f * (3.0f - 2.0f * f)));
}
} // namespace

void StereoPainter::setup(const Inks& inks, float scale, float rangeDb)
{
    scale = std::clamp(scale, 0.25f, 1.0f);
    if (scale == scale_ && rangeDb == rangeDb_ && inks == inks_)
        return;
    const bool resized = scale != scale_;
    inks_ = inks;
    scale_ = scale;
    rangeDb_ = rangeDb;
    if (resized)
    {
        fieldW_ = static_cast<int>(std::lround(kFieldW * scale));
        fieldH_ = static_cast<int>(std::lround(kFieldH * scale));
        side_ = static_cast<int>(std::lround(kScopeSide * scale));
        const auto field = static_cast<std::size_t>(fieldW_) * static_cast<std::size_t>(fieldH_);
        const auto square = static_cast<std::size_t>(side_) * static_cast<std::size_t>(side_);
        spots_.assign(field, {});
        rows_.assign(static_cast<std::size_t>(fieldH_), {});
        fieldGround_.assign(field, 0);
        fieldInk_.assign(field, 0);
        scopeGround_.assign(square, 0);
        scopeInk_.assign(square, 0);
        glow_.assign(square, 0);
    }
    const auto inksOut = directionInks(inks_);
    setupField(inksOut);
    setupScope(inksOut);
    fieldPixels_ = fieldGround_;
    drawn_ = 0.0f;
    scopePixels_ = scopeGround_;
    fieldImage_ = {fieldPixels_.data(), static_cast<std::uint16_t>(fieldW_), static_cast<std::uint16_t>(fieldH_),
                   static_cast<std::uint16_t>(fieldW_), nextSerial(), {}};
    scopeImage_ = {scopePixels_.data(), static_cast<std::uint16_t>(side_), static_cast<std::uint16_t>(side_),
                   static_cast<std::uint16_t>(side_), nextSerial(), {}};
}

void StereoPainter::setupField(const DirectionInks& inks)
{
    const float cx = 0.5f * kFieldW * scale_, cy = kFieldH * scale_, radius = kFieldRadius * scale_;
    const auto face = inks_.face | 0xFF000000u;
    for (int y = 0; y < fieldH_; ++y)
    {
        const float dy = cy - (static_cast<float>(y) + 0.5f);
        const float half = std::sqrt(std::max((radius + 1.5f) * (radius + 1.5f) - dy * dy, 0.0f));
        auto& row = rows_[static_cast<std::size_t>(y)];
        row.first = std::clamp(static_cast<int>(cx - half), 0, fieldW_);
        row.last = std::clamp(static_cast<int>(cx + half) + 1, row.first, fieldW_);
        for (int x = 0; x < fieldW_; ++x)
        {
            const auto at = static_cast<std::size_t>(y * fieldW_ + x);
            const float dx = static_cast<float>(x) + 0.5f - cx, r = std::sqrt(dx * dx + dy * dy);
            const float degrees = StereoField::directionOf(dx, dy);
            const int angle = static_cast<int>(std::lround((degrees + 90.0f) * kAngles / 180.0f));
            spots_[at] = {static_cast<std::uint16_t>(std::clamp(angle, 0, kAngles)),
                          static_cast<std::uint16_t>(std::min(r * kUnit, 65535.0f))};
            // The grid: the edge, the rings, the ±45° lines, the base.
            float grid = lineCover(r - radius, 1.0f);
            if (r < radius)
            {
                for (float db = kFieldTopDb - kRingDb; db > kFieldTopDb - rangeDb_ + 3.0f; db -= kRingDb)
                    grid = std::max(grid, 0.55f * lineCover(r - radius * (1.0f + (db - kFieldTopDb) / rangeDb_), 1.0f));
                if (std::abs(degrees) < 80.0f)
                    grid = std::max(grid, 0.8f * lineCover((std::abs(dx) - dy) * 0.70710678f, 1.0f));
                grid = std::max(grid, lineCover(dy - 0.5f, 1.0f));
            }
            fieldGround_[at] = blended(face, inks_.grid, part(grid));
            // The fill: deeper toward the middle.
            const float t = std::min(r / radius, 1.0f);
            const float strength = inks_.light ? 0.45f + 0.5f * t : 0.28f + 0.72f * t;
            fieldInk_[at] = blended(face, inkAt(inks, degrees, t), part(strength));
        }
    }
}

void StereoPainter::setupScope(const DirectionInks& inks)
{
    const float c = 0.5f * static_cast<float>(side_);
    for (int y = 0; y < side_; ++y)
        for (int x = 0; x < side_; ++x)
        {
            const auto at = static_cast<std::size_t>(y * side_ + x);
            const float dx = static_cast<float>(x) + 0.5f - c, dy = c - (static_cast<float>(y) + 0.5f);
            const float out = (std::abs(dx) + std::abs(dy) - (c - 1.0f)) * 0.70710678f; // past the diamond's edge
            float grid = lineCover(out, 1.0f);
            if (out < 0.0f)
            {
                const float axis = std::min(std::abs(dx), std::abs(dy));                // MID and SIDE
                const float ways = std::abs(std::abs(dx) - std::abs(dy)) * 0.70710678f; // LEFT and RIGHT
                grid = std::max({grid, 0.4f * lineCover(axis, 1.0f), 0.7f * lineCover(ways, 1.0f)});
            }
            scopeGround_[at] = blended(inks_.face | 0xFF000000u, inks_.grid, part(grid));
            const float degrees = StereoField::directionOf(std::abs(dx), std::abs(dy));
            scopeInk_[at] = inkAt(inks, degrees, std::sqrt(dx * dx + dy * dy) / c);
        }
}

void StereoPainter::field(const StereoField& f) noexcept
{
    if (fieldPixels_.empty())
        return;
    // The curves as radii, and how much shorter than along the ray the way to each is where it runs steeply.
    const float radius = kFieldRadius * scale_, perDb = radius / rangeDb_;
    using Curve = std::array<float, kAngles + 1>;
    const auto radiusOf = [&](float db) { return std::clamp((db - kFieldTopDb + rangeDb_) * perDb, 0.0f, radius); };
    Curve fill {}, held {}, soft {};
    for (int a = 0; a <= kAngles; ++a)
    {
        const float degrees = 180.0f * static_cast<float>(a) / kAngles - 90.0f;
        fill[static_cast<std::size_t>(a)] = radiusOf(f.levelDb(degrees));
        held[static_cast<std::size_t>(a)] = radiusOf(f.heldDb(degrees));
    }
    // The held line, its directions let go one by one: the steps between them rounded over 2°, never inside the fill.
    for (int pass = 0; pass < 2; ++pass)
    {
        constexpr int reach = 4;
        const auto at = [&held](int a) { return held[static_cast<std::size_t>(std::clamp(a, 0, kAngles))]; };
        float sum = 0.0f;
        for (int a = -reach; a <= reach; ++a)
            sum += at(a);
        for (int a = 0; a <= kAngles; ++a)
        {
            soft[static_cast<std::size_t>(a)] = sum / (2 * reach + 1);
            sum += at(a + reach + 1) - at(a - reach);
        }
        held = soft;
    }
    for (std::size_t a = 0; a < held.size(); ++a)
        held[a] = std::max(held[a], fill[a]);
    const auto curve = [](const Curve& r, auto& radii, auto& slopes) {
        for (std::size_t a = 0; a < r.size(); ++a)
            radii[a] = static_cast<std::uint16_t>(r[a] * kUnit + 0.5f);
        constexpr float step = kPi / kAngles;
        for (int a = 0; a <= kAngles; ++a)
        {
            const float before = r[static_cast<std::size_t>(std::max(a - 1, 0))],
                        after = r[static_cast<std::size_t>(std::min(a + 1, kAngles))];
            const float s = (after - before) / (2.0f * step * std::max(r[static_cast<std::size_t>(a)], 4.0f));
            slopes[static_cast<std::size_t>(a)] = static_cast<std::uint16_t>(256.0f / std::sqrt(1.0f + s * s) + 0.5f);
        }
    };
    curve(fill, fill_, fillSlope_);
    curve(held, held_, heldSlope_);
    // Only as far out as the line reaches, or reached in the picture before: beyond it the ground stands.
    const float reach = *std::max_element(held.begin(), held.end()) + 4.0f, out = std::max(reach, drawn_);
    drawn_ = reach;
    const int middle = fieldW_ / 2;
    for (int y = std::max(0, fieldH_ - static_cast<int>(out) - 1); y < fieldH_; ++y)
    {
        const auto& row = rows_[static_cast<std::size_t>(y)];
        const float dy = static_cast<float>(fieldH_ - y) - 1.0f;
        const int half = static_cast<int>(std::sqrt(std::max(out * out - dy * dy, 0.0f))) + 2;
        for (auto at = static_cast<std::size_t>(y * fieldW_ + std::max(row.first, middle - half)),
                  end = static_cast<std::size_t>(y * fieldW_ + std::min(row.last, middle + half));
             at < end; ++at)
        {
            const auto spot = spots_[at];
            const int r = spot.radius, inner = fill_[spot.angle], outer = held_[spot.angle];
            if (r > outer + 3 * kUnit)
            {
                fieldPixels_[at] = fieldGround_[at];
                continue;
            }
            auto px = fieldGround_[at];
            // 256 · (the way inside the edge + half a pixel), in whole units of the 1/32 pixel.
            const int in = ((inner - r) * fillSlope_[spot.angle] >> 5) + 128;
            if (in > 0 && inner > 0)
                px = in >= 256 ? fieldInk_[at] : blended(px, fieldInk_[at], static_cast<std::uint32_t>(in));
            const int off = std::abs(outer - r) * heldSlope_[spot.angle] >> 5;
            if (off < 288 && outer > 0) // a line 1¼ pixels across
                px = blended(px, inks_.line, static_cast<std::uint32_t>(std::min(288 - off, 256)));
            fieldPixels_[at] = px;
        }
    }
    fieldImage_.serial = nextSerial();
}

void StereoPainter::clearScope() noexcept
{
    std::fill(glow_.begin(), glow_.end(), std::uint16_t {0});
    glowing_ = false;
    scopePixels_ = scopeGround_;
    scopeImage_.serial = nextSerial();
}

void StereoPainter::scope(const StereoField& f, float pointFull, float gain, float seconds,
                          float trailSeconds) noexcept
{
    if (scopePixels_.empty())
        return;
    const auto keep = static_cast<std::uint32_t>(
        std::clamp(std::exp(-seconds / std::max(trailSeconds, 0.01f)), 0.0f, 1.0f) * 65535.0f);
    for (auto& g : glow_)
        g = static_cast<std::uint16_t>(g * keep >> 16);
    // A point's light over the four pixels it lies between; as much for a short trail as for a long one.
    const float c = 0.5f * static_cast<float>(side_), k = c * 0.5f * gain / std::max(pointFull, 1.0f);
    const float light = 5200.0f * std::pow(std::clamp(0.5f / trailSeconds, 0.1f, 4.0f), 0.6f) *
                        static_cast<float>(side_ * side_) / (160.0f * 160.0f);
    const auto add = [&](int x, int y, float share) {
        auto& g = glow_[static_cast<std::size_t>(y * side_ + x)];
        g = static_cast<std::uint16_t>(std::min(static_cast<int>(g) + static_cast<int>(light * share), 65535));
    };
    for (int run = 0; run < 2; ++run)
        for (const auto& p : f.fresh(run))
        {
            const auto l = static_cast<float>(p.l), r = static_cast<float>(p.r);
            const float x = c + (r - l) * k - 0.5f, y = c - (l + r) * k - 0.5f;
            if (! (x >= 0.0f && y >= 0.0f && x < static_cast<float>(side_ - 1) && y < static_cast<float>(side_ - 1)))
                continue;
            const int ix = static_cast<int>(x), iy = static_cast<int>(y);
            const float fx = x - static_cast<float>(ix), fy = y - static_cast<float>(iy);
            add(ix, iy, (1 - fx) * (1 - fy));
            add(ix + 1, iy, fx * (1 - fy));
            add(ix, iy + 1, (1 - fx) * fy);
            add(ix + 1, iy + 1, fx * fy);
        }
    // Light to ink: quick to show, slow to fill up; the brightest go on toward white (a light panel: toward black).
    static const auto kTone = [] {
        std::array<std::uint16_t, 256> t {};
        for (std::size_t i = 0; i < t.size(); ++i)
            t[i] = static_cast<std::uint16_t>(256.0f * (1.0f - std::exp(-static_cast<float>(i) / 22.0f)) + 0.5f);
        return t;
    }();
    const std::uint32_t core = inks_.light ? 0xFF000000u : 0xFFFFFFFFu;
    glowing_ = false;
    for (std::size_t i = 0; i < glow_.size(); ++i)
    {
        const std::uint32_t g = glow_[i] >> 8;
        if (g == 0)
        {
            scopePixels_[i] = scopeGround_[i];
            continue;
        }
        glowing_ = true;
        auto ink = scopeInk_[i];
        if (g > 40)
            ink = blended(ink, core, std::min((g - 40) * 2 / 3, 110u));
        scopePixels_[i] = blended(scopeGround_[i], ink, kTone[g]);
    }
    scopeImage_.serial = nextSerial();
}
} // namespace gui::screens
