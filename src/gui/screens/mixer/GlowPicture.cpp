#include "gui/screens/mixer/GlowPicture.h"

#include <array>
#include <cmath>

namespace gui::screens
{
std::uint64_t nextPictureSerial() noexcept
{
    static std::uint64_t serials = 0;
    return ++serials;
}

namespace
{
std::uint32_t shade(std::uint32_t ground, std::uint32_t ink, std::uint32_t core, std::uint32_t g) noexcept
{
    static const auto kTone = [] {
        std::array<std::uint16_t, 256> t {};
        for (std::size_t i = 0; i < t.size(); ++i)
            t[i] = static_cast<std::uint16_t>(256.0f * (1.0f - std::exp(-static_cast<float>(i) / 22.0f)) + 0.5f);
        return t;
    }();
    if (g > 40)
        ink = blendedPixel(ink, core, std::min((g - 40) * 2 / 3, 110u));
    return blendedPixel(ground, ink, kTone[g]);
}
} // namespace

void GlowPicture::resize(int side, bool uniformBeam)
{
    side_ = std::max(side, 2);
    tiles_ = (side_ + kTile - 1) / kTile;
    const auto square = static_cast<std::size_t>(side_) * static_cast<std::size_t>(side_);
    ground_.assign(square, 0);
    ink_.assign(uniformBeam ? 0 : square, 0);
    glow_.assign(square, 0);
    lit_.assign(static_cast<std::size_t>(tiles_) * static_cast<std::size_t>(tiles_), 0);
    glowing_ = false;
    plain_ = false;
}

void GlowPicture::settle(bool light, std::uint32_t face, std::uint32_t beam, bool plain)
{
    light_ = light;
    plain_ = plain && ink_.empty();
    pixels_ = ground_;
    // Most of PHASE has a uniform background and beam. Grid lines and coloured fields use their own inks.
    if (ink_.empty())
    {
        face_ = face;
        beam_ = beam;
        palette_[0] = face_;
        for (std::uint32_t g = 1; g < palette_.size(); ++g)
            palette_[g] = shade(face_, beam_, light ? 0xFF000000u : 0xFFFFFFFFu, g);
    }
    const auto side = static_cast<std::uint16_t>(side_);
    image_ = {pixels_.data(), side, side, side, nextPictureSerial(), {}};
}

void GlowPicture::clear() noexcept
{
    std::fill(glow_.begin(), glow_.end(), std::uint16_t {0});
    std::fill(lit_.begin(), lit_.end(), std::uint8_t {0});
    glowing_ = false;
    pixels_ = ground_;
    image_.serial = nextPictureSerial();
}

void GlowPicture::mirror(bool x, bool y) noexcept
{
    if (! x && ! y)
        return;
    // Reversing the whole square flips both axes. Reversing each row flips only X.
    if (y)
        std::reverse(glow_.begin(), glow_.end());
    if (x != y)
        for (int row = 0; row < side_; ++row)
            std::reverse(glow_.data() + index(0, row), glow_.data() + index(side_, row));
    // A partial edge tile can land across two tiles. Rebuild the mask once when the orientation changes.
    std::fill(lit_.begin(), lit_.end(), 1);
    render();
}

void GlowPicture::strokeLine(float x0, float y0, float x1, float y1) noexcept
{
    if (side_ <= 1 || ! (std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1)))
        return;
    const float end = static_cast<float>(side_ - 1);
    if (std::max(x0, x1) < -1.0f || std::min(x0, x1) > end + 1.0f || std::max(y0, y1) < -1.0f ||
        std::min(y0, y1) > end + 1.0f)
        return;
    const float dx0 = x1 - x0, dy0 = y1 - y0;
    const bool inside = x0 >= 0.0f && x0 <= end && y0 >= 0.0f && y0 <= end && x1 >= 0.0f && x1 <= end &&
                        y1 >= 0.0f && y1 <= end;
    if (! inside)
    {
        // Clip to the pixel-centre square enlarged by the one-pixel tent; only what can touch a pixel matters.
        float t0 = 0.0f, t1 = 1.0f;
        const auto clip = [&](float p, float q) {
            if (p == 0.0f)
                return q >= 0.0f;
            const float r = q / p;
            if (p < 0.0f)
            {
                if (r > t1)
                    return false;
                if (r > t0)
                    t0 = r;
            }
            else
            {
                if (r < t0)
                    return false;
                if (r < t1)
                    t1 = r;
            }
            return true;
        };
        const float bound = static_cast<float>(side_);
        if (! clip(-dx0, x0 + 1.0f) || ! clip(dx0, bound - x0) || ! clip(-dy0, y0 + 1.0f) ||
            ! clip(dy0, bound - y0))
            return;
        const float ox = x0, oy = y0;
        x0 = ox + dx0 * t0;
        y0 = oy + dy0 * t0;
        x1 = ox + dx0 * t1;
        y1 = oy + dy0 * t1;
    }
    const float dx = x1 - x0, dy = y1 - y0;
    if (std::abs(dx) < 1e-6f && std::abs(dy) < 1e-6f)
    {
        stroke(x0, y0);
        return;
    }
    // Major axis first: the tent reaches at most 1 / cos(angle) <= 1.42 pixels across the minor axis.
    const bool swap = std::abs(dy) > std::abs(dx);
    float a0 = swap ? y0 : x0, b0 = swap ? x0 : y0, a1 = swap ? y1 : x1, b1 = swap ? x1 : y1;
    if (a0 > a1)
    {
        std::swap(a0, a1);
        std::swap(b0, b1);
    }
    const float da = a1 - a0, db = b1 - b0;
    const float len = std::sqrt(da * da + db * db);
    const float invLen = 1.0f / len, invDa = 1.0f / da;
    const float across = da * invLen, slope = db * invDa, reachFloat = len * invDa;
    int from = static_cast<int>(a0);
    if (from < a0)
        ++from;
    int to = static_cast<int>(a1);
    if (to > a1)
        --to;
    if (from > to)
    {
        stroke(0.5f * (x0 + x1), 0.5f * (y0 + y1));
        return;
    }
    // 16.16 fixed point across the columns: the minor coordinate steps by a fixed slope and the fraction gives
    // the coverage without a float conversion per pixel.
    const float bcFloat = b0 + slope * (static_cast<float>(from) - a0);
    int bc = static_cast<int>(bcFloat * 65536.0f + (bcFloat >= 0.0f ? 0.5f : -0.5f));
    const int step = static_cast<int>(slope * 65536.0f + (slope >= 0.0f ? 0.5f : -0.5f));
    const int reach = static_cast<int>(reachFloat * 65536.0f + 0.5f);
    const int scale = static_cast<int>(20000.0f * across + 0.5f), keep = 20000 - scale;
    const bool interior = from >= 1 && to <= side_ - 2 && std::min(b0, b1) >= 2.0f &&
                          std::max(b0, b1) <= static_cast<float>(side_ - 3);
    const auto scan = [&]<bool Swap, bool Interior>() {
        const auto emit = [&](int ia, int value) {
            const int ib0 = value >> 16;
            const int f = value & 0xFFFF;
            const int p = (f * scale) >> 16;
            const int v0 = 20000 - p, v1 = keep + p;
            if constexpr (Interior)
            {
                const auto store = [&](std::uint16_t* cell, std::size_t tile, int v) {
                    if (v > static_cast<int>(*cell))
                    {
                        *cell = static_cast<std::uint16_t>(v);
                        lit_[tile] = 1;
                    }
                };
                if constexpr (Swap)
                {
                    auto* row = glow_.data() + static_cast<std::size_t>(ia) * static_cast<std::size_t>(side_);
                    const std::size_t tileRow = static_cast<std::size_t>((ia / kTile) * tiles_);
                    store(&row[ib0], tileRow + static_cast<std::size_t>(ib0 / kTile), v0);
                    store(&row[ib0 + 1], tileRow + static_cast<std::size_t>((ib0 + 1) / kTile), v1);
                    if (reach > 65536)
                    {
                        if (f + 65536 < reach)
                            store(&row[ib0 - 1], tileRow + static_cast<std::size_t>((ib0 - 1) / kTile),
                                  20000 - ((f + 65536) * scale >> 16));
                        else if (131072 - f < reach)
                            store(&row[ib0 + 2], tileRow + static_cast<std::size_t>((ib0 + 2) / kTile),
                                  20000 - ((131072 - f) * scale >> 16));
                    }
                }
                else
                {
                    const int tx = ia / kTile;
                    const auto idx = static_cast<std::size_t>(ib0) * static_cast<std::size_t>(side_) +
                                     static_cast<std::size_t>(ia);
                    store(&glow_[idx], static_cast<std::size_t>((ib0 / kTile) * tiles_ + tx), v0);
                    store(&glow_[idx + static_cast<std::size_t>(side_)],
                          static_cast<std::size_t>(((ib0 + 1) / kTile) * tiles_ + tx), v1);
                    if (reach > 65536)
                    {
                        if (f + 65536 < reach)
                            store(&glow_[idx - static_cast<std::size_t>(side_)],
                                  static_cast<std::size_t>(((ib0 - 1) / kTile) * tiles_ + tx),
                                  20000 - ((f + 65536) * scale >> 16));
                        else if (131072 - f < reach)
                            store(&glow_[idx + 2 * static_cast<std::size_t>(side_)],
                                  static_cast<std::size_t>(((ib0 + 2) / kTile) * tiles_ + tx),
                                  20000 - ((131072 - f) * scale >> 16));
                    }
                }
                return;
            }
            const auto write = [&](int ib, int v) {
                int ix, iy;
                if constexpr (Swap)
                {
                    ix = ib;
                    iy = ia;
                }
                else
                {
                    ix = ia;
                    iy = ib;
                }
                if (static_cast<unsigned>(ix) >= static_cast<unsigned>(side_) ||
                    static_cast<unsigned>(iy) >= static_cast<unsigned>(side_))
                    return;
                auto& g = glow_[static_cast<std::size_t>(iy) * static_cast<std::size_t>(side_) +
                                static_cast<std::size_t>(ix)];
                if (v > static_cast<int>(g))
                {
                    g = static_cast<std::uint16_t>(v);
                    lit_[static_cast<std::size_t>((iy / kTile) * tiles_ + ix / kTile)] = 1;
                }
            };
            write(ib0, v0);
            write(ib0 + 1, v1);
            if (reach > 65536)
            {
                if (f + 65536 < reach)
                    write(ib0 - 1, 20000 - ((f + 65536) * scale >> 16));
                else if (131072 - f < reach)
                    write(ib0 + 2, 20000 - ((131072 - f) * scale >> 16));
            }
        };
        for (int ia = from; ia <= to; ++ia, bc += step)
            emit(ia, bc);
    };
    if (swap)
    {
        if (interior)
            scan.template operator()<true, true>();
        else
            scan.template operator()<true, false>();
    }
    else if (interior)
        scan.template operator()<false, true>();
    else
        scan.template operator()<false, false>();
}

