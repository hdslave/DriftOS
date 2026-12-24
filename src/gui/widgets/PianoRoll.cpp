// The piano roll's drawing and hit tests (ported from opensp's v0.5 roll; no allocation in draw).
#include "gui/widgets/PianoRoll.h"

#include "gui/theme/Theme.h"

#include "base/Limits.h"

#include <array>
#include <cstdio>

namespace gui
{
namespace tk = ::gui::tokens;
namespace
{
constexpr bool isBlack(int note) noexcept
{
    switch (note % 12)
    {
    case 1:
    case 3:
    case 6:
    case 8:
    case 10:
        return true;
    default:
        return false;
    }
}
} // namespace

std::string_view PianoRoll::noteName(int note) noexcept
{
    // C0 = 0. Even the longest label (F#10) fits with its terminator.
    static constexpr auto names = [] {
        std::array<std::array<char, 5>, 128> labels {};
        for (int pitch = 0; pitch < static_cast<int>(labels.size()); ++pitch)
        {
            auto& label = labels[static_cast<std::size_t>(pitch)];
            label[0] = "CCDDEFFGGAAB"[pitch % 12];
            int next = 1;
            if (isBlack(pitch))
                label[next++] = '#';
            if (pitch >= 120)
                label[next++] = '1';
            label[next] = static_cast<char>('0' + pitch / 12 % 10);
        }
        return labels;
    }();
    return names[static_cast<std::size_t>(std::clamp(note, 0, 127))].data();
}

int PianoRollModel::displayLength(const RollNote& n) const noexcept
{
    for (const auto& h : held)
        if (h.step == n.step && (h.pitch < 0 || h.pitch == n.note))
            return std::max(kMinHoldTicks, h.length);
    return n.length;
}

int PianoRollModel::pick(float x, float y) const noexcept
{
    const auto g = gridRect();
    if (x < g.x || x >= g.x + g.w || y < g.y || y >= g.y + g.h)
        return -1;
    const int pitch = noteAt(x, y);
    int found = -1;
    float nearest = 2.0f;
    for (std::size_t i = 0; i < notes.size(); ++i) // favour a direct hit over a neighbour's touch margin
    {
        const auto& n = notes[i];
        if (n.note != pitch)
            continue;
        const float x0 = xOfTick(n.start);
        const float x1 = xOfTick(n.start + displayLength(n));
        if (x1 <= g.x || x0 >= g.right())
            continue;
        const float distance = std::max({0.0f, x0 - x, x - x1});
        if (distance <= nearest)
        {
            nearest = distance;
            found = static_cast<int>(i);
        }
    }
    return found;
}

void PianoRollModel::rowOf(int index, int* first, int* count) const noexcept
{
    if (index < 0 || index >= static_cast<int>(notes.size()))
    {
        *first = -1;
        *count = 0;
        return;
    }
    const int pitch = notes[static_cast<std::size_t>(index)].note;
    *first = -1;
    *count = 0;
    for (std::size_t i = 0; i < notes.size(); ++i)
        if (notes[i].note == pitch)
        {
            if (*first < 0)
                *first = static_cast<int>(i);
            ++*count;
        }
}

void PianoRoll::draw(DrawList& dl, const UiContext& ctx, const PianoRollModel& m)
{
    const auto& p = ctx.palette;
    const auto g = m.gridRect();
    const auto lane = m.laneRect();
    const auto keys = m.keysRect();
    const auto in = m.inner();
    const float stepW = g.w / static_cast<float>(std::max(1, m.lengthSteps));
    const int firstTick = m.firstStep * 120;
    const int endTick = firstTick + m.lengthSteps * 120;
    const auto* selection = m.selected >= 0 && m.selected < static_cast<int>(m.notes.size())
                                ? &m.notes[static_cast<std::size_t>(m.selected)]
                                : nullptr;

    dl.fill(m.panel, p.surface1, tk::radiusM);
    // Give the grid and velocity lane the same beat shading and timing guides.
    dl.fill(g, p.surface2);
    dl.fill(lane, p.surface2);
    const auto timeBand = [&](float x, float w, std::uint32_t ink)
    {
        dl.fill({x, g.y, w, g.h}, ink);
        dl.fill({x, lane.y, w, lane.h}, ink);
    };
    for (int step = m.firstStep + 4; step < m.firstStep + m.lengthSteps; step += 8)
    {
        const float x = m.xOfTick(step * 120);
        timeBand(x, std::min(4 * stepW, g.right() - x), theme::withOpacity(p.text1, 0.035f));
    }
    const int bottom = static_cast<int>(std::floor(m.topNote - g.h / m.rowH));
    for (int n = bottom; n <= static_cast<int>(m.topNote) + 1; ++n)
    {
        if (n < 0 || n > 127)
            continue;
        const float y = m.noteY(static_cast<float>(n));
        if (y + m.rowH <= g.y || y >= g.y + g.h)
            continue;
        const float y0 = std::max(y, g.y), y1 = std::min(y + m.rowH, g.bottom());
        if (selection && n == selection->note)
            dl.fill({g.x, y0, g.w, y1 - y0}, p.accentWeak);
        else if (isBlack(n))
            dl.fill({g.x, y0, g.w, y1 - y0}, theme::withOpacity(0xFF000000u, 0.20f));
        if (n % 12 == 0 || m.rowH >= 6.0f)
            dl.fill({g.x, y1 - 1, g.w, 1}, n % 12 == 0 ? p.borderStrong : theme::withOpacity(p.border, 0.5f));
    }

    if (selection && selection->step >= m.firstStep && selection->step < m.firstStep + m.lengthSteps)
        timeBand(m.xOfTick(selection->step * 120), stepW, theme::withOpacity(p.accent, 0.12f));
    for (int t = firstTick; t <= endTick; t += 30)
    {
        const float x = m.xOfTick(t);
        const bool bar = t % 1920 == 0, beat = t % 480 == 0, step = t % 120 == 0;
        if (beat)
            timeBand(x - 0.8f, 1.6f, bar ? p.text3 : theme::withOpacity(p.borderStrong, 0.85f));
        else if ((step && stepW >= 14.0f) || stepW >= 160.0f)
            dl.fill({x - 0.5f, g.y, 1, g.h}, theme::withOpacity(p.borderStrong, 0.45f));
    }

    // Keep narrow rows readable and separate adjacent onsets, even at the same pitch.
    const float mutedA = m.muted ? 0.4f : 1.0f;
    RectF selectedKey {};
    for (std::size_t i = 0; i < m.notes.size(); ++i)
    {
        const auto& n = m.notes[i];
        const int length = m.displayLength(n);
        const float x0 = std::max(m.xOfTick(n.start), g.x);
        const float x1 = std::min(m.xOfTick(n.start + length), g.x + g.w);
        if (x1 - x0 < 0.5f)
            continue;
        const float y = m.noteY(static_cast<float>(n.note));
        if (y + m.rowH <= g.y || y >= g.y + g.h)
            continue;
        const float inset = std::min(1.6f, m.rowH * 0.12f);
        const float top = std::max(g.y, y + inset);
        const float bottomEdge = std::min(g.bottom(), y + m.rowH - inset);
        if (bottomEdge <= top)
            continue;
        const float gap = x1 - x0 >= 8 && x1 < g.right() ? 1.6f : 0;
        const RectF key {x0, top, x1 - x0 - gap, bottomEdge - top};
        const bool selected = &n == selection;
        const auto ink = selected ? p.accent : theme::mix(m.colour, p.text1, 0.12f + 0.38f * n.velocity / 127.0f);
        dl.fill(key, theme::withOpacity(ink, mutedA), std::min(3.0f, key.h / 2));
        if (selected)
            selectedKey = key;
    }
    // Paint live input even before the recorder publishes its step. Keep it out of hit testing.
    for (const auto& n : m.liveNotes)
    {
        const float y = m.noteY(static_cast<float>(n.note));
        const float top = std::max(g.y, y + 0.5f);
        const float bottomEdge = std::min(g.bottom(), y + m.rowH - 0.5f);
        const float x = m.xOfTick(n.start);
        const float left = std::max(g.x, x);
        const float right = std::min(g.right(), std::max(x + 3.f, m.xOfTick(n.start + n.length)));
        if (n.start < endTick && n.start + n.length > firstTick && bottomEdge > top && right > left)
            dl.fill({left, top, right - left, bottomEdge - top}, p.accent, 1);
    }
    // A later onset on the same pitch must not cover the selection outline.
    if (selectedKey.w > 0)
        dl.stroke({selectedKey.x - 1, selectedKey.y - 1, selectedKey.w + 2, selectedKey.h + 2},
                  p.text1, 2, std::min(3.0f, selectedKey.h / 2));

    dl.fill({lane.x, lane.bottom() - 4, lane.w, 1}, p.borderStrong);
    dl.text(keys.x + keys.w / 2, CapMid {lane.y + lane.h / 2}, Align::Centre, TextStyleId::Label, p.text2, "VEL");
    // A chord shares one stem, as tall as its loudest note, with a mark across it at each softer note's velocity. The
    // selected note's own stem stands in front.
    int coincident = 0, lastStart = -1;
    for (std::size_t i = 0, next = 0; i < m.notes.size(); i = next)
    {
        const auto& first = m.notes[i];
        if (first.slot >= base::kMidiNotesPerStep)
        {
            next = i + 1;
            if (first.start < firstTick || first.start >= endTick)
                continue;
            coincident = first.start == lastStart ? coincident + 1 : 0;
            lastStart = first.start;
            const float w = std::clamp(stepW / 9.f, 1.f, 6.f);
            const float x = std::min(m.xOfTick(first.start) + static_cast<float>(coincident) * (w + 0.5f), lane.right() - w);
            const float h = std::max(2.0f, (lane.h - 8) * first.velocity / 127.0f);
            dl.fill({x, lane.bottom() - 4 - h, w, h},
                    theme::withOpacity(selection == &first ? p.accent : theme::mix(m.colour, p.text1, 0.4f), mutedA), 1);
            continue;
        }
        int loudest = 0;
        for (next = i; next < m.notes.size() && m.notes[next].step == first.step; ++next)
            loudest = std::max(loudest, static_cast<int>(m.notes[next].velocity));
        if (! m.stemShown(first))
            continue;
        const auto column = m.stemColumn(first);
        const float x = column.x, w = column.w;
        const auto height = [&](int velocity) {
            return std::max(2.0f, (lane.h - 8) * static_cast<float>(velocity) / 127.0f);
        };
        const auto stem = [&](int velocity, std::uint32_t ink) {
            const float h = height(velocity);
            dl.fill({x, lane.bottom() - 4 - h, w, h}, theme::withOpacity(ink, mutedA), 1);
        };
        const int chosen = selection && selection->step == first.step ? selection->velocity : 0;
        if (loudest > chosen)
            stem(loudest, theme::mix(m.colour, p.text1, 0.4f));
        if (chosen > 0)
            stem(chosen, p.accent);
        for (std::size_t k = i; k < next; ++k)
            if (const int v = m.notes[k].velocity; v < loudest && &m.notes[k] != selection)
                dl.fill({x, lane.bottom() - 4 - height(v), w, 2}, theme::withOpacity(p.text1, mutedA));
    }
    dl.fill({g.x, lane.y - 0.5f, g.w, 1}, p.border);

    // White keys meet halfway behind the shorter black keys, or directly at E/F and B/C.
    constexpr auto blackKey = 0xFF15181Du;
    const auto whiteKey = theme::mix(p.text3, 0xFFFFFFFFu, 0.75f);
    const auto seam = theme::mix(whiteKey, blackKey, 0.50f);
    dl.fill(keys, whiteKey);
    for (int n = bottom; n <= static_cast<int>(m.topNote) + 1; ++n)
    {
        if (n < 0 || n > 127)
            continue;
        const float y = m.noteY(static_cast<float>(n));
        if (y + m.rowH <= keys.y || y >= keys.y + keys.h)
            continue;
        const float y0 = std::max(y, keys.y), y1 = std::min(y + m.rowH, keys.y + keys.h);
        const bool selected = selection && selection->note == n;
        const bool black = isBlack(n);
        const float w = black && ! selected ? keys.w * 0.75f : keys.w;
        if (black || selected)
            dl.fill({keys.x, y0, w, y1 - y0}, selected ? p.accent : blackKey);
        if (black && ! selected)
            dl.fill({keys.x + w, (y0 + y1) / 2, keys.w - w, 1}, seam);
        else if (! black && n > 0 && ! isBlack(n - 1))
            dl.fill({keys.x, y1 - 1, keys.w, 1}, seam);
        if (y1 - y0 >= 12.0f && (selected || ! black || m.rowH >= 16.0f))
            dl.text(keys.x + w / 2, CapMid {(y0 + y1) / 2}, Align::Centre, TextStyleId::Caption,
                    selected ? p.onAccent : (black ? 0xFFFFFFFFu : blackKey), noteName(n));
    }
    if (m.rowH < 12.0f)
    {
        // Draw the octave labels last so neighbouring keys cannot paint over small rows.
        for (int n = 0; n <= 127; n += 12)
        {
            const float y = m.noteY(static_cast<float>(n));
            if (y + m.rowH <= keys.y || y >= keys.bottom())
                continue;
            const float cy = std::clamp(y + m.rowH / 2, keys.y + 7, keys.bottom() - 7);
            const bool selected = selection && selection->note == n;
            dl.fill({keys.x, cy - 7, keys.w - 8, 14}, selected ? p.accent : whiteKey);
            dl.text(keys.x + keys.w / 2, CapMid {cy}, Align::Centre, TextStyleId::Caption,
                    selected ? p.onAccent : blackKey, noteName(n));
        }
    }
    dl.fill({keys.x + keys.w - 0.5f, keys.y, 1, keys.h}, p.borderStrong);

    // Use the step keys' numbers on one bar, and bar.beat positions in the pattern overview.
    dl.fill({in.x, in.y, in.w, m.kRulerH + m.kGap}, p.surface1);
    const bool single = m.lengthSteps <= base::kStepsPerBar;
    const CapMid mid {in.y + m.kRulerH / 2};
    char label[24];
    if (single)
    {
        std::snprintf(label, sizeof label, "BAR %d", m.firstStep / base::kStepsPerBar + 1);
        dl.text(keys.x + keys.w / 2, mid, Align::Centre, TextStyleId::Label, p.text1, label);
    }
    else
    {
        const float start = m.xOfTick(m.editBar * base::kStepsPerBar * 120);
        const float end = std::min(start + base::kStepsPerBar * stepW, g.right());
        if (end > start)
            dl.fill({start, in.y, end - start, m.kRulerH}, p.accentWeak, tk::radiusXs);
    }
    for (int step = m.firstStep; step < m.firstStep + m.lengthSteps; ++step)
    {
        const float x = m.xOfTick(step * 120);
        const bool bar = step % base::kStepsPerBar == 0, beat = step % 4 == 0;
        if (beat || single)
            dl.fill({x, g.y - (beat ? 7.0f : 4.0f), 2, beat ? 7.0f : 4.0f}, beat ? p.text2 : p.borderStrong);
        if (single)
        {
            const bool selected = selection && step == selection->step;
            std::snprintf(label, sizeof label, "%d", step % base::kStepsPerBar + 1);
            if (selected)
                dl.fill({x + stepW / 2 - 18, in.y, 36, m.kRulerH}, p.accent, tk::radiusXs);
            dl.text(x + stepW / 2, mid, Align::Centre, beat || selected ? TextStyleId::BodyStrong : TextStyleId::Label,
                    selected ? p.onAccent : beat ? p.text1 : p.text2, label);
        }
        else if ((bar || (beat && stepW * 4 >= 52)) && x + 38 <= g.right())
        {
            std::snprintf(label, sizeof label, "%d.%d", step / base::kStepsPerBar + 1,
                          step % base::kStepsPerBar / 4 + 1);
            dl.text(x + 4, mid, Align::Left, TextStyleId::Label, bar ? p.text1 : p.text2, label);
        }
    }

    // The playhead: the pattern position, ruler → lane bottom.
    if (m.playFraction >= 0.0f && m.playFraction < 1.0f)
    {
        const float x = g.x + g.w * m.playFraction;
        dl.fill({x - 1.0f, in.y, 2.0f, lane.y + lane.h - in.y}, p.play);
    }
}
} // namespace gui
