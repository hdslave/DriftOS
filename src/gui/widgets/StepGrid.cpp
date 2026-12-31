#include "gui/widgets/StepGrid.h"

#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"

#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr const char* kNumbers[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                    "9", "10", "11", "12", "13", "14", "15", "16"};

void trigger(DrawList& dl, const tk::Palette& p, RectF r, const StepCellView& c, std::uint32_t colour, float dim)
{
    const float cx = r.x + r.w / 2;
    const float corner = p.cloudPop ? theme::cloud::bankRadius : p.noir ? 0 : tk::radiusS;
    // A locked step (any p-lock) in a lighter tint of the track colour, as on the step keys.
    const auto cellColour = c.locked ? theme::withOpacity(0xFF000000u | theme::lockedTint(colour), dim)
                                     : theme::withOpacity(colour, dim);
    switch (c.kind)
    {
    case StepKind::Full:
        dl.fill(r, cellColour, corner);
        break;
    case StepKind::Half: // OQ-09: HALF drawn as the bottom half
        dl.fill({r.x, r.y + r.h / 2, r.w, r.h / 2}, cellColour, corner);
        break;
    case StepKind::Param:
        dl.stroke({r.x + 1, r.y + 1, r.w - 2, r.h - 2}, cellColour, 2, corner);
        dl.fill({cx - 4, r.y + r.h / 2 - 4, 8, 8}, p.mod, 4);
        break;
    case StepKind::Empty:
        break;
    }
    if (! p.noir && ! p.cloudPop && (c.kind == StepKind::Full || c.kind == StepKind::Half))
        dl.fill({r.x + 4, r.bottom() - 5, r.w - 8, 3}, theme::withOpacity(p.bg, 0.4f * dim), 1.5f);
}

void glassKeys(DrawList& dl, const tk::Palette& p, const StepGridModel& m, float dim)
{
    constexpr float px = theme::cloud::px;
    constexpr float radius = theme::cloud::bankRadius;
    dl.fill(StepGrid::kPanel, theme::withOpacity(p.surface1, 0.53f), 26);
    for (int n = 1; n <= kStepsPerBar; ++n)
    {
        const auto face = StepGrid::glassFace(n);
        const auto& c = m.cells[static_cast<std::size_t>(n - 1)];
        const bool beat = (n - 1) % 4 == 0;
        const bool target = (m.targets >> (n - 1) & 1u) != 0;
        const bool held = (m.heldSteps >> (n - 1) & 1u) != 0;
        if (target)
            dl.fill({face.x - 3 * px, face.y - 3 * px, face.w + 6 * px, face.h + 6 * px},
                    p.accentWeak, radius + 3 * px);
        dl.fill(face, theme::withOpacity(p.surface1, beat ? 0.84f : 0.57f), radius);
        if (held || target)
            dl.fill(face, theme::withOpacity(p.accentWeak, 0.58f), radius);
        trigger(dl, p, StepGrid::cell(n), c, m.colour, dim);
    }
    theme::cloud::drawBank(dl, theme::cloud::Bank::Steps, StepGrid::glassFace(1), StepGrid::kPitch, p.onAccent);
}

void glassNumber(DrawList& dl, const tk::Palette& p, const StepGridModel& m, int n)
{
    constexpr float px = theme::cloud::px;
    constexpr float radius = theme::cloud::bankRadius;
    const auto face = StepGrid::glassFace(n);
    const bool playing = n == m.playStep;
    const bool held = (m.heldSteps >> (n - 1) & 1u) != 0;
    const bool marked = playing || held || (n - 1) % 4 == 0;
    const float cx = face.x + face.w / 2;
    const float cy = face.y + 11.5f * px;
    if (playing)
        dl.stroke({face.x - px, face.y - px, face.w + 2 * px, face.h + 2 * px}, p.playhead, 2 * px, radius + px);
    if (held)
        dl.stroke({face.x + px, face.y + px, face.w - 2 * px, face.h - 2 * px}, p.accent, 2 * px, radius - px);
    if (marked)
        dl.fill({cx - 11 * px, cy - 7.5f * px, 22 * px, 15 * px}, playing ? p.playhead : p.accent, 7.5f * px);
    dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::BodyStrong, marked ? p.onAccent : p.text1, kNumbers[n - 1]);
}
} // namespace

