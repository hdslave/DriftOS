#include "gui/widgets/WaveNav.h"

#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Toggle.h"

namespace gui
{
void WaveNav::draw(DrawList& dl, const UiContext& ctx, const WaveformModel& m, float plotW, bool redo,
                   bool edits) const
{
    WaveformEditor::drawOverview(dl, ctx, overview(), m);
    const bool loaded = m.frames > 0;
    const auto zoomKey = [&](Key k, std::string_view sign, bool usable) {
        const auto r = key(k);
        const auto& p = ctx.palette;
        draw::controlFace(dl, p, r, ! usable ? p.surface1 : held_ == k ? p.surface3 : p.surface2, gui::tokens::radiusS);
        dl.text(r.x + r.w / 2, CapMid {r.y + r.h / 2}, Align::Centre, TextStyleId::ValueL,
                usable ? p.text1 : p.text3, sign);
    };
    zoomKey(Key::ZoomOut, "\xE2\x88\x92", loaded && m.zoomX > 1.001); // −
    zoomKey(Key::ZoomIn, "+", loaded && m.zoomX < WaveView::maxZoom(m.frames, plotW) * 0.999);
    if (undo_)
        Button::draw(dl, ctx, key(Key::Undo), {.label = redo ? "REDO" : "UNDO", .disabled = ! edits});
}

WaveNav::Key WaveNav::down(float x, float y, double nowMs) noexcept
{
    held_ = Key::None;
    for (int k = 1; k <= keys(); ++k)
        if (const auto which = static_cast<Key>(k); contains(key(which), x, y))
        {
            held_ = which == Key::Undo ? Key::None : which; // UNDO once a press
            nextMs_ = nowMs + kRepeatAfterMs;
            return which;
        }
    return Key::None;
}

WaveNav::Key WaveNav::tick(double nowMs) noexcept
{
    if (! held() || nowMs < nextMs_)
        return Key::None;
    nextMs_ = nowMs + kRepeatMs;
    return held_;
}

void drawWaveKey(DrawList& dl, const UiContext& ctx, RectF r, const WaveKey& k)
{
    if (k.toggle)
        Toggle::draw(dl, ctx, r, {.label = k.label, .on = k.on, .disabled = k.disabled, .focused = k.focused});
    else
        Button::draw(dl, ctx, r, {.label = k.label,
                                  .style = k.primary       ? ButtonStyle::Primary
                                           : k.destructive ? ButtonStyle::Destructive
                                                           : ButtonStyle::Plain,
                                  .disabled = k.disabled,
                                  .focused = k.focused,
                                  .line2 = k.line2});
}
} // namespace gui
