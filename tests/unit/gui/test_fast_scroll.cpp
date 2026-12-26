// gui/core/FastScroll.h: SHIFT + turn in a list goes from section to section, or a screenful on, and never wraps.
#include "gui/core/FastScroll.h"

#include <catch_amalgamated.hpp>

#include <string_view>

namespace
{
// A list as text: '#' a header, 'x' a disabled row, '.' a row the selector can rest on.
struct List
{
    std::string_view rows;
    int page;
    int turn(int from, int detents) const
    {
        const auto takesFocus = [this](int r) { return rows[static_cast<std::size_t>(r)] == '.'; };
        const auto header = [this](int r) { return rows[static_cast<std::size_t>(r)] == '#'; };
        return gui::scrollSections(from, detents, static_cast<int>(rows.size()), page, takesFocus, header);
    }
};
} // namespace

TEST_CASE("fast scroll: a plain list goes by the screenful and ends on its last and first row", "[gui][fast-scroll]")
{
    const List list {"....................", 8}; // 20 rows
    CHECK(list.turn(0, 1) == 8);
    CHECK(list.turn(0, 2) == 16);
    CHECK(list.turn(0, 3) == 19);
    CHECK(list.turn(0, 100) == 19);
    CHECK(list.turn(19, 1) == 19);
    CHECK(list.turn(19, -1) == 11);
    CHECK(list.turn(3, -1) == 0);
    CHECK(list.turn(0, -1) == 0);
    CHECK(list.turn(5, 0) == 5);
}

TEST_CASE("fast scroll: a section takes one detent, however long it is", "[gui][fast-scroll]")
{
    //              0         1         2
    //              012345678901234567890123456789
    const List list {"#...#..............#..........", 8}; // sections at 1, 5 and 20
    CHECK(list.turn(1, 1) == 5);
    CHECK(list.turn(3, 1) == 5);
    CHECK(list.turn(5, 1) == 20);
    CHECK(list.turn(1, 2) == 20);
    CHECK(list.turn(20, 1) == 28); // no section left: by the screenful, to the end
    CHECK(list.turn(20, 2) == 29);
    CHECK(list.turn(29, 1) == 29);
    CHECK(list.turn(29, -1) == 20); // its first row, before the section above
    CHECK(list.turn(29, -2) == 5);
    CHECK(list.turn(18, -1) == 5);
    CHECK(list.turn(29, -3) == 1);
    CHECK(list.turn(3, -1) == 1);
    CHECK(list.turn(1, -1) == 1);
    CHECK(list.turn(-1, 1) == 1); // no focus yet

    // Rows above the first header are a section too.
    CHECK(List {"............#..", 8}.turn(0, 1) == 13);
    CHECK(List {"............#..", 8}.turn(13, -1) == 0);
    // One header is no reason to jump: a screenful, both ways.
    CHECK(List {"#....................", 8}.turn(1, 1) == 9);
    CHECK(List {"#....................", 8}.turn(20, -1) == 12);
    // A section without a row to rest on is none.
    CHECK(List {"#.#xx##..", 8}.turn(1, 1) == 7);
    CHECK(List {"#.#xx##..", 8}.turn(7, -1) == 1);
}

TEST_CASE("fast scroll: a page can name rows to stop at on the way", "[gui][fast-scroll]")
{
    const auto turn = [](int from, int detents)
    { return gui::fastScroll(from, detents, 0, 20, 8, [](int) { return true; }, [](int r) { return r == 10; }); };
    CHECK(turn(0, 1) == 8);
    CHECK(turn(0, 2) == 10);
    CHECK(turn(0, 3) == 18);
    CHECK(turn(19, -1) == 11);
    CHECK(turn(19, -2) == 10);
    CHECK(turn(10, -1) == 2);
}

TEST_CASE("fast scroll: rows that cannot take the focus are passed", "[gui][fast-scroll]")
{
    // The section's first row is disabled: the stop is the first one below it that is not.
    CHECK(List {"..#x..", 8}.turn(0, 1) == 4);
    CHECK(List {"..#x..", 8}.turn(5, -1) == 4);
    // They do not count towards the screenful.
    CHECK(List {"....x...", 4}.turn(0, 1) == 5);
    // A whole screenful of disabled rows does not hold the selector.
    CHECK(List {".xxxxxx.", 3}.turn(0, 1) == 7);
    CHECK(List {".xxxxxx.", 3}.turn(7, -1) == 0);
    // Nothing else to rest on, or nothing at all.
    CHECK(List {"#.xx", 8}.turn(1, 1) == 1);
    CHECK(List {"", 8}.turn(-1, 1) == -1);
    CHECK(List {"..", 8}.turn(-1, 1) == 1);
}
