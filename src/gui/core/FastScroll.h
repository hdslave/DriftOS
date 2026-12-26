// SHIFT + turn in a list: each detent goes a screenful of rows on, and stops at the first row of every section it
// comes to, so a long list takes a few detents and no section is jumped over. It ends on the last (first) row, without
// a wrap. Lists without sections go by the screenful alone. Pages that give SHIFT + turn another job keep it: ARRANGER
// moves the row, SCENE MANAGER changes the tab, the SOURCE picker goes from device to device, SELECT FX from line to
// line of its tiles.
#pragma once

namespace gui
{
// The row that `detents` lead to from `from`, among the rows `first` … `last` − 1. `page` = the rows a screenful holds,
// counted in rows the selector can rest on, so a section that fills the screen takes one detent and disabled rows none;
// `focusable(row)` = the selector can rest there; `starts(row)` = a section begins with that (focusable) row.
template <typename Focusable, typename Starts>
constexpr int fastScroll(int from, int detents, int first, int last, int page, const Focusable& focusable,
                         const Starts& starts)
{
    const int dir = detents > 0 ? 1 : -1;
    for (int left = detents * dir; left > 0; --left)
    {
        int to = from;
        int passed = 0;
        for (int row = from + dir; row >= first && row < last && passed < page; row += dir)
            if (focusable(row))
            {
                to = row;
                ++passed;
                if (starts(row))
                    break;
            }
        if (to == from)
            break;
        from = to;
    }
    return from;
}

// `starts` for a list with header rows: `row` is the first focusable one under its header.
template <typename Focusable, typename Header>
constexpr bool firstUnderHeader(int row, const Focusable& focusable, const Header& header)
{
    int above = row - 1;
    while (above >= 0 && ! header(above) && ! focusable(above))
        --above;
    return above >= 0 && header(above);
}
} // namespace gui
