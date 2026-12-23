// The slice view (model/SliceTable.h, engine/voice/SliceMap.h): pad → slice through the AREA window, region lookup,
// GRID SNAP to the nearest slice point, the default 16-slice grid of a sample without a table built for it, and a
// slice's own sound.
#include "engine/voice/SliceMap.h"

#include <catch_amalgamated.hpp>

namespace
{
model::slice::SliceTable table(int slices, std::int64_t frames, int window = 0)
{
    model::slice::SliceTable t;
    t.slices = slices;
    t.firstPadSlice = window * base::kPads;
    t.frames = frames;
    for (int s = 0; slices > 0 && s <= slices; ++s)
        t.points[static_cast<std::size_t>(s)] = static_cast<std::int64_t>(s) * frames / slices;
    return t;
}
} // namespace

TEST_CASE("slice table: pads map through the AREA window, regions end at the next point", "[voice][slice]")
{
    const auto t = table(40, 4000, 2);
    CHECK(t.sliceForPad(0) == 32);
    CHECK(t.sliceForPad(7) == 39);
    CHECK(t.sliceForPad(8) == -1); // 40 slices: the window's last pads are empty
    CHECK(t.sliceForPad(-1) == -1);
    CHECK(t.region(3) == model::slice::SliceRegion {300, 400});
    CHECK(t.region(39) == model::slice::SliceRegion {3900, 4000});
    CHECK(t.region(40) == model::slice::SliceRegion {});
    CHECK(t.snap(349) == 300);
    CHECK(t.snap(350) == 300); // a tie goes to the earlier point
    CHECK(t.snap(351) == 400);
    CHECK(t.snap(-5) == 0);
    CHECK(table(0, 0).snap(1234) == 1234); // no slices: the frame itself
}

TEST_CASE("slice map: the installed table for its buffer, else the default 16-slice grid", "[voice][slice]")
{
    const auto t = table(8, 800);
    engine::voice::SliceRegion r;
    REQUIRE(engine::voice::sliceRegion(&t, 800, 5, r));
    CHECK(r == engine::voice::SliceRegion {500, 600});
    CHECK_FALSE(engine::voice::sliceRegion(&t, 800, 8, r)); // no such slice: silent
    // A table built for another length (the sample changed, the table is not rebuilt yet): the default grid.
    REQUIRE(engine::voice::sliceRegion(&t, 1600, 5, r));
    CHECK(r == engine::voice::SliceRegion {500, 600});
    REQUIRE(engine::voice::sliceRegion(nullptr, 1600, 15, r));
    CHECK(r == engine::voice::SliceRegion {1500, 1600});
    CHECK_FALSE(engine::voice::sliceRegion(nullptr, 1600, 16, r));
    CHECK_FALSE(engine::voice::sliceRegion(nullptr, 0, 0, r));
    CHECK_FALSE(engine::voice::sliceRegion(nullptr, 1600, -1, r));
    CHECK_FALSE(engine::voice::sliceRegion(nullptr, 8, 0, r)); // 8 frames: slice 0 would be empty
}

TEST_CASE("slice map: a slice's own sound, neutral without a table for this buffer", "[voice][slice][slice-sound]")
{
    auto t = table(64, 6400);
    t.reversed = std::uint64_t {1} << 63 | 1u << 5;
    t.cents[63] = -2400;
    t.cents[5] = 50;
    t.gain[63] = 0.25f;
    const auto is = [&](int slice, bool reverse, float cents, float gain, const engine::voice::SliceMap* map = nullptr,
                        std::int64_t frames = 6400)
    {
        const auto s = engine::voice::sliceSound(map != nullptr ? map : &t, frames, slice);
        return s.reverse == reverse && s.cents == cents && s.gain == gain;
    };
    CHECK(is(63, true, -2400.0f, 0.25f));
    CHECK(is(5, true, 50.0f, 1.0f));
    CHECK(is(6, false, 0.0f, 1.0f));
    CHECK(is(5, false, 0.0f, 1.0f, &t, 12800)); // the default grid plays: its slice 5 is another part of the sample
    CHECK(is(-1, false, 0.0f, 1.0f));
    CHECK(is(64, false, 0.0f, 1.0f));
    t.slices = 5;
    CHECK(is(5, false, 0.0f, 1.0f)); // past the last slice
    const auto none = engine::voice::sliceSound(nullptr, 6400, 5);
    CHECK((! none.reverse && none.cents == 0.0f && none.gain == 1.0f));
}
