// domain/SliceEdits: the slice points of a grid with moved and added points (v1's encoding), the engine's table,
// AREA clamping, the zero-crossing snap (SLC-006), and the SET SLICE edits as undoable SetValue<SliceSettings> steps.
#include "domain/SliceEdits.h"

#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <limits>
#include <memory>
#include <vector>

namespace sl = domain::slice;

namespace
{
model::SliceSettings& slices(edit::CommandBus& bus, int scene, int track)
{
    return const_cast<model::Project&>(bus.project()).scenes[static_cast<std::size_t>(scene)]
        .tracks[static_cast<std::size_t>(track)]
        .slices;
}

model::SliceSound pitched(int cents) { return {.pitchCents = cents}; }
// The PITCH of every slice that has a sound, which tells them apart.
std::vector<int> pitches(const model::SliceSettings& s)
{
    std::vector<int> out;
    for (const auto& sound : s.sounds)
        out.push_back(sound.pitchCents);
    return out;
}
} // namespace

TEST_CASE("AUTO SLICE remaps step locks and keeps colors on the same boundary", "[slice][auto-slice]")
{
    edit::CommandBus bus;
    auto& slice = slices(bus, 0, 0);
    slice.gridCount = 4;
    slice.gridStart = 100;
    REQUIRE(sl::setSliceColour(bus, 0, 0, 0, 3, 500));
    const edit::StepAt step {base::SceneIndex{0}, base::PatternIndex{0}, base::TrackIndex{0}, 0};
    REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(step, model::LockSlot::Slice,
                                                           edit::SetStepLock::Lock{3.0})));
    const auto& locks = bus.project().scenes[0].patterns[0].locks;
    const std::array<std::int64_t, 3> starts {100, 215, 345};
    CHECK(sl::changedSliceLocks(bus.project(), 0, 0, starts, 500) == 1);
    REQUIRE(sl::applyGrid(bus, 0, 0, starts, 500));
    CHECK(sl::slicePoints(slice, 500).start(2) == 345);
    CHECK(sl::colourOverride(slice, 0) == 3);
    REQUIRE(locks.size() == 1);
    CHECK(locks[0].value == 2.0);
    REQUIRE(bus.undo());
    CHECK(locks[0].value == 3.0);
    CHECK(sl::slicePoints(slice, 500).start(3) == 400);
}

TEST_CASE("domain: slice points of a grid with moved and added points", "[domain][slice]")
{
    model::SliceSettings s;
    s.gridCount = 4;
    auto p = sl::slicePoints(s, 1000);
    REQUIRE(p.count == 4);
    CHECK(p.start(1) == 250);
    CHECK(p.end(3) == 1000);
    s.grids = {1, 300, sl::kAddedTag, 600, sl::kAddedTag, 2000 /* past the end: dropped */};
    p = sl::slicePoints(s, 1000);
    REQUIRE(p.count == 5);
    CHECK(p.start(1) == 300);
    CHECK(p.point[1].moved);
    CHECK(p.start(3) == 600);
    CHECK(p.point[3].grid == -1);
    CHECK(sl::slicePoints(s, 0).count == 0);
    CHECK(sl::editedPoints(s) == 3);

    const auto t = sl::buildTable(s, 1000);
    CHECK(t.slices == 5);
    CHECK(t.points[5] == 1000);
    CHECK(t.region(3) == model::slice::SliceRegion {600, 750});

    CHECK(sl::validCount(0) == 16);
    CHECK(sl::validCount(20) == 16);
    CHECK(sl::validCount(50) == 64);
    CHECK(sl::validCount(1) == 1); // WHOLE SAMPLE
    CHECK(sl::areaCount(16) == 1);
    CHECK(sl::areaCount(33) == 3);
    CHECK(sl::clampArea(5, 33) == 2);
}

