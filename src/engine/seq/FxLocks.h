// The sequencer's FX p-locks (SEQ-025/026, FX-078…080; ported from v1 engine/sequencer/SequencerStage applyFxLocks):
// after the router applied the block's events and before the FX bank's beginBlock, every sequencer step of a track
// (On, Half or a PARAM step's LockOnly — not the Offs the sequencer pairs with its notes, and not ratchet repeats,
// which do not re-apply locks) gives that track's FX1 / FX2 / FX3 slots all six parameters: the step's lock (LockSlot
// Fx1P1…Fx1P6 / Fx2P1…Fx2P6, 0–1 knob fractions) or the stored value, so unlocked FX parameters snap back (FX-079).
// The model does not record the effect type a lock was made for yet (FX-080): a lock applies to the type in the slot.
// A lock whose change is Hold (LATCH in the UI; Glide plays as Hold) sets its hold bit: the bank keeps it through the
// following unlocked steps (FxSlotBank::applyStepLocks). A Ring lock (RING) sets its ring bit: the effect's tail rings
// on with the locked values when it ends.
//
// Bank: engine::fxbank::FxSlotBank (slot(s).pending(), applyStepLocks); a template so the sequencer does not depend on
// the bank's header and tests can pass a recorder.
#pragma once

#include "engine/fx/FxSlotState.h"
#include "engine/notes/NoteRouter.h"
#include "model/Enums.h"

#include <cstdint>

namespace engine::seq
{
inline bool appliesFxLocks(const notes::NoteEvent& e) noexcept
{
    return e.source == notes::NoteSource::Sequencer &&
           (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half || e.kind == notes::NoteKind::LockOnly);
}

// The slots of every insert knob, in the two words of a LockSet.
struct FxLockWords
{
    std::uint64_t lo = 0, hi = 0;
};
inline constexpr FxLockWords kFxLockWords = [] {
    FxLockWords words;
    for (int u = 0; u < fxbank::kInsertUnits; ++u)
        for (int k = 0; k < base::kKnobs; ++k)
        {
            const int slot = static_cast<int>(model::fxLockSlot(u, k));
            (slot < notes::LockSet::kWordSlots ? words.lo : words.hi) |= std::uint64_t {1}
                                                                         << (slot % notes::LockSet::kWordSlots);
        }
    return words;
}();
// The FxStepLocks of one step for a bank whose insert slots hold `type0` / `type1` (pending types).
inline fxbank::FxStepLocks fxStepLocks(const notes::LockSet* locks,
                                       const std::array<std::int8_t, fxbank::kInsertUnits>& types) noexcept
{
    fxbank::FxStepLocks l;
    l.type = types;
    if (locks == nullptr || locks->values == nullptr ||
        ((locks->mask & kFxLockWords.lo) | (locks->maskHi & kFxLockWords.hi)) == 0)
        return l;
    for (int u = 0; u < fxbank::kInsertUnits; ++u)
        for (int k = 0; k < base::kKnobs; ++k)
        {
            const int slot = static_cast<int>(model::fxLockSlot(u, k));
            if (! locks->get(slot, l.value[u][k]))
                continue;
            l.mask[u] = static_cast<std::uint8_t>(l.mask[u] | (1u << k));
            const std::uint8_t change = locks->change != nullptr ? locks->change[slot] : 0;
            if (change == static_cast<std::uint8_t>(model::LockChange::Ring))
                l.ring[u] = static_cast<std::uint8_t>(l.ring[u] | (1u << k));
            else if (change != 0) // 1 Hold, 2 Glide (held)
                l.hold[u] = static_cast<std::uint8_t>(l.hold[u] | (1u << k));
        }
    return l;
}

inline fxbank::FxStepLocks fxStepLocks(const notes::LockSet* locks, int type0, int type1, int type2 = -1) noexcept
{
    auto types = fxbank::FxStepLocks{}.type;
    types[0] = static_cast<std::int8_t>(type0);
    types[1] = static_cast<std::int8_t>(type1);
    types[2] = static_cast<std::int8_t>(type2);
    return fxStepLocks(locks, types);
}

// Returns the number of steps applied. `releaseAt` ≥ 0: every LATCH lock ends at that frame of the block (another
// pattern or scene plays from there): the bank's releaseLatches runs before the first step at or after it (the block's
// events are in frame order), so the old pattern's last steps before it latch first and end with the rest.
template <class Bank> int applyFxLocks(const notes::NoteRouter& router, Bank& bank, int releaseAt = -1) noexcept
{
    int n = 0;
    for (const auto& e : router.blockEvents())
    {
        if (! appliesFxLocks(e))
            continue;
        if (releaseAt >= 0 && e.frame >= releaseAt)
        {
            bank.releaseLatches();
            releaseAt = -1;
        }
        ++n;
        const int t = e.track & (kTracks - 1);
        if (! bank.takesStepLocks(t))
            continue;
        std::array<std::int8_t, fxbank::kInsertUnits> types;
        for (int i = 0; i < fxbank::kInsertUnits; ++i)
            types[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(bank.pendingType(fxbank::insertSlot(t, i)));
        bank.applyStepLocks(t, fxStepLocks(e.locks, types));
    }
    if (releaseAt >= 0)
        bank.releaseLatches();
    return n;
}
} // namespace engine::seq
