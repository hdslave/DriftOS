// The UTILITY panel (Categories.h): the categories as icon tiles. It replaces v1's single long list.
//
// Layout (template full): PanelTitle 16, 152, 1248, 48 ("UTILITY"; right: "8 categories"). Below it, 4 × 2 tiles of
// 300 × 184 with 16 lpx gaps, from x 16, y 216. Each tile is surface-2 with radius L. It holds the icon (56 lpx,
// centred, y + 28), the title (Title, y + 118) and the summary (Caption, text-2, y + 150). The focused tile has the
// focus ring and an accent icon.
//
// Input: turn = the next or previous tile; SHIFT + turn = the tile above or below; push = open the focused tile's
// page; tap a tile = open it. The focused tile is remembered per host, so BACK from a category lands on its tile.
#include "gui/screens/utility/Categories.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>

namespace gui::screens::utility
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr float kX = 16, kTitleW = 1248, kGridY = 216, kTileW = 300, kTileH = 184, kGap = 16, kIcon = 56;
constexpr int kColumns = 4;
constexpr int kCount = static_cast<int>(std::size(kCategories));

std::map<const void*, int>& memory()
{
    static std::map<const void*, int> m; // rt-ok: message thread
    return m;
}

RectF tile(int i, bool glass) noexcept
{
    const auto col = static_cast<float>(i % kColumns), row = static_cast<float>(i / kColumns);
    const float h = glass ? 119 * theme::cloud::px : kTileH;
    const float y = glass ? 137 * theme::cloud::px : kGridY;
    return {kX + col * (kTileW + kGap), y + row * (h + kGap), kTileW, h};
}

RectF iconLens(RectF r) noexcept
{
    return {r.x + r.w / 2 - 40, r.y + 18, 80, 80};
}

class HubBody final : public Widget
{
public:
    HubBody(const ScreenSpec& screen, const BodyArgs& a) : host_(a.host), title_(screen.title)
    {
        if (host_ == nullptr)
            return;
        if (auto it = memory().find(host_); it != memory().end())
            focus_ = std::clamp(it->second, 0, kCount - 1);
    }
    ~HubBody() override
    {
        if (host_ != nullptr)
            memory()[host_] = focus_;
    }

    RectF bounds() const noexcept override { return {kX, L::contentTop, kTitleW, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        // PanelTitle, as the list pages draw it.
        constexpr float corner = theme::cloudPadRadius;
        if (p.cloudPop)
        {
            theme::cloud::Panels glass;
            glass.add(theme::cloud::utilityTitle, 16);
            for (int i = 0; i < kCount; ++i)
            {
                const auto r = tile(i, true);
                glass.add(r, corner);
                glass.add(iconLens(r), 40);
            }
            glass.draw(dl, p.onAccent);
        }
        else
        {
            dl.fill({kX, 152, kTitleW, 48}, p.surface2, tk::radiusM);
            dl.fill({kX, 192, kTitleW, 8}, p.surface2);
            draw::hline(dl, kX, kX + kTitleW, 200, p.border);
        }
        const CapMid mid{p.cloudPop ? 174.0f : 176.0f};
        dl.text(kX + 24, mid, Align::Left, TextStyleId::Title, p.text1, title_);
        note_.format("%d categories", kCount);
        dl.text(kX + kTitleW - 24, mid, Align::Right, TextStyleId::Body, p.text2, note_.view());
        for (int i = 0; i < kCount; ++i)
        {
            const auto& c = kCategories[static_cast<std::size_t>(i)];
            const auto r = tile(i, p.cloudPop);
            const bool focused = i == focus_;
            if (p.cloudPop)
            {
                const auto lens = iconLens(r);
                const auto hue = theme::trackColour(p, i + 1);
                const float cx = r.x + r.w / 2;
                if (focused)
                {
                    dl.fill(r, theme::withOpacity(p.accentWeak, 0.61f), corner);
                    draw::focusRing(dl, p, r, corner);
                }
                dl.fill(lens, theme::withOpacity(hue, 0.52f), lens.w / 2);
                glyph::draw(dl, c.icon, cx - kIcon / 2, lens.y + (lens.h - kIcon) / 2, kIcon,
                            focused ? p.accent : p.text1);
                const auto style = fitStyle(ctx.measure, {TextStyleId::Body, TextStyleId::Label, TextStyleId::Caption},
                                            c.summary, r.w - 32);
                dl.text(cx, CapMid{r.y + 122}, Align::Centre, TextStyleId::Title, p.text1, c.title);
                dl.text(cx, CapMid{r.y + 154}, Align::Centre, style, p.text2, c.summary);
                continue;
            }
            draw::controlFace(dl, p, r, focused ? p.surface3 : p.surface2, tk::radiusL, focused);
            if (focused)
                draw::focusRing(dl, p, r, tk::radiusL);
            glyph::draw(dl, c.icon, r.x + (r.w - kIcon) / 2, r.y + 28, kIcon, focused ? p.accent : p.text1);
            dl.text(r.x + r.w / 2, r.y + 118, Align::Centre, TextStyleId::Title, p.text1, c.title);
            dl.text(r.x + r.w / 2, r.y + 150, Align::Centre, TextStyleId::Caption, p.text2, c.summary);
        }
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (host_->state().shift)
            {
                const int column = focus_ % kColumns;
                const int row = std::clamp(focus_ / kColumns + e.value, 0, (kCount - 1 - column) / kColumns);
                focus_ = row * kColumns + column;
            }
            else
                focus_ = std::clamp(focus_ + e.value, 0, kCount - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            openFocused();
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            for (int i = 0; i < kCount; ++i)
                if (const auto r = tile(i, ctx.palette.cloudPop); x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
                {
                    focus_ = i;
                    openFocused();
                    return true;
                }
            return false;
        }
        return false;
    }

private:
    void openFocused()
    {
        memory()[host_] = focus_;
        host_->open(kCategories[static_cast<std::size_t>(focus_)].id);
    }

    ScreenHost* host_;
    std::string_view title_;
    int focus_ = 0;
    mutable FixedText<32> note_;
};
} // namespace

std::unique_ptr<Widget> makeSettingsHub(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<HubBody>(s, a);
}

void forgetHubFocus() noexcept
{
    memory().clear();
}
} // namespace gui::screens::utility
