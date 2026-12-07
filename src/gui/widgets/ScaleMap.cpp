#include "gui/widgets/ScaleMap.h"

#include "params/Display.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace sc = ::params::display::scales;
constexpr int kRows = 16, kColumns = 4;
int floorMod(int a, int n) noexcept
{
    return ((a % n) + n) % n;
}
float flash(double nowMs, double sinceMs) noexcept // pad-flash: 1 → 0 over motion.pad-flash
{
    const double t = nowMs - sinceMs;
    return t >= 0 && t < tk::motionPadFlashMs ? static_cast<float>(1.0 - t / tk::motionPadFlashMs) : 0.0f;
}
} // namespace

void ScaleMap::draw(DrawList& dl, const UiContext& ctx, const ScaleMapModel& m)
{
    const auto& p = ctx.palette;
    draw::plotPanel(dl, p, kPanel, tk::radiusM);
    const int n = sc::degreeCount(m.mask);
    const int first = sc::midiFirstPadDegree(m.area, m.degreeOffset);
    int baseRow = kBaseRow;
    if (m.followSelection)
    {
        const int delta = m.selectedDegree - first;
        const int row = (delta - floorMod(delta, kColumns)) / kColumns;
        baseRow = std::clamp(baseRow, row, row + kRows - 1);
    }
    const float f = flash(ctx.nowMs, m.flashSinceMs);
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kColumns; ++c)
        {
            const int d = (baseRow - r) * kColumns + c + first;
            const RectF cell{kX + static_cast<float>(c) * (kCellW + kGap), kY + static_cast<float>(r) * kPitch, kCellW,
                             kCellH};
            if (d == m.selectedDegree)
                dl.fill(cell, p.text1, tk::radiusXs);
            else if (floorMod(d, n) == 0)
                dl.fill(cell, m.colour, tk::radiusXs);
            else
                dl.fill(cell, theme::withOpacity(m.colour, 0.35f), tk::radiusXs);
            if (d == 0) // the root's dog-ear
                for (int k = 0; k < 8; ++k)
                    dl.fill({cell.x, cell.y + static_cast<float>(k), 8.0f - static_cast<float>(k), 1}, p.accent);
            if (d == m.flashDegree && f > 0)
                dl.fill(cell, theme::withOpacity(p.text1, 0.6f * f), tk::radiusXs);
        }
    const int top = std::max(0, baseRow - 3);
    const int bottom = std::min(kRows - 1, baseRow);
    if (top <= bottom)
    {
        const float y = kY + static_cast<float>(top) * kPitch;
        const float height = static_cast<float>(bottom - top + 1) * kPitch + 4;
        dl.stroke({kX - 4, y - 4, kColumns * kCellW + (kColumns - 1) * kGap + 8, height}, p.text1, 2, tk::radiusS);
    }
}

RectF PadMap::cell(int pad) noexcept
{
    const int r = 3 - pad / 4, c = pad % 4;
    return {kPanel.x + static_cast<float>(c) * (kCellW + kGap), kPanel.y + static_cast<float>(r) * (kCellH + kGap),
            kCellW, kCellH};
}

int PadMap::padAt(float x, float y) noexcept
{
    for (int pd = 0; pd < base::kPads; ++pd)
    {
        const auto r = cell(pd);
        if (x >= r.x && x < r.right() && y >= r.y && y < r.bottom())
            return pd;
    }
    return -1;
}

void PadMap::draw(DrawList& dl, const UiContext& ctx, const PadMapModel& m)
{
    const auto& p = ctx.palette;
    const bool drums = m.drumNotes.size() == base::kPads;
    static constexpr const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const float f = flash(ctx.nowMs, m.flashSinceMs);
    const int first = sc::midiFirstPadDegree(m.area, m.degreeOffset);
    const int degrees = sc::degreeCount(m.mask);
    for (int pd = 0; pd < base::kPads; ++pd)
    {
        const auto c = cell(pd);
        char lab[12];
        if (m.midi)
        {
            const int note = drums ? m.drumNotes[static_cast<std::size_t>(pd)]
                                   : sc::midiPadNote(pd, m.mask, m.rootNote, m.area, m.degreeOffset);
            if (note < 0 || note > 127)
                std::snprintf(lab, sizeof lab, "%s", "OFF");
            else
                std::snprintf(lab, sizeof lab, "%s%d", names[note % 12], note / 12);
        }
        else
        {
            const int semi = params::display::scales::padSemitones(pd, m.mask, m.keyShift, m.area);
            std::snprintf(lab, sizeof lab, semi > 0 ? "+%d" : "%d", semi);
        }
        const auto i = static_cast<std::size_t>(pd);
        const std::string_view drumName = drums && i < m.drumNames.size() && m.drumNotes[i] <= 127
                                             ? std::string_view(m.drumNames[i]) : std::string_view {};
        const std::string_view label = drumName.empty() ? std::string_view(lab) : drumName;
        const TextClip labelClip = drumName.empty() ? TextClip {} : TextClip {c.x + 8, c.right() - 8};
        const float cx = c.x + kCellW / 2, cy = c.y + kCellH / 2;
        const int degree = drums ? pd : first + pd;
        if (degree == m.selectedDegree) // the selected key (the manual's 1.6), white
        {
            dl.fill(c, p.text1, tk::radiusM);
            dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Value, p.onAccent, label, 0, labelClip);
        }
        else if (! drums && floorMod(degree, degrees) == 0)
        {
            dl.fill(c, m.colour, tk::radiusM);
            dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Value, p.onAccent, label, 0, labelClip);
        }
        else
        {
            dl.fill(c, p.surface2, tk::radiusM);
            dl.fill(c, theme::withOpacity(m.colour, p.hdslave ? 0.18f : 0.35f), tk::radiusM);
            dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Value, p.text1, label, 0, labelClip);
        }
        if (! drums && degree == 0) // the root key: accent corner triangle (the manual's dog-ear) and its caption
        {
            for (int k = 0; k < 16; ++k) // lint-ok: notch steps
                dl.fill({c.x + (k < 8 ? 8.0f - static_cast<float>(k) : 0.0f), c.y + static_cast<float>(k),
                         24.0f - static_cast<float>(k) - (k < 8 ? 8.0f - static_cast<float>(k) : 0.0f), 1},
                        p.accent);
            char rootLabel[24];
            std::snprintf(rootLabel, sizeof rootLabel, "ROOT \xC2\xB7 PAD %d", pd + 1);
            dl.text(cx, c.y + kCellH - 16, Align::Centre, TextStyleId::Caption, p.onAccent, rootLabel);
        }
        if (pd == m.flashPad && f > 0) // pad-flash like a TrackTile hit (root-octave pads stay solid underneath)
            dl.fill(c, theme::withOpacity(p.text1, 0.3f * f), tk::radiusM);
    }
}
} // namespace gui
