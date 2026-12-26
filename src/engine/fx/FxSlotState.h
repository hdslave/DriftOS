// Plain data of the FX slot bank: the scene snapshot the bridge prepares for a scene switch, the step locks the
// sequencer's lock applier passes, and the meter feed the effect panels read. Trivially copyable, fixed size, no
// engine state: prepared off the audio thread and installed (copy) at a block start.
//
// Slot index: each track's six inserts, then the Send and Master devices (see busSlot).
// Type index: the position in the slot kind's list (fx/EffectRegistryOrder.h engineTypes), −1 = Off.
// Knob k: the effect's internal index (FX-060, fx::EffectParamDef::k), not the page position.
#pragma once

#include "base/FxSlot.h"

#include <array>
#include <cstdint>
#include <type_traits>

namespace engine::fxbank
{
constexpr int kInsertUnits = base::kInsertsPerTrack;
constexpr int kInsertSlots = kInsertUnits * base::kTracks;
constexpr int kSendSlot = kInsertSlots;
constexpr int kMasterSlot = kInsertSlots + 1;
constexpr int kExtraBusFirst = kInsertSlots + 2;
constexpr int kFxSlots = kExtraBusFirst + base::kFxSlotCount - static_cast<int>(base::FxSlot::Send2);
constexpr int kSlotOptions = 8;

constexpr int busSlot(base::FxSlot slot) noexcept
{
    if (slot == base::FxSlot::Send)
        return kSendSlot;
    if (slot == base::FxSlot::Master)
        return kMasterSlot;
    return kExtraBusFirst + static_cast<int>(slot) - static_cast<int>(base::FxSlot::Send2);
}

constexpr base::FxSlot busAddress(int slot) noexcept
{
    if (slot == kSendSlot)
        return base::FxSlot::Send;
    if (slot == kMasterSlot)
        return base::FxSlot::Master;
    return static_cast<base::FxSlot>(slot - kExtraBusFirst + static_cast<int>(base::FxSlot::Send2));
}

constexpr int trackOf(int slot) noexcept // the track of an insert slot, −1 for a SEND or MASTER one
{
    return slot < kInsertSlots ? slot / kInsertUnits : -1;
}

constexpr int insertSlot(int track, int unit) noexcept
{
    return kInsertUnits * track + unit;
}

struct FxSlotSettings
{
    std::int8_t type = -1;                // −1 = Off
    std::uint8_t bypass = 0;              // FX-044/045 inserts, FX-046 Send/Master
    std::uint8_t optionMask = 0;          // which of options[] are set
    float params[base::kEffectKnobs]{};         // stored step fractions, internal index k (FX-060)
    std::int16_t options[kSlotOptions]{}; // EffectBase::setOption(i, options[i]) for each set bit i
};

// One scene's FX (FX-004/045, OQ-12): applied at the switch block (FxSlotBank::applyScene).
struct FxSlotState
{
    std::uint8_t scene = 0;
    std::uint8_t fxMode = 0;     // fx::FxMode
    std::uint32_t quirkMask = 0; // FxShell kQuirkProfile* (project-wide; repeated here so one install is complete)
    std::array<FxSlotSettings, kFxSlots> slot{};
    std::array<base::InsertOrder, base::kTracks> insertOrder = [] {
        std::array<base::InsertOrder, base::kTracks> order;
        order.fill(base::kDefaultInsertOrder);
        return order;
    }();
    base::SendOrder sendOrder = base::kDefaultSendOrder;
    base::MasterOrder masterOrder = base::kDefaultMasterOrder;
};

// The FX p-locks of one step of one track (FX-078…080): bit k of mask = k locked; the
// lock applies only while the slot holds `type` (FX-080). Bit k of hold = the lock of k is LATCH: it stays through the
// following unlocked steps until the next lock of k or a release (FxSlotBank::releaseLatches); bit k of ring = the
// lock of k is RING: when it ends, the effect's tail rings on with the locked values (FxSlotBank); else STEP.
struct FxStepLocks
{
    std::uint8_t mask[kInsertUnits]{};
    float value[kInsertUnits][base::kKnobs]{};
    std::array<std::int8_t, kInsertUnits> type = [] {
        std::array<std::int8_t, kInsertUnits> result;
        result.fill(-1);
        return result;
    }();
    std::uint8_t hold[kInsertUnits]{};
    std::uint8_t ring[kInsertUnits]{};
};

// Effective insert controls for the single physical analog board. A negative cutoff returns control to the panel.
struct AnalogFilterControls
{
    int highpass = -1;
    int drive = 0;
    bool active = false;
    int slot = -1; // winning engine insert slot, or manual control
};

// Effect panel feed (UID-834), published once per period with the engine's other feeds.
struct FxMeterFeed
{
    std::uint64_t blockIndex = 0;
    std::int8_t meteredSlot = -1; // the slot whose IN/OUT peaks are measured (one panel at a time), −1 = none
    float inPeak[2] {}, outPeak[2] {}; // left and right, as UiFeed::peak
    float telemetry[2]{};                        // its effect's telemetry(0), the most, and telemetry(1) (as the peaks)
    // Signed gain changes and detector dB are instantaneous. Keep them
    // separate from the nonnegative peak carry on telemetry[0].
    std::array<float, base::kEffectTelemetry> dynamicEq{};
    std::array<bool, kFxSlots> running {};       // effect running (not Off, not settled-disabled)
    std::uint32_t triggerFlash = 0;              // Ducker SOURCE lamps held for 80 ms, one bit per track
    std::array<std::int8_t, kFxSlots> current{}; // current type index per slot, −1 = Off
};

// The FX inserts of one track as their effects hear them now (the knob, a step lock until the next trigger, plus the
// modulation of LFO / ENV / aftertouch / strip / motion, FX-079/084), published with the feed for the GUI's live knob
// markers and pictures. moved bit k = value k differs from the stored knob (a lock or a modulation moves it).
struct FxInsertLive
{
    std::int8_t track = -1;                                   // −1 = none published
    std::array<std::int8_t, kInsertUnits> type = [] {
        std::array<std::int8_t, kInsertUnits> result;
        result.fill(-1);
        return result;
    }();
    std::array<std::array<float, base::kKnobs>, kInsertUnits> value {};
    std::array<std::uint8_t, kInsertUnits> moved {};
};

static_assert(std::is_trivially_copyable_v<FxSlotState> && std::is_trivially_copyable_v<FxStepLocks> &&
                  std::is_trivially_copyable_v<FxMeterFeed> && std::is_trivially_copyable_v<FxInsertLive>,
              "FX bank data crosses threads by copy");
static_assert(kFxSlots <= 128, "meteredSlot stores a signed byte");
} // namespace engine::fxbank
