#include "gui/screens/trackmenu/DeckDisplay.h"

#include "gui/screens/trackmenu/DeckKnobs.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ModuleCard.h"

#include <cmath>

namespace gui::screens
{
namespace tk = ::gui::tokens;

namespace
{
constexpr float kTextX = 52, kTextMid = 507; // the row of texts under the song
}

DeckDisplay::Shown DeckDisplay::shownOf(const DeckView* v) const noexcept
{
    if (v == nullptr)
        return {};
    const auto hundredths = [](double x) { return static_cast<std::int64_t>(std::llround(x * 100.0)); };
    return {v->state,
            doing(*v),
            ! v->error.empty(),
            v->searching,
            v->sync,
            static_cast<std::int64_t>(std::floor((wave_.seconds(*v) + 1e-6) * 10.0)),
            static_cast<std::int64_t>(std::floor((v->length + 1e-6) * 10.0)),
            hundredths(v->bpm()),
            hundredths((v->speed - 1.0) * 100.0)};
}

bool DeckDisplay::dirty(const DeckView* v, double nowMs) const noexcept
{
    return shownOf(v) != shown_ || (v != nullptr && wave_.dirty(*v, nowMs));
}

std::string_view DeckDisplay::doing(const DeckView& v) noexcept
{
    return v.held             ? (v.nudge ? "PLACE" : "SCRATCH")
           : v.cueing         ? "CUE"
           : ! v.playing      ? "PAUSED"
           : v.waiting        ? "WAITING"
           : v.nudging() == 0 ? "PLAYING"
           : v.nudging() > 0  ? "NUDGE +"
                              : "NUDGE -";
}

std::uint32_t DeckDisplay::inkOf(const DeckView& v, const tokens::Palette& p) noexcept
{
    return ! v.error.empty() ? p.warn : v.held || v.cueing || (v.playing && v.nudging() != 0) ? p.warn : v.playing ? p.accent : p.text2;
}

void DeckDisplay::nothing(DrawList& dl, const UiContext& ctx, const DeckView* v, RectF area)
{
    const auto& p = ctx.palette;
    std::string_view what = "NO SONG", more = "BROWSE loads one: WAV, AIFF, FLAC or MP3";
    auto ink = p.text2;
    if (v == nullptr)
        what = "NO DECK TRACK", more = "TRACK SETTING makes it one";
    else if (v->state == DeckView::State::Loading)
        what = "LOADING", more = v->name;
    else if (v->state == DeckView::State::Failed)
        what = "NOT LOADED", more = v->error, ink = p.warn;
    const float x = area.x + area.w / 2, y = area.y + area.h / 2;
    dl.text(x, CapMid {y - 14}, Align::Centre, TextStyleId::Title, ink, what);
    const float room = area.w - 48;
    const bool longer = ctx.measure && ctx.measure(TextStyleId::Body, more) > room; // a song's name: from its beginning
    dl.text(longer ? area.x + 24 : x, CapMid {y + 16}, longer ? Align::Left : Align::Centre, TextStyleId::Body, p.text2,
            more, 0, {area.x + 24, area.x + 24 + room});
}

void DeckDisplay::draw(DrawList& dl, const UiContext& ctx, const DeckView* v, std::uint32_t colour, bool focused)
{
    const auto& p = ctx.palette;
    shown_ = shownOf(v);
    if (v == nullptr || v->state == DeckView::State::Empty)
        ModuleCard::emptyPlace(dl, ctx, kArea, tk::radiusM);
    else
        draw::controlFace(dl, p, kArea, p.surface2, tk::radiusM, focused);
    if (v != nullptr && v->ready())
    {
        wave_.draw(dl, ctx, *v, colour);
        texts(dl, ctx, *v);
    }
    else
        nothing(dl, ctx, v, kArea);
    if (focused)
    {
        draw::focusRing(dl, p, kArea, tk::radiusM);
        ModuleCard::cornerTriangle(dl, kArea, p.accent);
    }
}

void DeckDisplay::texts(DrawList& dl, const UiContext& ctx, const DeckView& v) const
{
    const auto& p = ctx.palette;
    const double seconds = wave_.seconds(v);
    FixedText<16> gone, left; // lint-ok: text size
    DeckKnobs::time(seconds, gone);
    DeckKnobs::time(v.length - seconds, left);
    FixedText<24> minus, bpm;
    minus.format("-%.*s", static_cast<int>(left.view().size()), left.view().data());
    const bool aims = wave_.grip() == DeckWave::Grip::Aim;
    dl.text(kTextX, CapMid {kTextMid}, Align::Left, TextStyleId::ValueL, aims ? p.accent : p.text1, gone.view());
    dl.text(kTextX + 184, CapMid {kTextMid}, Align::Left, TextStyleId::Value, p.text2, minus.view());

    const float right = kArea.right() - (kTextX - kArea.x);
    const double percent = (v.speed - 1.0) * 100.0;
    if (v.beat > 0)
        bpm.format("%.2f", v.bpm());
    else
        bpm.format(percent == 0 ? "%.2f%%" : "%+.2f%%", percent);
    dl.text(right, CapMid {kTextMid}, Align::Right, TextStyleId::Value, p.text1, bpm.view());
    dl.text(right - 104, CapMid {kTextMid}, Align::Right, TextStyleId::Label, p.text2, v.beat > 0 ? "BPM" : "TEMPO");

    const bool broken = ! v.error.empty();
    const float middle = kArea.x + kArea.w / 2 + 64;
    dl.text(middle, CapMid {broken ? kTextMid - 11 : kTextMid}, Align::Centre, TextStyleId::Label, inkOf(v, p), doing(v));
    if (broken)
        dl.text(middle, CapMid {kTextMid + 12}, Align::Centre, TextStyleId::Caption, p.text2, v.error);
}
} // namespace gui::screens
