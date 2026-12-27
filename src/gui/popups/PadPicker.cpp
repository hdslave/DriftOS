#include "gui/popups/PadPicker.h"

#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>

namespace gui::popups
{
namespace
{
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;

class PadPicker final : public PopupWidget
{
public:
    explicit PadPicker(PadPickRequest r) : PopupWidget(PopupSpec::Kind::Grid), req_(std::move(r)) {}

    RectF bounds() const noexcept override { return place({208, 72, 864, 560}); }
    bool capturesPads() const override { return true; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto b = bounds();
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, layout::gridTitleH, req_.title, false, true, true);
        for (int t = 1; t <= base::kTracks; ++t)
        {
            const auto r = cell(t);
            const bool open = available(t);
            const auto* s = state != nullptr ? &state->tracks[static_cast<std::size_t>(t - 1)] : nullptr;
            const bool empty = s == nullptr || ! s->hasContent;
            if (empty && open)
                dl.stroke(r, p.borderStrong, 1.5f, tk::radiusS);
            else
                draw::controlFace(dl, p, r, open ? p.surface2 : p.surface1, tk::radiusS);
            const auto ink = host != nullptr ? screens::padInk(*host, t, ! open) : p.text2;
            dl.fill({r.x + 12, r.y + 12, 8, r.h - 24}, open ? ink : theme::withOpacity(ink, 0.35f), tk::radiusXs);
            char number[12];
            std::snprintf(number, sizeof number, "%d", t);
            dl.text(r.x + 32, CapMid {r.y + 30}, Align::Left, TextStyleId::ValueS, open ? p.text1 : p.text3, number);
            const std::string_view what = t == req_.source ? "THIS TRACK"
                                          : ! open         ? (s != nullptr ? s->typeBadge : "")
                                          : empty          ? "EMPTY"
                                                           : s->name;
            char clipped[64];
            const auto text = TrackTile::middleTruncate(what, r.w - 44, TextStyleId::Label, ctx.measure, clipped, sizeof clipped);
            dl.text(r.x + 32, CapMid {r.y + 70}, Align::Left, TextStyleId::Label, open ? p.text2 : p.text3, text);
            if (t == focus_)
                draw::focusRing(dl, p, r, tk::radiusS);
        }
        dl.text(b.x + b.w / 2, b.bottom() - 24, Align::Centre, TextStyleId::Body, p.text2,
                "Hit a pad or tap one. Its sample is replaced; UNDO brings it back.");
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (hal::isPad(e.control))
        {
            if (e.kind == Kind::Press)
                pick(hal::indexOf(e.control));
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (e.value == 0)
                return true;
            const int step = e.value > 0 ? 1 : -1;
            const int destination = std::abs(e.value) - 1;
            std::array<int, base::kTracks> targets {};
            int count = 0;
            int track = focus_ > 0 ? focus_ : step > 0 ? base::kTracks : 1;
            for (int n = 0; n < base::kTracks; ++n)
            {
                track = (track - 1 + step + base::kTracks) % base::kTracks + 1;
                if (! available(track))
                    continue;
                if (count == destination)
                {
                    focus_ = track;
                    return true;
                }
                targets[count++] = track;
            }
            if (count > 0)
                focus_ = targets[destination % count];
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (focus_ > 0)
                pick(focus_);
            return true;
        }
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            back();
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        const auto b = bounds();
        if (! contains(b, x, y) || (y < b.y + layout::gridTitleH && x >= b.right() - 64))
        {
            cancel();
            return true;
        }
        for (int t = 1; t <= base::kTracks; ++t)
            if (contains(cell(t), x, y))
                pick(t);
        return true;
    }

private:
    RectF cell(int track1) const noexcept
    {
        const auto b = bounds();
        const int col = (track1 - 1) % 4, row = 3 - (track1 - 1) / 4; // pad 1 stands bottom left
        return {b.x + 24 + 206 * static_cast<float>(col), b.y + 72 + 108 * static_cast<float>(row), 198, 100};
    }
    bool available(int track1) const
    {
        return track1 != req_.source && (host == nullptr || screens::trackMode(*host, track1) == 0);
    }
    void pick(int track1)
    {
        if (closed)
            return;
        if (! available(track1))
        {
            if (host != nullptr)
                host->showToast(track1 == req_.source ? "That pad already plays this sample" : "Choose a SAMPLE track's pad");
            return;
        }
        closed = true;
        if (req_.onPick)
            req_.onPick(track1 - 1);
    }

    PadPickRequest req_;
    int focus_ = 0;
};
} // namespace

std::unique_ptr<PopupWidget> padPicker(PadPickRequest r)
{
    return std::make_unique<PadPicker>(std::move(r));
}
} // namespace gui::popups
