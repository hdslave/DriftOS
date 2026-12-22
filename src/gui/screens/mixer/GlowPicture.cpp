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
}

void GlowPicture::settle(bool light, std::uint32_t face, std::uint32_t beam)
{
    light_ = light;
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
            glowing_ = glowing_ || any > 255;
            lit = any != 0 ? 1 : 0;
        }
    image_.serial = nextPictureSerial();
}
} // namespace gui::screens
