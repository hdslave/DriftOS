#include "gui/widgets/TextField.h"

#include "gui/theme/Theme.h"

#include <cmath>
#include <cstring>

namespace gui
{
namespace tk = ::gui::tokens;
namespace
{
constexpr auto kInputStyle = TextStyleId::Title;
constexpr float kTracking = 1.0f; // extra room for the caret in editable text
constexpr float kCaretWidth = 2.0f;

bool continuation(char c) noexcept
{
    return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u;
}
} // namespace

void TextField::setText(std::string_view s, bool selected) noexcept
{
    len_ = 0;
    caret_ = 0;
    selectAll_ = false;
    insert(s);
    selectAll_ = selected && len_ > 0;
}

std::size_t TextField::characters() const noexcept
{
    std::size_t n = 0;
    for (std::size_t i = 0; i < len_; ++i)
        n += continuation(buf_[i]) ? 0 : 1;
    return n;
}

void TextField::insert(std::string_view s) noexcept
{
    if (selectAll_)
    {
        len_ = caret_ = 0;
        selectAll_ = false;
    }
    std::size_t n = s.size();
    if (len_ + n > kMaxBytes - 1)
        n = kMaxBytes - 1 - len_;
    while (n > 0 && n < s.size() && continuation(s[n])) // never split a code point
        --n;
    std::memmove(buf_ + caret_ + n, buf_ + caret_, len_ - caret_);
    std::memcpy(buf_ + caret_, s.data(), n);
    len_ += n;
    caret_ += n;
}

void TextField::backspace() noexcept
{
    if (selectAll_)
    {
        len_ = caret_ = 0;
        selectAll_ = false;
        return;
    }
    if (caret_ == 0)
        return;
    std::size_t start = caret_ - 1;
    while (start > 0 && continuation(buf_[start]))
        --start;
    std::memmove(buf_ + start, buf_ + caret_, len_ - caret_);
    len_ -= caret_ - start;
    caret_ = start;
}

void TextField::deleteForward() noexcept
{
    if (! selectAll_)
    {
        if (caret_ == len_)
            return;
        moveCaret(1);
    }
    backspace();
}

void TextField::moveCaret(int chars) noexcept
{
    if (selectAll_)
    {
        selectAll_ = false;
        caret_ = chars < 0 ? 0 : len_;
        return;
    }
    for (; chars > 0 && caret_ < len_; --chars)
        do
            ++caret_;
        while (caret_ < len_ && continuation(buf_[caret_]));
    for (; chars < 0 && caret_ > 0; ++chars)
        do
            --caret_;
        while (caret_ > 0 && continuation(buf_[caret_]));
}

void TextField::moveWord(int words) noexcept
{
    selectAll_ = false;
    auto sep = [&](std::size_t i) { return buf_[i] == ' ' || buf_[i] == '_' || buf_[i] == '-' || buf_[i] == '.'; };
    for (; words > 0; --words)
    {
        while (caret_ < len_ && sep(caret_))
            ++caret_;
        while (caret_ < len_ && ! sep(caret_))
            ++caret_;
    }
    for (; words < 0; ++words)
    {
        while (caret_ > 0 && sep(caret_ - 1))
            --caret_;
        while (caret_ > 0 && ! sep(caret_ - 1))
            --caret_;
    }
}

bool TextField::caretVisible(double nowMs) const noexcept
{
    return focused && ! selectAll_ && theme::blinkOn(nowMs - caretSinceMs, tk::motionBlinkSlowMs);
}

void TextField::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto& r = rect_;
    dl.fill(r, p.surface1, tk::radiusS);
    const auto edge = invalid ? p.rec : (focused ? p.accent : p.borderStrong);
    dl.stroke(r, edge, focused || invalid ? 2.0f : 1.0f, tk::radiusS);
    const float x = r.x + tk::space[5], right = r.right() - tk::space[5], cy = r.y + r.h / 2;
    const TextClip viewport {x, right};
    const auto t = text();
    const auto prefix = t.substr(0, caret_);
    float caretX = x + spacedTextWidth(ctx.measure, kInputStyle, prefix, kTracking);
    if (! prefix.empty())
    {
        caretX += kTracking / 2;
        if (caret_ < t.size() && ctx.measure)
        {
            // The inserted caret shares the boundary of the two glyphs, including their kerning.
            std::size_t end = caret_;
            nextCodepoint(t, end);
            const float throughNext = ctx.measure(kInputStyle, t.substr(0, end));
            caretX = x + throughNext - ctx.measure(kInputStyle, t.substr(caret_, end - caret_))
                       + kTracking * (textGaps(prefix) + 0.5f);
        }
    }
    // Move the whole run by device pixels so letters retain their spacing while scrolling.
    const float scale = ctx.textScale;
    const int scrollPixels = static_cast<int>(std::ceil(std::max(0.0f, caretX + kCaretWidth - right) * scale));
    const float scroll = static_cast<float>(scrollPixels) / scale;
    constexpr float kLineHeight = tk::title.line;

    if (t.empty())
        dl.text(x + tk::space[2], CapMid{cy}, Align::Left, kInputStyle, p.text2, placeholder, kTracking, viewport);
    else
    {
        if (selectAll_ && ctx.measure)
        {
            const float left = x - 2;
            const float end = std::min(right, x - scroll + spacedTextWidth(ctx.measure, kInputStyle, t, kTracking) + 2);
            dl.fill({left, cy - kLineHeight / 2 - 2, end - left, kLineHeight + 4}, p.accentWeak, 2);
        }
        dl.text(x, CapMid{cy}, Align::Left, kInputStyle, p.text1, t, kTracking, viewport, scrollPixels);
    }
    if (caretVisible(ctx.nowMs))
        dl.fill({caretX - scroll, cy - kLineHeight / 2, kCaretWidth, kLineHeight}, p.accent);
}
} // namespace gui