TEST_CASE("domain: SET SLICE edits are undoable and keep slices non-empty", "[domain][slice]")
{
    edit::CommandBus bus;
    constexpr std::int64_t kFrames = 16000;
    const auto before = slices(bus, 1, 3);

    CHECK(sl::addPoint(bus, 1, 3, 500, kFrames));
    CHECK_FALSE(sl::addPoint(bus, 1, 3, 500, kFrames)); // already a point
    auto pts = sl::slicePoints(slices(bus, 1, 3), kFrames);
    REQUIRE(pts.count == 17);
    CHECK(pts.start(1) == 500);
    CHECK(sl::canDelete(slices(bus, 1, 3), 1, kFrames));
    CHECK(sl::canDelete(slices(bus, 1, 3), 2, kFrames)); // a grid point too
    CHECK_FALSE(sl::canDelete(slices(bus, 1, 3), 0, kFrames));

    // Moving grid point 2 (at 1000) past its neighbour clamps it just before slice 3's start.
    CHECK(sl::movePoint(bus, 1, 3, 2, 99999, kFrames));
    pts = sl::slicePoints(slices(bus, 1, 3), kFrames);
    CHECK(pts.start(2) == 1999);
    // Back onto its grid frame: no longer stored as moved.
    CHECK(sl::movePoint(bus, 1, 3, 2, 1000, kFrames));
    CHECK(sl::editedPoints(slices(bus, 1, 3)) == 1);

    CHECK(sl::deletePoint(bus, 1, 3, 1, kFrames));
    CHECK(sl::editedPoints(slices(bus, 1, 3)) == 0);
    CHECK_FALSE(sl::setArea(bus, 1, 3, 9, kFrames)); // clamps to the one area it has: no change
    CHECK(slices(bus, 1, 3).windowOffset == 0); // 16 slices: one area
    CHECK(sl::setCount(bus, 1, 3, 64, kFrames));
    CHECK(slices(bus, 1, 3).gridCount == 64);
    CHECK(sl::setArea(bus, 1, 3, 3, kFrames));
    CHECK(slices(bus, 1, 3).windowOffset == 3);
    CHECK_FALSE(sl::setCount(bus, 1, 3, 64, kFrames)); // no change

    while (bus.undo())
    {
    }
    CHECK(slices(bus, 1, 3) == before);
}

TEST_CASE("domain: rebuilding the slice grid starts from the current first cut", "[domain][slice]")
{
    edit::CommandBus bus;
    constexpr std::int64_t frames = 1600;
    CHECK(sl::movePoint(bus, 0, 0, 0, 80, frames));
    CHECK(sl::setCount(bus, 0, 0, 4, frames));
    auto points = sl::slicePoints(slices(bus, 0, 0), frames);
    REQUIRE(points.count == 4);
    CHECK(points.start(0) == 80);
    CHECK(points.start(1) == 460);
    CHECK(points.start(3) == 1220);
    CHECK(sl::movePoint(bus, 0, 0, 0, 100, frames));
    CHECK(sl::slicePoints(slices(bus, 0, 0), frames).start(1) == 460);
    CHECK(bus.undo());
    CHECK(bus.undo());
    CHECK(sl::slicePoints(slices(bus, 0, 0), frames).start(1) == 100);
}

TEST_CASE("domain: an imported slice area positions the pads one slice at a time", "[domain][slice]")
{
    edit::CommandBus bus;
    auto& s = slices(bus, 0, 0);
    s.gridCount = 17;
    s.grids = {sl::kAddedTag, 500};
    s.padOffset = 2;
    constexpr std::int64_t frames = 17000;

    const auto t = sl::buildTable(s, frames);
    CHECK(t.sliceForPad(0) == 2);
    CHECK(t.sliceForPad(15) == 17);
    CHECK(t.region(t.sliceForPad(0)) == model::slice::SliceRegion {1000, 2000});
    CHECK(sl::setArea(bus, 0, 0, 1, frames));
    CHECK(sl::buildTable(slices(bus, 0, 0), frames).sliceForPad(0) == 1);
    CHECK(bus.undo());
    CHECK(sl::buildTable(slices(bus, 0, 0), frames).sliceForPad(0) == 2);
    CHECK(sl::deletePoint(bus, 0, 0, 1, frames));
    CHECK(slices(bus, 0, 0).padOffset == 1);
}

TEST_CASE("domain: the zero crossing nearest to a frame within the window", "[domain][slice]")
{
    constexpr std::int64_t kFrames = 2000;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buf(dsp::allocateSampleBuffer(kFrames, 1, 48000.0));
    REQUIRE(buf);
    float* x = dsp::writableChannel(buf.get(), 0);
    for (std::int64_t i = 0; i < kFrames; ++i)
        x[i] = i < 1010 ? 0.5f : -0.5f; // one crossing, at frame 1010
    CHECK(sl::windowFrames(*buf) == 240);
    CHECK(sl::nearestZeroCrossing(*buf, 1000, 240) == 1010);
    CHECK(sl::nearestZeroCrossing(*buf, 1000, 5) == 1000); // none in the window
}