int StepGrid::stepAt(float x, float y) noexcept
{
    if (y < kCellY - 8 || y >= kCellY + kCellH + 8 || x < kCellX0 - 8)
        return 0;
    const int n = static_cast<int>((x - kCellX0 + 8) / kPitch) + 1;
    return n >= 1 && n <= kStepsPerBar ? n : 0;
}

void StepGrid::draw(DrawList& dl, const UiContext& ctx, const StepGridModel& m)
{
    const auto& p = ctx.palette;
    const float dim = m.muted ? 0.4f : 1.0f;
    if (p.cloudPop)
        glassKeys(dl, p, m, dim);
    else
        draw::plotPanel(dl, p, kPanel, tk::radiusM);
    const float corner = p.cloudPop ? theme::cloud::bankRadius : p.noir ? 0 : tk::radiusS;
    const float outer = p.noir ? 0 : tk::radiusM;
    const auto keys = m.muted ? theme::faded(p, dim) : p;
    for (int n = 1; n <= kStepsPerBar; ++n)
    {
        const auto r = cell(n);
        const float cx = r.x + r.w / 2;
        const bool boxed = (n - 1) % 4 == 0; // 1, 5, 9, 13 (UID-751)
        const auto& c = m.cells[static_cast<std::size_t>(n - 1)];
        if (p.cloudPop)
        {
            glassNumber(dl, p, m, n);
            if (c.kind == StepKind::Empty && c.slice < 0)
                dl.fill({cx - 7, r.y + r.h / 2 - 2, 14, 4}, theme::withOpacity(keys.border, 0.60f), 2);
        }
        else
        {
            if (boxed && ! p.noir)
                dl.stroke({cx - 14, 174, 28, 20}, p.text2, 1, tk::radiusXs);
            dl.text(cx, CapMid{184}, Align::Centre, TextStyleId::Label, boxed ? p.text1 : p.text2, kNumbers[n - 1]);
            const bool target = (m.targets >> (n - 1) & 1u) != 0;
            if (target)
                dl.fill({r.x - 4, r.y - 4, r.w + 8, r.h + 8}, p.accentWeak, outer);
            if (p.noir && c.kind == StepKind::Empty && ! target)
                dl.fill({cx - 1.6f, r.y + 8, 3.2f, r.h - 16}, boxed ? keys.text3 : keys.border);
            else
                draw::controlFace(dl, keys, r, keys.surface2, tk::radiusS);
            trigger(dl, p, r, c, m.colour, dim);
        }
        // Only FULL fills the top half behind the count or slice number.
        const auto topInk = c.kind == StepKind::Full ? theme::trackLabelInk(p) : p.text1;
        if ((c.kind == StepKind::Full || c.kind == StepKind::Half) && c.retrigCount > 1)
        {
            char buf[16]; // lint-ok: text buffer size
            std::snprintf(buf, sizeof buf, "\xC3\x97%d", c.retrigCount);
            dl.text(cx, r.y + (c.slice >= 0 ? 68 : 18), Align::Centre, TextStyleId::Caption,
                    c.slice >= 0 ? theme::trackLabelInk(p) : topInk, buf);
        }
        if (c.slice >= 0)
        {
            char buf[16]; // lint-ok: text buffer size
            std::snprintf(buf, sizeof buf, "%02d", c.slice + 1);
            dl.text(cx, CapMid{r.y + 34}, Align::Centre, TextStyleId::ValueS, topInk, buf);
        }
        if ((m.outside >> (n - 1) & 1u) != 0) // POLYMETER: not in the track's loop
            dl.fill(r, theme::withOpacity(p.bg, 0.6f), corner);
        if (p.cloudPop)
            continue;
        if (boxed && ! p.noir)
            dl.fill({r.x - 4, r.y + 8, 2, r.h - 16}, keys.text2, 1);
        if (n == m.playStep)
            dl.stroke({r.x - 3, r.y - 3, r.w + 6, r.h + 6}, p.driftos ? p.warn : p.playhead, 2, outer);
        if ((m.heldSteps >> (n - 1) & 1u) != 0)
            draw::focusRing(dl, p, r, tk::radiusS);
    }
}
} // namespace gui
