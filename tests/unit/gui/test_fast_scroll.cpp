// gui/core/FastScroll.h: SHIFT + turn in a list goes a screenful on, stops at every section and never wraps.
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
        return gui::fastScroll(from, detents, 0, static_cast<int>(rows.size()), page, takesFocus,
                               [&](int r) { return gui::firstUnderHeader(r, takesFocus, header); });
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

TEST_CASE("fast scroll: every section is a stop, both ways", "[gui][fast-scroll]")
{
    //              0         1
    //              0123456789012345678901
    const List list {"#...#..#..............", 8};
    CHECK(list.turn(1, 1) == 5);
    CHECK(list.turn(1, 2) == 8);
    CHECK(list.turn(1, 3) == 16); // inside the long section: by the screenful
    CHECK(list.turn(1, 4) == 21);
    CHECK(list.turn(21, -1) == 13);
    CHECK(list.turn(21, -2) == 8); // its first row, before the section above
    CHECK(list.turn(21, -3) == 5);
    CHECK(list.turn(3, -1) == 1);
    CHECK(list.turn(1, -1) == 1);
    // A section that fills the screen takes one detent, not a second one for its last row.
    const List full {"#........#..", 8};
    CHECK(full.turn(1, 1) == 10);
    CHECK(full.turn(10, -1) == 1);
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