TEST_CASE("domain: slice 1's start moves; the table plays slice 1 from it and GRID SLICE keeps it", "[domain][slice][slice1]")
{
    edit::CommandBus bus;
    constexpr std::int64_t frames = 16000;
    CHECK(sl::movePoint(bus, 0, 0, 0, 700, frames)); // SET SLICE START (or POSITION) on slice 1
    auto points = sl::slicePoints(slices(bus, 0, 0), frames);
    REQUIRE(points.count == 16);
    CHECK(points.start(0) == 700);
    CHECK(points.start(1) == 1000); // the other slices stay
    CHECK_FALSE(sl::canDelete(slices(bus, 0, 0), 0, frames)); // slice 1 is never deleted
    // The engine's table: pad 1 in SLICE mode and a step's slice-1 lock play [700, 1000).
    auto table = sl::buildTable(slices(bus, 0, 0), frames);
    CHECK(table.region(0) == model::slice::SliceRegion {700, 1000});
    CHECK(sl::movePoint(bus, 0, 0, 0, 5000, frames)); // never past slice 2's start
    CHECK(sl::slicePoints(slices(bus, 0, 0), frames).start(0) == 999);

    // GRID SLICE keeps the moved start and slices only what follows it.
    CHECK(sl::movePoint(bus, 0, 0, 0, 800, frames));
    CHECK(sl::setCount(bus, 0, 0, 4, frames));
    points = sl::slicePoints(slices(bus, 0, 0), frames);
    REQUIRE(points.count == 4);
    CHECK(points.start(0) == 800);
    CHECK(points.start(1) == 800 + (frames - 800) / 4);
    CHECK(points.end(3) == frames);
    CHECK(sl::buildTable(slices(bus, 0, 0), frames).region(0) == model::slice::SliceRegion {800, 4600});
    // ADD SLICE and DELETE SLICE on later slices keep it.
    CHECK(sl::addPoint(bus, 0, 0, 2000, frames));
    CHECK(sl::slicePoints(slices(bus, 0, 0), frames).start(0) == 800);
    CHECK(sl::deletePoint(bus, 0, 0, 1, frames));
    CHECK(sl::slicePoints(slices(bus, 0, 0), frames).start(0) == 800);
    // START back to 0, then GRID SLICE: whole-file equal slices again.
    CHECK(sl::movePoint(bus, 0, 0, 0, 0, frames));
    CHECK(sl::setCount(bus, 0, 0, 16, frames));
    CHECK(slices(bus, 0, 0).gridStart == 0);
    CHECK(slices(bus, 0, 0).grids.empty());
    CHECK(sl::slicePoints(slices(bus, 0, 0), frames).start(1) == 1000);
}

TEST_CASE("domain: a stock boundary table that starts after frame 0 is slice 1's start", "[domain][slice][slice1]")
{
    // What the stock importer stores for boundaries 1000 / 5000 / 9000 / end 12000 (nGrids 3): every grid point moved.
    edit::CommandBus bus;
    auto& s = slices(bus, 0, 0);
    s.gridCount = 3;
    s.grids = {0, 1000, 1, 5000, 2, 9000};
    constexpr std::int64_t frames = 12000;
    const auto points = sl::slicePoints(s, frames);
    REQUIRE(points.count == 3);
    CHECK(points.start(0) == 1000);
    CHECK(sl::buildTable(s, frames).region(0) == model::slice::SliceRegion {1000, 5000});
    CHECK(sl::setCount(bus, 0, 0, 2, frames)); // GRID SLICE from the imported start
    CHECK(sl::slicePoints(slices(bus, 0, 0), frames).start(0) == 1000);
    CHECK(sl::slicePoints(slices(bus, 0, 0), frames).start(1) == 6500);
}

