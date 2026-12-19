#include "gui/widgets/NoirNumber.h"

namespace gui::noir
{
namespace
{
constexpr bool digit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

// Only animate like-for-like figures. Keep punctuation, units and unchanged digits on their baseline.
// A change of format (OFF to a rate, a different unit, etc.) is an immediate replacement.
std::uint16_t changedDigits(std::string_view before, std::string_view after) noexcept
{
    std::uint16_t mask = 0;
    std::size_t i = 0, j = 0;
    while (i < before.size() && j < after.size())
    {
        if (! digit(before[i]) || ! digit(after[j]))
        {
            if (before[i++] != after[j++])
                return 0;
            continue;
        }
        // A change of width moves the whole group, e.g. 99 to 100 or 1/16 to 1/8.
        const auto a = i, b = j;
        while (i < before.size() && digit(before[i]))
            ++i;
        while (j < after.size() && digit(after[j]))
            ++j;
        for (auto k = b; k < j; ++k)
            if (i - a != j - b || before[a + (k - b)] != after[k])
                mask |= static_cast<std::uint16_t>(1u << k);
    }
    return i == before.size() && j == after.size() ? mask : 0;
}
} // namespace

Glide Number::draw(DrawList& dl, const UiContext& ctx, float x, float y, Align align, TextStyleId style,
                   std::uint32_t ink, std::string_view text, Glide glide)
{
    const bool position = glide == Glide::Position;
    if (! ctx.palette.noir || ! ctx.measure || text.empty() || text.size() > last_.size())
        reset();
    else
    {
        const std::string_view before(last_.data(), size_);
        if (style != style_ || text != before)
        {
            moving_ = size_ && style == style_ ? changedDigits(before, text) : 0;
            // A burst of detents shares one glide. Replace the figures immediately without repeatedly
            // dropping the ink back to its starting opacity or queuing intermediate values.
            if (! moving_)
                lastEditMs_ = -1e9;
            else
            {
                if (position || ctx.nowMs - lastEditMs_ >= tokens::motionFastMs || ctx.nowMs < lastEditMs_)
                {
                    const bool rises = text.size() == size_ ? text > before : text.size() > size_;
                    const bool negative = text.starts_with('-') || text.starts_with("−");
                    const bool up = glide == Glide::Automatic ? rises != negative : glide != Glide::Down;
                    direction_ = up ? 1.0f : -1.0f;
                    startedMs_ = ctx.nowMs;
                }
                lastEditMs_ = ctx.nowMs;
            }
            std::copy(text.begin(), text.end(), last_.begin());
            size_ = static_cast<std::uint16_t>(text.size());
            style_ = style;
        }
    }

    const double duration = position ? tokens::motionFastMs : tokens::motionBaseMs;
    const double elapsed = ctx.nowMs - startedMs_;
    if (elapsed < 0 || elapsed >= duration)
        moving_ = 0;
    if (! moving_)
    {
        dl.text(x, y, align, style, ink, text);
        return Glide::Automatic;
    }

    // Ease the new ink in from silver. One live value, even during fast turns. Keep the faster transport
    // tick smaller and brighter so the clock stays readable. No previous glyphs, textures or extra passes.
    const float remaining = 1.0f - static_cast<float>(elapsed / duration);
    const float weight = remaining * remaining;
    // Leave air above the touch underline on the smaller encoder readouts.
    const float travel = position ? 0.10f : (style == TextStyleId::Value ? 0.12f : 0.18f);
    const float dy = direction_ * weight * theme::textStyle(style).size * travel;
    const auto entering = theme::withOpacity(ink, 1.0f - weight * (position ? 0.18f : 0.38f));
    // NOIR's figures are tabular without pair kerning. Split only at a moving digit's edge.
    if (align != Align::Left)
        x -= ctx.measure(style, text) * (align == Align::Centre ? 0.5f : 1.0f);
    for (std::size_t i = 0; i < text.size();)
    {
        const auto start = i++;
        const bool move = (moving_ >> start) & 1;
        while (i < text.size() && ((moving_ >> i) & 1) == move)
            ++i;
        const auto run = text.substr(start, i - start);
        dl.text(x, move ? y + dy : y, Align::Left, style, move ? entering : ink, run);
        if (i < text.size())
            x += ctx.measure(style, run);
    }
    return direction_ > 0 ? Glide::Up : Glide::Down;
}
} // namespace gui::noir
