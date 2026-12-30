// SELECT PLUGIN and SELECT EFFECT PLUGIN opened while the plug-in scan still runs (their view's `scanning`; else they
// open as the popup itself): the list shows the scan's row, and once the view says the scan has finished the popup is
// built again from the view (SELECT PLUGIN's is then the grid of categories), so what the scan found appears without
// opening the picker again. Otherwise the popup it holds, unchanged (input, drawing, choice).
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/UiState.h"
#include "gui/widgets/LoadingWave.h"

#include <functional>
#include <memory>
#include <string_view>
#include <utility>

namespace gui::popups
{
class ScanList final : public PopupWidget
{
public:
    using Make = std::function<std::unique_ptr<PopupWidget>()>; // the picker as the view gives it now
    using Scanning = std::function<bool()>;                     // the view's scan still runs

    ScanList(Make make, Scanning scanning)
        : PopupWidget(PopupSpec::Kind::List), make_(std::move(make)), scanning_(std::move(scanning)),
          list_(make_()), waiting_(scanning_())
    {
    }
    RectF bounds() const noexcept override
    {
        sync();
        return list_->bounds();
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        refresh();
        sync();
        list_->build(dl, ctx);
        if (waiting_ && ! closed)
        {
            const auto b = list_->bounds();
            wave_.draw(dl, ctx.palette, ctx.nowMs, state && state->reduceMotion,
                       {b.right() - 164, b.y + (layout::popupTitleH - 30) / 2, 104, 30});
        }
    }
    bool dirty(double nowMs) const override
    {
        return refresh() || (waiting_ && ! closed && wave_.dirty(nowMs)) || list_->dirty(nowMs);
    }
    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        refresh();
        sync();
        if (e.control == hal::Control::Back && e.kind == hal::ControlEvent::Kind::Press)
        {
            back(); // closed before the picker's onBack opens its parent (the nesting depth)
            return true;
        }
        const bool used = list_->handle(e, ctx);
        closed = closed || list_->closed;
        return used;
    }
    bool textKey(TextKey k) override
    {
        if (k == TextKey::Escape)
        {
            back();
            return true;
        }
        const bool used = list_->textKey(k);
        closed = closed || list_->closed;
        return used;
    }
    bool text(std::string_view utf8) override
    {
        const bool used = list_->text(utf8);
        closed = closed || list_->closed;
        return used;
    }
    void cancel() override
    {
        list_->cancel();
        closed = true;
    }
    void back() override // the list's onBack (SELECT FX's PLUGIN: back to the groups), as a plain list's
    {
        if (closed)
            return;
        closed = true;
        list_->back();
    }

private:
    // The scan has finished since the picker was built: built again (it allocates once, as a popup that opens). True
    // when it was.
    bool refresh() const
    {
        if (! waiting_ || scanning_())
            return false;
        waiting_ = false;
        list_ = make_();
        return true;
    }
    void sync() const // what the shell set on this popup, for the one it draws
    {
        list_->dx = dx;
        list_->dy = dy;
        list_->state = state;
        list_->host = host;
        list_->openedMs = openedMs;
        list_->closedMs = closedMs;
    }

    Make make_;
    Scanning scanning_;
    mutable std::unique_ptr<PopupWidget> list_;
    mutable bool waiting_;
    LoadingWave wave_ {52, 24};
};
} // namespace gui::popups
