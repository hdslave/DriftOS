// SHIFT + turn in a list. scrollSections: where a list has sections (preset groups, the sections of a settings page),
// each detent goes to the start of the next one, however long they are. fastScroll: by the screenful, with a stop at
// chosen rows; lists without sections go this way. Neither wraps. BROWSE goes from folder to folder. Pages that give
// SHIFT + turn another job keep it, for example ARRANGER and the effect rack (move the row or device), SCENE MANAGER
// (change the tab), the SOURCE picker (device to device), GENERATE (group to group), and SELECT FX and UTILITY's tiles
// (line to line).
#pragma once

namespace gui
{
// The row that `detents` lead to from `from`, among the rows `first` … `last` − 1. `page` = the rows a screenful holds,
// counted in rows the selector can rest on, so disabled rows take no detent; `focusable(row)` = the selector can rest
// there; `starts(row)` = that (focusable) row is a stop.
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

// The same for a list of `count` rows with header rows between them: each detent goes on to the next section's first
// row, back to the focus's own section's first row and then to the one before it. Rows above the first header are a
// section too. Past the last section's first row, and in a list of one section, it goes by the screenful.
template <typename Focusable, typename Header>
constexpr int scrollSections(int from, int detents, int count, int page, const Focusable& focusable,
                             const Header& header)
{
    const int dir = detents > 0 ? 1 : -1;
    for (int left = detents * dir; left > 0; --left)
    {
        int sections = 0, before = -1, after = -1; // the nearest section starts around `from`
        bool begins = true;
        for (int row = 0; row < count; ++row)
            if (header(row))
                begins = true;
            else if (focusable(row))
            {
                if (begins)
                {
                    ++sections;
                    if (row < from)
                        before = row;
                    else if (row > from && after < 0)
                        after = row;
                }
                begins = false;
            }
        int to = sections < 2 ? -1 : dir > 0 ? after : before;
        if (to < 0)
            to = fastScroll(from, dir, 0, count, page, focusable, [](int) { return false; });
        if (to == from)
            break;
        from = to;
    }
    return from;
}
} // namespace gui
