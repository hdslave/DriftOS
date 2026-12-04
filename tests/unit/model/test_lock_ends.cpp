// Lock end modes (model/LockEnds.h): the modes each lock slot offers and their LockChange.
#include "model/LockEnds.h"

#include <catch_amalgamated.hpp>

namespace le = model::lockend;
using model::LockChange;
using model::LockSlot;

TEST_CASE("lock ends: STEP / LATCH / RING are Revert / Hold / Ring; Glide reads as LATCH", "[model][lockend]")
{
    CHECK(le::change(le::kStep) == LockChange::Revert);
    CHECK(le::change(le::kLatch) == LockChange::Hold);
    CHECK(le::change(le::kRing) == LockChange::Ring);
    for (const int m : {le::kStep, le::kLatch, le::kRing})
        CHECK(le::of(le::change(m)) == m);
    CHECK(le::of(LockChange::Glide) == le::kLatch);
}

TEST_CASE("lock ends: the mixer locks take STEP and LATCH, the insert knobs also RING, the others none",
          "[model][lockend]")
{
    constexpr unsigned stepLatch = 1u << le::kStep | 1u << le::kLatch;
    for (const auto s : {LockSlot::Volume, LockSlot::Pan, LockSlot::SendAmount, LockSlot::Mute})
        CHECK(le::modes(s) == stepLatch);
    for (const auto s : {LockSlot::Fx1P1, LockSlot::Fx2P6, LockSlot::Fx3P3})
        CHECK(le::modes(s) == (stepLatch | 1u << le::kRing));
    for (const auto s : {LockSlot::Pitch, LockSlot::Start, LockSlot::Slice, LockSlot::Probability, LockSlot::LfoSpeed})
        CHECK(le::modes(s) == 0u);
}