TEST_CASE("domain: slice colours follow cuts through add, delete, undo and reset", "[slice][colour]")
{
    edit::CommandBus bus;
    auto& s = slices(bus, 0, 0);
    constexpr int frames = 4000;
    s.gridCount = 4;
    s.gridStart = 100;
    s.padOffset = 0;
    CHECK(sl::sliceColour(s, 2) == 2);
    CHECK_FALSE(sl::setSliceColour(bus, 0, 0, 4, 5, frames));
    REQUIRE(sl::setSliceColour(bus, 0, 0, 1, 7, frames));
    REQUIRE(sl::addPoint(bus, 0, 0, 400, frames));
    CHECK(sl::colourOverride(s, 1) == -1);
    CHECK(sl::colourOverride(s, 2) == 7);
    REQUIRE(sl::deletePoint(bus, 0, 0, 1, frames));
    CHECK(sl::colourOverride(s, 1) == 7);
    REQUIRE(bus.undo());
    CHECK(sl::colourOverride(s, 2) == 7);
    REQUIRE(sl::setSliceColour(bus, 0, 0, 2, -1, frames));
    CHECK(s.colours.empty());
    CHECK(s.padOffset == 0);
    CHECK(s.gridStart == 100);

    bus.setGuard([](const edit::Command&) { return true; });
    CHECK_FALSE(sl::setSliceColour(bus, 0, 0, 2, 7, frames));
    CHECK(s.colours.empty());
}

TEST_CASE("domain: cuts and merges keep the pattern's slice steps on the audio they played", "[domain][slice][chop]")
{
    edit::CommandBus bus;
    constexpr std::int64_t frames = 1600;
    auto& s = slices(bus, 0, 0);
    s.gridCount = 4; // 0, 400, 800, 1200
    const auto lockAt = [&](int step, double slice) {
        const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, step};
        REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Slice, edit::SetStepLock::Lock {slice})));
    };
    lockAt(0, 0);
    lockAt(1, 1);
    lockAt(2, 3);
    const auto sliceOf = [&](int step) {
        for (const auto& lock : bus.project().scenes[0].patterns[0].locks)
            if (lock.step == step && lock.slot == model::LockSlot::Slice)
                return lock.value;
        return -1.0;
    };
    const auto before = s;
    REQUIRE(sl::addPoint(bus, 0, 0, 500, frames)); // inside slice 2: 3 and 4 become 4 and 5
    CHECK(sliceOf(0) == 0);
    CHECK(sliceOf(1) == 1);
    CHECK(sliceOf(2) == 4);
    REQUIRE(bus.undo()); // one step for the cut and the locks
    CHECK(s == before);
    CHECK(sliceOf(2) == 3);

    REQUIRE(sl::setSliceColour(bus, 0, 0, 3, 7, frames));
    REQUIRE(sl::deletePoint(bus, 0, 0, 1, frames)); // a grid point: slice 2 joins slice 1
    const auto pts = sl::slicePoints(s, frames);
    REQUIRE(pts.count == 3);
    CHECK(pts.start(0) == 0);
    CHECK(pts.start(1) == 800);
    CHECK(pts.start(2) == 1200);
    CHECK(sl::colourOverride(s, 2) == 7); // the colour stays on its cut
    CHECK(sliceOf(1) == 0); // it played slice 2, now part of slice 1
    CHECK(sliceOf(2) == 2);
    REQUIRE(bus.undo());
    CHECK(sl::slicePoints(s, frames).count == 4);
    CHECK(sliceOf(1) == 1);
    CHECK_FALSE(sl::deletePoint(bus, 0, 0, 0, frames));
}

