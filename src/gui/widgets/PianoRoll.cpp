// The piano roll's drawing and hit tests (ported from opensp's v0.5 roll; no allocation in draw).
#include "gui/widgets/PianoRoll.h"

#include "gui/theme/Theme.h"

#include <array>
#include <cstdio>
#include <cstring>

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

std::string_view nameOf(int note) noexcept // the roll's NOTE label (catalogue convention: C0 = 0)
{
    static constexpr std::string_view kNames[] = {"C",  "C#", "D",  "D#", "E",  "F",
                                                  "F#", "G",  "G#", "A",  "A#", "B"};
    thread_local std::array<char, 8> b {};
    const int octave = note / 12;
    const auto n = kNames[static_cast<std::size_t>(note % 12)];
    std::size_t k = 0;
    for (const char c : n)
        b[k++] = c;
    if (octave >= 10)
        b[k++] = static_cast<char>('0' + octave / 10);
    b[k++] = static_cast<char>('0' + octave % 10);
    return {b.data(), k};
}
} // namespace

int PianoRollModel::pick(float x, float y) const noexcept
{
    const auto g = gridRect();
    if (x < g.x || x >= g.x + g.w || y < g.y || y >= g.y + g.h)
        return -1;
    const int pitch = noteAt(x, y);
    int found = -1;
    for (std::size_t i = 0; i < notes.size(); ++i) // the topmost of the segment's bars
    {
        const auto& n = notes[i];
        if (n.note != pitch)
            continue;
        const float x0 = xOfTick(n.start);
        const float x1 = xOfTick(n.start + n.length);
        if (x >= x0 - 2 && x <= x1 + 2)
            found = static_cast<int>(i);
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
    const float span = static_cast<float>(std::max(1, m.lengthSteps)) * 120.0f;
    const float tickW = g.w / span;

    dl.fill(m.panel, p.surface1, tk::radiusM);
    // The grid: surface2, the black keys' rows darkened, the pitch lines.
    dl.fill(g, p.surface2);
    const int bottom = static_cast<int>(std::floor(m.topNote - g.h / m.rowH));
    for (int n = bottom; n <= static_cast<int>(m.topNote) + 1; ++n)
    {
        if (n < 0 || n > 127)
            continue;
        const float y = m.noteY(static_cast<float>(n));
        if (y + m.rowH <= g.y || y >= g.y + g.h)
            continue;
        if (isBlack(n))
            dl.fill({g.x, std::max(y, g.y), g.w, std::min(y + m.rowH, g.y + g.h) - std::max(y, g.y)},
                    theme::withOpacity(0xFF000000u, 0.16f));
        dl.fill({g.x, y + m.rowH - 0.5f, g.w, 1},
                (n % 12) == 0 ? p.borderStrong : theme::withOpacity(p.border, 0.5f));
    }

    // The vertical lines: bars read (text3), beats 70 %, 16ths 50 % when they are wide enough.
    const float stepW = tickW * 120.0f;
    for (int t = 0; t <= m.lengthSteps * 120; t += 30)
    {
        const float x = m.xOfTick(t);
        if (x > g.x + g.w + 0.5f)
            break;
        const bool bar = t % 1920 == 0, beat = t % 480 == 0, step = t % 120 == 0;
        if (bar || beat || (step && stepW >= 14.0f) || (stepW >= 160.0f))
            dl.fill({x - 0.5f, g.y, 1, g.h},
                    bar ? p.text3
                        : theme::withOpacity(p.borderStrong, beat ? 0.7f : 0.5f));
    }

    // The notes: the track colour lightened by the velocity; the selected one with the accent ring.
    const float mutedA = m.muted ? 0.4f : 1.0f;
    for (std::size_t i = 0; i < m.notes.size(); ++i)
    {
        const auto& n = m.notes[i];
        const float x0 = std::max(m.xOfTick(n.start), g.x);
        const float x1 = std::min(m.xOfTick(n.start + n.length), g.x + g.w);
        if (x1 - x0 < 0.5f)
            continue;
        const float y = m.noteY(static_cast<float>(n.note));
        if (y + m.rowH <= g.y || y >= g.y + g.h)
            continue;
        const float gh = std::max(1.0f, m.rowH - 4.0f);
        const auto c = theme::withOpacity(theme::mix(m.colour, 0xFFFFFFFFu, 0.28f + 0.30f * n.velocity / 127.0f), mutedA);
        dl.fill({x0, y + 2.0f, x1 - x0, gh}, c, std::min(3.0f, gh / 2.0f));
        if (static_cast<int>(i) == m.selected) // a direct stroke, not the focus ring: the rows are often too
            dl.stroke({x0 - 1, y + 1, x1 - x0 + 2, gh + 2}, p.accent, 2, // thin for the Classic cursor (it skips
                      std::min(3.0f, (gh + 2.0f) / 2.0f));              // rects under two edge pixels a side)
    }
    // The notes end at the grid's edges: what a row half scrolled out leaves below it is covered again (the gap
    // above the velocity lane); above, by the ruler's background, painted after the keys.
    dl.fill({g.x, g.y + g.h, g.w, m.kGap}, p.surface1);

    // The velocity lane: the onsets as ticks of their velocity (chords step sideways).
    dl.fill(lane, p.surface2);
    int chordStep = 0, chordTick = -1;
    for (std::size_t i = 0; i < m.notes.size(); ++i)
    {
        const auto& n = m.notes[i];
        if (n.start != chordTick)
        {
            chordTick = n.start;
            chordStep = 0;
        }
        const float x = m.xOfTick(n.start) + 3.0f * chordStep++;
        const float h = (lane.h - 14.0f) * n.velocity / 127.0f;
        dl.fill({x - 1.5f, lane.y + lane.h - 5.0f - h, 3.0f, h},
                theme::withOpacity(theme::mix(m.colour, 0xFFFFFFFFu, 0.4f), mutedA));
    }
    dl.fill({g.x, lane.y - 0.5f, g.w, 1}, p.border);

    // The keys' strip: white keys light, black keys dark; every C labelled, whatever the rows' height (the fitted
    // view's rows are fine: an octave is 12 of them apart, the labels never crowd).
    dl.fill(keys, p.surface1);
    for (int n = bottom; n <= static_cast<int>(m.topNote) + 1; ++n)
    {
        if (n < 0 || n > 127)
            continue;
        const float y = m.noteY(static_cast<float>(n));
        if (y + m.rowH <= keys.y || y >= keys.y + keys.h)
            continue;
        const float y0 = std::max(y, keys.y), y1 = std::min(y + m.rowH, keys.y + keys.h);
        if (isBlack(n))
            dl.fill({keys.x, y0, keys.w * 0.6f, y1 - y0}, theme::withOpacity(0xFF15181Du, 0.85f));
        else
            dl.fill({keys.x, y0, keys.w, y1 - y0}, theme::mix(p.text3, 0xFFFFFFFFu, 0.62f));
        if ((n % 12) == 0)
            dl.text(keys.x + keys.w - 9.0f, (y0 + y1) / 2.0f, Align::Right, TextStyleId::Caption, 0xFF15181Du,
                    nameOf(n));
    }
    dl.fill({keys.x + keys.w - 0.5f, keys.y, 1, keys.h}, p.borderStrong);

    // The ruler's background: the rows a pan left half out of the grid's top end under it.
    dl.fill({in.x, in.y, in.w, m.kRulerH + m.kGap}, p.surface1);
    // The ruler: bar.beat labels at the beats (bars only when a beat is narrower than 52 lpx).
    const float beatW = tickW * 480.0f;
    const int beats = m.lengthSteps * 4;
    for (int b = 0; b <= beats; ++b)
    {
        const float x = m.xOfTick(b * 480);
        if (x > g.x + g.w)
            break;
        if (beatW >= 52.0f || b % 4 == 0)
        {
            char label[12];
            const int n = std::snprintf(label, sizeof label, "%d.%d", b / 4 + 1, b % 4 + 1);
            const auto text = std::string_view(label, static_cast<std::size_t>(std::max(0, n)));
            if (x + 34.0f > in.x + in.w) // the pattern's end barline: the label ends at the grid's edge
                dl.text(g.x + g.w - 6.0f, in.y + m.kRulerH * 0.4f, Align::Right, TextStyleId::Caption,
                        b % 4 == 0 ? p.text2 : p.text3, text);
            else
                dl.text(x + 6.0f, in.y + m.kRulerH * 0.4f, Align::Left, TextStyleId::Caption,
                        b % 4 == 0 ? p.text2 : p.text3, text);
        }
        dl.fill({x - 0.5f, in.y + m.kRulerH - (b % 4 == 0 ? 8.0f : 4.0f), 1, b % 4 == 0 ? 8.0f : 4.0f},
                b % 4 == 0 ? p.borderStrong : p.border);
    }

    // The playhead: the pattern position, ruler → lane bottom.
    if (m.playFraction >= 0.0f)
    {
        const float x = g.x + g.w * m.playFraction;
        dl.fill({x - 1.0f, in.y, 2.0f, lane.y + lane.h - in.y}, p.play);
    }
}
} // namespace gui
