#include "gui/widgets/Message.h"

#include "gui/core/Layout.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <utility>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kMaxLines = 9; // FREEZE TO PATTERN's longest report; 9 rows fit the canvas
constexpr float kTextX = 72, kBodyTop = 88, kLinePitch = 26;

// `line` broken at spaces into lines no wider than `width` (a word wider than that stays whole).
std::vector<std::string> wrap(const std::string& line, float width, const TextMeasure& measure)
{
    std::vector<std::string> out;
    std::string now;
    std::size_t at = 0;
    while (at <= line.size())
    {
        const auto end = std::min(line.find(' ', at), line.size());
        const auto word = line.substr(at, end - at);
        const auto tried = now.empty() ? word : now + " " + word;
        if (! now.empty() && measure(TextStyleId::Body, tried) > width)
        {
            out.push_back(std::move(now));
            now = word;
        }
        else
            now = tried;
        at = end + 1;
    }
    out.push_back(std::move(now));
    return out;
}
} // namespace

Message::Message(MessageRequest request, const TextMeasure& measure)
    : PopupWidget(PopupSpec::Kind::Message), req_(std::move(request))
{
    if (req_.buttons.empty())
        req_.buttons.push_back({"OK", ButtonStyle::Primary});
    if (measure)
    {
        std::vector<std::string> lines;
        for (const auto& line : req_.lines)
            for (auto& part : wrap(line, L::popupW - kTextX - tk::space[5], measure))
                lines.push_back(std::move(part));
        req_.lines = std::move(lines);
    }
    if (req_.lines.size() > kMaxLines)
        req_.lines.resize(kMaxLines);
    const int n = static_cast<int>(req_.buttons.size());
    focus_ = req_.defaultButton >= 0 && req_.defaultButton < n ? req_.defaultButton : n - 1;
    req_.cancelButton = n == 1 ? 0 : std::clamp(req_.cancelButton, 0, n - 1);
}

RectF Message::bounds() const noexcept
{
    const float h = 80 + kLinePitch * static_cast<float>(req_.lines.size()) + 24 + L::buttonH + 24;
    return place(L::centred(L::popupW, h));
}

RectF Message::buttonRect(int i, const TextMeasure& m) const noexcept
{
    const auto b = bounds();
    float right = b.x + b.w - tk::space[5];
    for (int k = static_cast<int>(req_.buttons.size()) - 1; k >= 0; --k)
    {
        const auto& label = req_.buttons[static_cast<std::size_t>(k)].label;
        const float lw = m ? m(TextStyleId::Label, label) : 10.0f * static_cast<float>(label.size());
        const float w = std::max(L::messageMinButtonW, lw + 48);
        if (k == i)
            return {right - w, b.y + b.h - 72, w, L::buttonH};
        right -= w + tk::space[4];
    }
    return {};
}

void Message::press(int button)
{
    if (closed)
        return;
    closed = true;
    if (req_.onResult)
        req_.onResult(button);
}

bool Message::handle(const hal::ControlEvent& e, UiContext& ctx)
{
    const int n = static_cast<int>(req_.buttons.size());
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
        focus_ = std::clamp(focus_ + (e.value > 0 ? 1 : -1), 0, n - 1);
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        press(focus_);
        return true;
    }
    if (e.control == hal::Control::Back && e.kind == Kind::Press)
    {
        press(req_.cancelButton);
        return true;
    }
    if (touch::isTouch(e) && e.value == touch::kDown)
    {
        held_ = -1;
        for (int i = 0; i < n; ++i)
            if (contains(hitArea(buttonRect(i, ctx.measure)), touch::x(e), touch::y(e)))
            {
                if (ctx.touchOnRelease) // ON RELEASE: lit (focused) now, acts on the lift inside it
                {
                    held_ = i;
                    focus_ = i;
                }
                else
                    press(i);
                break;
            }
        return true; // click outside: ignored
    }
    if (touch::isTouch(e) && e.value == touch::kUp)
    {
        const int i = std::exchange(held_, -1);
        if (i >= 0 && i < n && contains(hitArea(buttonRect(i, ctx.measure)), touch::x(e), touch::y(e)))
            press(i);
        return true;
    }
    return false;
}

bool Message::textKey(TextKey k)
{
    const int n = static_cast<int>(req_.buttons.size());
    switch (k)
    {
    case TextKey::Left:
        focus_ = std::max(0, focus_ - 1);
        return true;
    case TextKey::Right:
    case TextKey::Tab:
        focus_ = (focus_ + 1) % n;
        return true;
    case TextKey::Return:
        press(focus_);
        return true;
    case TextKey::Escape:
        press(req_.cancelButton);
        return true;
    default:
        return false;
    }
}

void Message::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto b = bounds();
    draw::panel(dl, p, b);
    const auto ink = req_.icon == glyph::Kind::Caution ? p.warn : (req_.icon == glyph::Kind::Error ? p.rec : p.accent);
    glyph::draw(dl, req_.icon, b.x + tk::space[5], b.y + 20, 32, ink);
    const float margin = tk::space[5];
    const float bodyInset = p.hdslave ? margin : 72;
    const auto fits = [&](TextStyleId style, std::string_view text, float inset)
    { return p.hdslave && ctx.measure && ctx.measure(style, text) <= b.w - inset - margin; };
    const auto titleStyle = fits(TextStyleId::Value, req_.title, 72) ? TextStyleId::Value : TextStyleId::Title;
    char fitted[192];
    const auto title = TrackTile::middleTruncate(req_.title, b.w - kTextX - margin, titleStyle,
                                                ctx.measure, fitted, sizeof fitted);
    dl.text(b.x + kTextX, CapMid{b.y + 36}, Align::Left, titleStyle, p.text1, title);
    // Use a single size throughout the paragraph, including messages with long filenames.
    const bool largeBody = std::all_of(req_.lines.begin(), req_.lines.end(),
                                       [&](const auto& line) { return fits(TextStyleId::ValueS, line, bodyInset); });
    const auto bodyStyle = largeBody ? TextStyleId::ValueS : TextStyleId::Body;
    const float bodyWidth = b.w - bodyInset - margin;
    for (std::size_t i = 0; i < req_.lines.size(); ++i)
    {
        const auto line = TrackTile::middleTruncate(req_.lines[i], bodyWidth, bodyStyle, ctx.measure, fitted, sizeof fitted);
        dl.text(b.x + bodyInset, CapMid{b.y + kBodyTop + kLinePitch * static_cast<float>(i)}, Align::Left,
                bodyStyle, p.text2, line);
    }
    if (p.hdslave)
    {
        const float footerY = buttonRect(0, ctx.measure).y - tk::space[3];
        dl.fill({b.x + 2, footerY, b.w - 4, b.bottom() - footerY - 2}, p.surface1);
    }
    for (int i = 0; i < static_cast<int>(req_.buttons.size()); ++i)
    {
        const auto& btn = req_.buttons[static_cast<std::size_t>(i)];
        Button::draw(dl, ctx, buttonRect(i, ctx.measure), {btn.label, btn.style, false, false, i == focus_});
    }
}
} // namespace gui