TEST_CASE("domain: GRID SLICE keeps the slice steps on the audio they played", "[domain][slice][grid-slice]")
{
    edit::CommandBus bus;
    constexpr std::int64_t frames = 1600;
    auto& s = slices(bus, 0, 0); // 16 slices of 100 frames
    const auto lockAt = [&](int pattern, int step, double slice) {
        const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {pattern}, base::TrackIndex {0}, step};
        REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Slice,
                                                               edit::SetStepLock::Lock {slice, model::LockChange::Hold})));
    };
    lockAt(0, 0, 4);  // slice 5
    lockAt(0, 1, 11); // slice 12
    lockAt(3, 2, 15); // another pattern of the scene
    const auto sliceOf = [&](int pattern, int step) {
        const auto* lock = bus.project().scenes[0].patterns[static_cast<std::size_t>(pattern)].lock(step, 0, model::LockSlot::Slice);
        return lock != nullptr ? lock->value : -1.0;
    };
    const auto before = s;

    REQUIRE(sl::setCount(bus, 0, 0, 8, frames)); // slice 12's start lies in the sixth of eight
    CHECK(sl::slicePoints(s, frames).count == 8);
    CHECK(sliceOf(0, 0) == 2);
    CHECK(sliceOf(0, 1) == 5);
    CHECK(sliceOf(3, 2) == 7);
    CHECK(bus.project().scenes[0].patterns[0].lock(1, 0, model::LockSlot::Slice)->change == model::LockChange::Hold);
    REQUIRE(bus.undo()); // one step for the grid and the steps
    CHECK(s == before);
    CHECK(sliceOf(0, 1) == 11);
    CHECK(sliceOf(3, 2) == 15);

    REQUIRE(sl::setCount(bus, 0, 0, 32, frames)); // each slice in two: the step plays the first half
    CHECK(sliceOf(0, 0) == 8);
    CHECK(sliceOf(0, 1) == 22);
    CHECK(sl::slicePoints(s, frames).start(22) == 1100);
    REQUIRE(bus.undo());

    // The same count puts a moved cut back: the steps stay on the slices whose audio they played.
    REQUIRE(sl::movePoint(bus, 0, 0, 11, 1090, frames));
    REQUIRE(sl::setCount(bus, 0, 0, 16, frames));
    CHECK(sliceOf(0, 1) == 10); // 1090 now lies in slice 11
    CHECK(sliceOf(0, 0) == 4);
}

TEST_CASE("domain: GRID SLICE replaces cuts, colours and sounds, and the same grid keeps them", "[domain][slice][grid-slice]")
{
    edit::CommandBus bus;
    constexpr std::int64_t frames = 1600;
    auto& s = slices(bus, 0, 0);
    REQUIRE(sl::setSliceColour(bus, 0, 0, 2, 7, frames));
    REQUIRE(sl::setSlicePitch(bus, 0, 0, 3, 500, frames));
    CHECK_FALSE(sl::setCount(bus, 0, 0, 16, frames)); // nothing was moved
    CHECK(sl::colourOverride(s, 2) == 7);
    CHECK(sl::sliceSound(s, 3).pitchCents == 500);

    const auto before = s;
    REQUIRE(sl::setCount(bus, 0, 0, 8, frames));
    CHECK(s.colours.empty());
    CHECK(s.sounds.empty());
    REQUIRE(bus.undo());
    CHECK(s == before);

    REQUIRE(sl::movePoint(bus, 0, 0, 5, 520, frames));
    REQUIRE(sl::setCount(bus, 0, 0, 16, frames)); // the same count puts the cut back: a new grid too
    CHECK(s == model::SliceSettings {});
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());

    // WHOLE SAMPLE is all of it, whatever slice 1 had left out.
    REQUIRE(sl::movePoint(bus, 0, 0, 0, 80, frames));
    REQUIRE(sl::setCount(bus, 0, 0, 8, frames));
    REQUIRE(sl::slicePoints(s, frames).start(0) == 80);
    REQUIRE(sl::setCount(bus, 0, 0, 1, frames));
    const auto whole = sl::slicePoints(s, frames);
    REQUIRE(whole.count == 1);
    CHECK(whole.start(0) == 0);
    CHECK(whole.end(0) == frames);
    CHECK(s.sounds.empty());
    CHECK_FALSE(sl::setCount(bus, 0, 0, 1, frames));
}

