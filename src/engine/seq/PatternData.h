// The engine's immutable pattern object (ported from v1 engine/sequencer/PatternData.h): built on the message thread
// straight from model::Pattern (buildPattern; v1's PatternImage layer is gone, the engine reads model PODs), installed
// with an ObjectSwap per scene × pattern, retired after ≥ 2 blocks. Readers: the sequencer (step 6), the ratchets.
//
// Cell timing and ratchets: `offset24` is the step's own offset — its OFF SET lock, else the cell's micro timing when
// non-zero (kOwnOffset set) — otherwise the track's OFF SET applies (SEQ-005). `retrigCount` / `retrigSpeed` are the
// RETRIGGER CNT lock (else the cell's count when non-zero) and the RETRIGGER SPD lock + 1; 0 = the track value.
// Lock values are in the parameter's unit (frames, semitones, 0–127, enum index, steps), as float (SEQ-024).
#pragma once

#include "base/Limits.h"
#include "engine/notes/NoteEvent.h"
#include "model/Enums.h"
#include "model/FollowRule.h"
#include "model/TrackLoop.h"

#include <array>
#include <cstdint>
#include <span>

namespace model
{
struct Pattern;
struct FrozenHit;
}

namespace engine::seq
{
inline constexpr int kLockSlots = model::kLockSlotCount;
static_assert(kLockSlots <= 2 * notes::LockSet::kWordSlots, "a LockSet holds two 64-bit masks");
inline constexpr std::uint16_t kNoLockIndex = 0xFFFF;

struct StepCell // velocity 0 = empty step (SEQ-010)
{
    std::uint8_t velocity = 0;
    notes::NoteKind kind = notes::NoteKind::On; // On (FULL) / Half / LockOnly (PARAM) (SEQ-011)
    std::int8_t offset24 = 0;                   // −24…+24 = ±1 step in 1/24 (SEQ-005), valid with kOwnOffset
    std::uint8_t flags = 0;
    std::uint8_t retrigCount = 0, retrigSpeed = 0; // 0 = the track's (speed stored + 1)
    std::uint16_t lockIndex = kNoLockIndex;        // into PatternData::locks
    static constexpr std::uint8_t kOwnOffset = 1;
    bool ownOffset() const noexcept { return (flags & kOwnOffset) != 0; }
};
static_assert(sizeof(StepCell) == 8, "a step cell is 8 bytes");

struct PrintRegion
{
    int start = 0, length = 0; // frames in the track WAV
    float tempo = 0;
    friend bool operator==(const PrintRegion&, const PrintRegion&) = default;
};
using PrintHits = std::array<std::span<const model::FrozenHit>, base::kTracks>;
using PrintChokes = std::array<std::span<const int>, base::kTracks>;
using PrintRegions = std::array<PrintRegion, base::kTracks>;

struct PatternData
{
    std::uint8_t length = 16;          // lint-ok: model default; 1–64 steps (the UI enforces 4–64, A p.83)
    std::uint16_t frozenTracks = 0;    // printed loops that can join playback partway through a pass
    PrintRegions prints{};
    PrintHits printHits{};
    PrintChokes printChokes{};
    std::uint16_t trackMutes = 0, trackSolos = 0; // per-pattern (SCN-011/012), bit t = track t
    std::array<std::uint64_t, base::kTracks> triggerMask {}; // bit s = step s holds a trigger ("has content")
    std::array<std::array<StepCell, base::kTracks>, base::kStepsPerPattern> cells {}; // [step][track]
    std::span<const notes::LockSet> locks {};
    // POLYMETER (model/TrackLoop.h): bit t = track t steps on its own grid, grids[t]; `reset` = the pattern's RESET.
    std::uint16_t ownGridMask = 0;
    model::PhaseReset reset = model::PhaseReset::Free;
    std::array<model::trackloop::Grid, base::kTracks> grids {};
    // FOLLOW ACTIONS (engine/seq/FollowPlayer.h): the pattern's rule, each track's, and bit t = track t has a trigger.
    model::FollowRule follow {};
    std::array<model::FollowRule, base::kTracks> trackFollow {};
    std::uint16_t tracksWithSteps = 0;

    const notes::LockSet* lockOf(const StepCell& c) const noexcept
    {
        return c.lockIndex < locks.size() ? &locks[c.lockIndex] : nullptr;
    }
};

// Message thread (allocates). Lengths outside 1–64 are clamped; Off cells are empty; locks of an empty step are kept
// (a PARAM step needs a trigger to carry them, so they do nothing until one is set).
const PatternData* buildPattern(const model::Pattern&, std::uint16_t frozenTracks = 0, const PrintRegions& prints = {},
                                const PrintHits& hits = {}, const PrintChokes& chokes = {});
// Frees an object buildPattern made (message thread; the retire queue calls it after the grace period).
void destroyPattern(const void* object) noexcept;
// The masks of a model pattern's per-track flags (bit t = track t).
std::uint16_t trackMask(std::span<const bool, base::kTracks> flags) noexcept;
} // namespace engine::seq
