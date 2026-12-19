// NOIR's short numeric readouts. Each visible field owns its last printed value (the formatter's buffer
// may be reused on the very next frame). The actual parameter and its hit targets never move.
#pragma once

#include "gui/core/Widget.h"

#include <array>

namespace gui::noir
{
enum class Glide
{
    Automatic,
    Up,
    Down,
    Position // short, always forward, including loop wraps
};

class Number
{
public:
    void reset() noexcept
    {
        size_ = moving_ = 0;
        lastEditMs_ = -1e9;
    }
    bool dirty() const noexcept { return moving_ != 0; }

    void centred(DrawList& dl, const UiContext& ctx, float x, CapMid mid, TextStyleId style, std::uint32_t ink,
                 std::string_view text, bool enabled, Glide glide = Glide::Automatic)
    {
        if (enabled)
            draw(dl, ctx, x, mid.y + capMidAboveCentre(style), Align::Centre, style, ink, text, glide);
        else
        {
            reset();
            dl.text(x, mid, Align::Centre, style, ink, text);
        }
    }

    // Return the direction so a separate fractional part can follow a carry across the decimal point.
    Glide draw(DrawList&, const UiContext&, float x, float y, Align, TextStyleId, std::uint32_t ink,
               std::string_view text, Glide glide = Glide::Automatic);

private:
    double startedMs_ = 0, lastEditMs_ = -1e9;
    std::array<char, 16> last_{}; // lint-ok: printed bytes, one bit per byte in moving_
    std::uint16_t size_ = 0, moving_ = 0;
    float direction_ = 0;
    TextStyleId style_{};
};
} // namespace gui::noir