TEST_CASE("domain: a slice's own sound is set, reset and copied to all, one undo step each", "[domain][slice][slice-sound]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&now] { return now; });
    constexpr std::int64_t frames = 1600;
    auto& s = slices(bus, 0, 0);
    s.gridCount = 4;
    const auto untouched = s;

    REQUIRE(sl::setSliceReverse(bus, 0, 0, 1, true, frames));
    CHECK(bus.undoLabel() == "SLICE REVERSE");
    CHECK_FALSE(sl::setSliceReverse(bus, 0, 0, 1, true, frames));
    CHECK(s.sounds.size() == 2);
    REQUIRE(sl::setSliceReverse(bus, 0, 0, 1, false, frames)); // its own undo step, however soon
    CHECK(s == untouched);                                      // neutral again: nothing is stored
    REQUIRE(bus.undo());
    CHECK(sl::sliceSound(s, 1).reverse);
    REQUIRE(bus.undo());
    CHECK(s == untouched);

    // A knob's turns are one step for one value of one slice; another value, another slice or a pause starts a new one.
    const auto steps = [&] { return bus.history().undoDepth(); };
    for (const int cents : {100, 200, 300})
        REQUIRE(sl::setSlicePitch(bus, 0, 0, 2, cents, frames));
    CHECK(steps() == 1);
    for (const int tenths : {-10, -20})
        REQUIRE(sl::setSliceLevel(bus, 0, 0, 2, tenths, frames));
    CHECK(steps() == 2);
    REQUIRE(sl::setSliceLevel(bus, 0, 0, 3, -30, frames));
    CHECK(steps() == 3);
    now += 5000;
    REQUIRE(sl::setSliceLevel(bus, 0, 0, 3, -40, frames));
    CHECK(steps() == 4);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(sl::sliceSound(s, 2) == pitched(300));
    REQUIRE(bus.undo());
    CHECK(s == untouched);

    // Out of range is clamped, no such slice is refused.
    REQUIRE(sl::setSlicePitch(bus, 0, 0, 0, 99999, frames));
    REQUIRE(sl::setSliceLevel(bus, 0, 0, 0, 99999, frames));
    CHECK(sl::sliceSound(s, 0) == model::SliceSound {.pitchCents = 2400, .levelTenths = 120});
    REQUIRE(sl::setSlicePitch(bus, 0, 0, 0, -99999, frames));
    REQUIRE(sl::setSliceLevel(bus, 0, 0, 0, -99999, frames));
    CHECK(sl::sliceSound(s, 0) == model::SliceSound {.pitchCents = -2400, .levelTenths = -600});
    for (const int slice : {-1, 4})
    {
        CHECK_FALSE(sl::setSliceReverse(bus, 0, 0, slice, true, frames));
        CHECK_FALSE(sl::setSlicePitch(bus, 0, 0, slice, 100, frames));
        CHECK_FALSE(sl::setSliceLevel(bus, 0, 0, slice, 10, frames));
        CHECK_FALSE(sl::resetSliceSound(bus, 0, 0, slice, frames));
        CHECK_FALSE(sl::soundToAllSlices(bus, 0, 0, slice, frames));
    }

    REQUIRE(sl::resetSliceSound(bus, 0, 0, 0, frames));
    CHECK(s == untouched);
    CHECK_FALSE(sl::resetSliceSound(bus, 0, 0, 0, frames));

    // What a newer version stored with a slice stays when one of its values is set.
    s.sounds = {{.reverse = true, .unknown = {.fields = {{9, {std::byte {1}}}}}}};
    REQUIRE(sl::setSliceReverse(bus, 0, 0, 0, false, frames));
    REQUIRE(s.sounds.size() == 1);
    CHECK(s.sounds[0].unknown.fields.size() == 1);
    s.sounds.clear();

    now += 5000;
    REQUIRE(sl::setSlicePitch(bus, 0, 0, 1, 700, frames));
    REQUIRE(sl::setSliceReverse(bus, 0, 0, 1, true, frames));
    const auto one = s;
    REQUIRE(sl::soundToAllSlices(bus, 0, 0, 1, frames));
    REQUIRE(s.sounds.size() == 4);
    for (int i = 0; i < 4; ++i)
        CHECK(sl::sliceSound(s, i) == model::SliceSound {.reverse = true, .pitchCents = 700});
    CHECK_FALSE(sl::soundToAllSlices(bus, 0, 0, 1, frames));
    REQUIRE(bus.undo());
    CHECK(s == one);
    REQUIRE(sl::soundToAllSlices(bus, 0, 0, 3, frames)); // slice 4 has none, so nor has any other
    CHECK(s == untouched);
}