void GlowPicture::fade(float seconds, float trailSeconds) noexcept
{
    // A trail can be one display frame: 8.3 ms at 120 Hz. The floor only guards a division by zero.
    const auto keep = static_cast<std::uint32_t>(
        std::clamp(std::exp(-seconds / std::max(trailSeconds, 1e-4f)), 0.0f, 1.0f) * 65535.0f);
    for (int ty = 0; ty < tiles_; ++ty)
        for (int tx = 0; tx < tiles_; ++tx)
        {
            if (lit_[static_cast<std::size_t>(ty * tiles_ + tx)] == 0)
                continue;
            const int from = tx * kTile, to = std::min(from + kTile, side_);
            for (int y = ty * kTile; y < std::min((ty + 1) * kTile, side_); ++y)
                for (auto *g = glow_.data() + index(from, y), *end = g + (to - from); g < end; ++g)
                    *g = static_cast<std::uint16_t>(*g * keep >> 16);
        }
}

void GlowPicture::render() noexcept
{
    const std::uint32_t core = light_ ? 0xFF000000u : 0xFFFFFFFFu;
    glowing_ = false;
    for (int ty = 0; ty < tiles_; ++ty)
        for (int tx = 0; tx < tiles_; ++tx)
        {
            auto& lit = lit_[static_cast<std::size_t>(ty * tiles_ + tx)];
            if (lit == 0)
                continue;
            const int from = tx * kTile, to = std::min(from + kTile, side_);
            std::uint32_t any = 0;
            if (plain_)
            {
                // XY: every ground is the face and the beam is uniform, so the palette alone decides.
                for (int y = ty * kTile; y < std::min((ty + 1) * kTile, side_); ++y)
                    for (auto i = index(from, y), end = i + static_cast<std::size_t>(to - from); i < end; ++i)
                    {
                        any |= glow_[i];
                        pixels_[i] = palette_[glow_[i] >> 8];
                    }
            }
            else
            {
                for (int y = ty * kTile; y < std::min((ty + 1) * kTile, side_); ++y)
                    for (auto i = index(from, y), end = i + static_cast<std::size_t>(to - from); i < end; ++i)
                    {
                        any |= glow_[i];
                        const std::uint32_t g = glow_[i] >> 8;
                        if (ink_.empty() && ground_[i] == face_)
                            pixels_[i] = palette_[g];
                        else if (g == 0)
                            pixels_[i] = ground_[i];
                        else
                            pixels_[i] = shade(ground_[i], ink_.empty() ? beam_ : ink_[i], core, g);
                    }
            }
            glowing_ = glowing_ || any > 255;
            lit = any != 0 ? 1 : 0;
        }
    image_.serial = nextPictureSerial();
}
} // namespace gui::screens
