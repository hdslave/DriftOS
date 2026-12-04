// Lock end modes (a feature of tristantinus's SP-16 APP, reimplemented on this model's LockChange): how a step lock
// ends. The UI names them STEP / LATCH / RING and cycles them on a held step's locked column; a lock keeps its mode
// while its value is edited and loses it when the lock is removed.
//   STEP   this step only: the value returns at the track's next step without a lock of the slot (LockChange Revert)
//   LATCH  until the next lock of the slot, a transport start or stop, or another pattern or scene (Hold)
//   RING   the live input returns as for STEP while the effect's tail keeps the locked values (Ring; stored and shown,
//          played as STEP until the engine has a tail unit, so the UI does not offer it yet)
// Modes exist for the locks the mixer and the inserts play for the whole track (VOLUME, PAN, SEND AMOUNT, MUTE and
// the insert knobs); every other lock acts at its own note and stays STEP. Header only.
#pragma once

#include "model/Enums.h"

namespace model::lockend
{
inline constexpr int kStep = 0, kLatch = 1, kRing = 2; // gui::ParamSource::kLockStep …
inline constexpr bool kRingPlays = false; // the engine has no tail unit yet: RING is not offered

constexpr int of(LockChange c) noexcept
{
    return c == LockChange::Ring ? kRing : (c == LockChange::Revert ? kStep : kLatch); // Glide plays as Hold
}

constexpr LockChange change(int mode) noexcept
{
    return mode == kLatch ? LockChange::Hold : (mode == kRing ? LockChange::Ring : LockChange::Revert);
}

// Bit m = mode m can be chosen for a lock of `slot`; 0 = the slot has no modes.
constexpr unsigned modes(LockSlot slot) noexcept
{
    constexpr unsigned stepLatch = 1u << kStep | 1u << kLatch;
    switch (slot)
    {
        case LockSlot::Volume:
        case LockSlot::Pan:
        case LockSlot::SendAmount:
        case LockSlot::Mute: return stepLatch;
        default: break;
    }
    if (fxLockUnit(slot) >= 0)
        return stepLatch | (kRingPlays ? 1u << kRing : 0u);
    return 0;
}
} // namespace model::lockend