TEST_CASE("domain: a slice's sound stays with its slice as the cuts change", "[domain][slice][slice-sound]")
{
    edit::CommandBus bus;
    constexpr std::int64_t frames = 1600;
    auto& s = slices(bus, 0, 0);
    s.gridCount = 4; // 0, 400, 800, 1200
    s.sounds = {pitched(1), pitched(2), pitched(3)};
    const auto before = s;

    SECTION("a moved cut changes none")
    {
        REQUIRE(sl::movePoint(bus, 0, 0, 1, 500, frames));
        CHECK(pitches(s) == std::vector {1, 2, 3});
    }
    SECTION("both halves of a cut slice keep it")
    {
        REQUIRE(sl::addPoint(bus, 0, 0, 500, frames));
        CHECK(pitches(s) == std::vector {1, 2, 2, 3});
        REQUIRE(bus.undo());
        REQUIRE(sl::addPoint(bus, 0, 0, 900, frames)); // the last one that has a sound
        CHECK(pitches(s) == std::vector {1, 2, 3, 3});
        REQUIRE(bus.undo());
        REQUIRE(sl::addPoint(bus, 0, 0, 1300, frames)); // slice 4 has none
        CHECK(pitches(s) == std::vector {1, 2, 3});
    }
    SECTION("the part before slice 1 has none")
    {
        REQUIRE(sl::movePoint(bus, 0, 0, 0, 100, frames));
        REQUIRE(sl::addPoint(bus, 0, 0, 50, frames));
        CHECK(pitches(s) == std::vector {0, 1, 2, 3});
        REQUIRE(bus.undo());
    }
    SECTION("joined slices keep the earlier one's")
    {
        REQUIRE(sl::deletePoint(bus, 0, 0, 1, frames)); // a cut of the grid
        CHECK(pitches(s) == std::vector {1, 3});
        REQUIRE(bus.undo());
        REQUIRE(sl::deletePoint(bus, 0, 0, 3, frames)); // slice 4 had none: slice 3 keeps its own
        CHECK(pitches(s) == std::vector {1, 2, 3});
        REQUIRE(bus.undo());
        REQUIRE(sl::addPoint(bus, 0, 0, 500, frames)); // an added cut
        REQUIRE(sl::setSlicePitch(bus, 0, 0, 2, 9, frames));
        REQUIRE(sl::deletePoint(bus, 0, 0, 2, frames));
        CHECK(pitches(s) == std::vector {1, 2, 3});
        REQUIRE(bus.undo());
        REQUIRE(bus.undo());
    }
    SECTION("AUTO SLICE keeps it with its cut, found again within its reach")
    {
        REQUIRE(sl::applyGrid(bus, 0, 0, std::vector<std::int64_t> {0, 300, 805, 1200}, frames, 10));
        CHECK(pitches(s) == std::vector {1, 0, 3}); // the cut at 400 is gone
    }
    SECTION("AUTO SLICE's one cut for two of the old keeps the sound there is")
    {
        REQUIRE(sl::addPoint(bus, 0, 0, 405, frames));
        REQUIRE(sl::resetSliceSound(bus, 0, 0, 2, frames));
        REQUIRE(sl::applyGrid(bus, 0, 0, std::vector<std::int64_t> {0, 402, 800, 1200}, frames, 10));
        CHECK(pitches(s) == std::vector {1, 2, 3});
        REQUIRE(bus.undo());
        REQUIRE(bus.undo());
    }
    SECTION("AUTO SLICE's cut inside a slice starts without one")
    {
        REQUIRE(sl::applyGrid(bus, 0, 0, std::vector<std::int64_t> {0, 200, 400}, frames));
        CHECK(pitches(s) == std::vector {1, 0, 2});
    }
    SECTION("cuts on their zero crossings keep it by number")
    {
        std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buf(dsp::allocateSampleBuffer(frames, 1, 44100.0));
        REQUIRE(buf);
        float* x = dsp::writableChannel(buf.get(), 0);
        for (std::int64_t i = 0; i < frames; ++i)
            x[i] = (i / 90) % 2 == 0 ? 0.5f : -0.5f; // a crossing every 90 frames
        REQUIRE(sl::snapToZero(bus, 0, 0, *buf));
        REQUIRE(sl::slicePoints(s, frames).start(1) == 360);
        CHECK(pitches(s) == std::vector {1, 2, 3});
    }
    REQUIRE(bus.undo());
    CHECK(s == before);
}

TEST_CASE("domain: the engine's table carries each slice's sound, in range", "[domain][slice][slice-sound]")
{
    model::SliceSettings s;
    s.gridCount = 4;
    const auto plain = sl::buildTable(s, 1600);
    CHECK(plain.reversed == 0);
    for (int i = 0; i < base::kSlices; ++i)
    {
        CHECK(plain.cents[static_cast<std::size_t>(i)] == 0);
        CHECK(plain.gain[static_cast<std::size_t>(i)] == 1.0f); // exactly
    }
    // What a file holds: too much, too far, and more slices than there are.
    s.sounds.resize(base::kSlices + 9, {.reverse = true, .pitchCents = 5});
    s.sounds[0] = {.reverse = true, .pitchCents = std::numeric_limits<int>::max(), .levelTenths = std::numeric_limits<int>::min()};
    s.sounds[1] = {.levelTenths = -60};
    s.sounds[2] = {.pitchCents = std::numeric_limits<int>::min(), .levelTenths = std::numeric_limits<int>::max()};
    const auto t = sl::buildTable(s, 1600);
    CHECK(t.points == plain.points);
    CHECK(t.reversed == 0b1001);
    CHECK(t.cents[0] == 2400);
    CHECK(t.cents[2] == -2400);
    CHECK(t.cents[3] == 5);
    CHECK(t.cents[4] == 0); // no such slice
    CHECK(t.gain[0] == Catch::Approx(0.001));
    CHECK(t.gain[1] == Catch::Approx(0.501187));
    CHECK(t.gain[2] == Catch::Approx(3.981072));
    CHECK(t.gain[3] == 1.0f);
    CHECK_FALSE(t == plain);
    s.sounds = {{}, {.levelTenths = 1}};
    CHECK_FALSE(sl::buildTable(s, 1600) == plain);
    s.sounds = {{}, {.levelTenths = 0}};
    CHECK(sl::buildTable(s, 1600) == plain);
}

TEST_CASE("domain: every cut snaps to its own zero crossing in one undo step", "[domain][slice][chop]")
{
    constexpr std::int64_t kFrames = 4000;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buf(dsp::allocateSampleBuffer(kFrames, 1, 48000.0));
    REQUIRE(buf);
    float* x = dsp::writableChannel(buf.get(), 0);
    for (std::int64_t i = 0; i < kFrames; ++i)
        x[i] = i / 130 % 2 == 0 ? 0.5f : -0.5f; // crossings at every multiple of 130
    edit::CommandBus bus;
    auto& s = slices(bus, 0, 0);
    s.gridCount = 4; // 0, 1000, 2000, 3000
    REQUIRE(sl::addPoint(bus, 0, 0, 1040, kFrames)); // its crossing, 1040, is also the nearest one to 1000
    REQUIRE(sl::movePoint(bus, 0, 0, 4, 3100, kFrames)); // snaps forward, to 3120
    REQUIRE(sl::setSliceColour(bus, 0, 0, 4, 9, kFrames));
    const edit::StepAt step {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, 3};
    REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(step, model::LockSlot::Slice, edit::SetStepLock::Lock {4.0})));
    REQUIRE(sl::snapToZero(bus, 0, 0, *buf));
    CHECK(bus.project().scenes[0].patterns[0].locks[0].value == 4.0); // the same slice, its cut a little later
    CHECK(sl::colourOverride(s, 4) == 9);
    const auto pts = sl::slicePoints(s, kFrames);
    REQUIRE(pts.count == 5);
    CHECK(pts.start(0) == 0);
    CHECK(pts.start(1) == 1000); // 1040 is taken: two cuts never meet
    CHECK(pts.start(2) == 1040);
    CHECK(pts.start(3) == 1950);
    CHECK(pts.start(4) == 3120);
    CHECK(sl::snapToZero(bus, 0, 0, *buf) == false);
    REQUIRE(bus.undo());
    CHECK(sl::slicePoints(s, kFrames).start(3) == 2000);
}

TEST_CASE("domain: AUTO SLICE finds a cut again on the zero crossing beside it", "[domain][slice][auto-slice]")
{
    edit::CommandBus bus;
    constexpr std::int64_t frames = 4000;
    auto& s = slices(bus, 0, 0);
    s.gridCount = 4; // 0, 1000, 2000, 3000
    REQUIRE(sl::setSliceColour(bus, 0, 0, 2, 5, frames));
    const edit::StepAt step {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, 0};
    REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(step, model::LockSlot::Slice, edit::SetStepLock::Lock {2.0})));
    const auto lock = [&] { return bus.project().scenes[0].patterns[0].locks[0].value; };
    const std::array<std::int64_t, 4> snapped {0, 990, 2030, 3000};
    REQUIRE(sl::applyGrid(bus, 0, 0, snapped, frames, 441));
    CHECK(lock() == 2.0);
    CHECK(sl::colourOverride(s, 2) == 5);
    REQUIRE(bus.undo());
    REQUIRE(sl::applyGrid(bus, 0, 0, snapped, frames)); // without the reach: the slice its start falls in
    CHECK(lock() == 1.0);
    CHECK(sl::colourOverride(s, 2) == -1);
}
