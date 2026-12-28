// Device chain and effect editor view for the selected track and scene. Slot addresses own their
// parameter keys and presets. Each chain's order gives their positions in the serial signal path.
#pragma once

#include "base/DynamicEq.h"
#include "base/FxSlot.h"

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <span>

namespace gui
{
class PresetSource;
}

namespace gui::screens
{
using FxSlot = base::FxSlot;

// View "fx.presets": the preset sources of the slots of the selected track in the current scene (gui/core/
// Presets.h; app/FxPresetSource: a built-in effect's presets, or the plug-in's in a PLUGIN slot), by FxSlot. The
// effect screens hand the shown slot's to the shell (PresetOwner): its PRESET card in the context bar. Null: none.
struct FxPresetsView
{
    std::array<PresetSource*, base::kFxSlotCount> slots{};
};

// Knob-strip tab and SELECT FX title note of a slot (screens/effects.md "Knob strip").
constexpr std::string_view fxTab(FxSlot s) noexcept
{
    return base::effectSlotTab(s);
}
constexpr std::string_view fxShiftTab(FxSlot s) noexcept
{
    constexpr std::string_view tabs[] = {"FX1 · SHIFT", "FX2 · SHIFT", "SEND FX · SHIFT", "MASTER FX · SHIFT",
                                          "FX3 · SHIFT", "FX4 · SHIFT", "FX5 · SHIFT", "FX6 · SHIFT"};
    return static_cast<std::size_t>(s) < std::size(tabs) ? tabs[static_cast<std::size_t>(s)] : "DEVICE · SHIFT";
}
// v1's NONE id; an empty id means the same (FX-091: a fresh slot is Off).
constexpr bool fxIsNone(std::string_view id) noexcept
{
    return id.empty() || id == "none";
}

// FX mode of the scene (FX-008: SEND disables MASTER, MASTER disables SEND; BOTH is the default).
enum class FxMode : std::uint8_t
{
    Both,
    Send,
    Master
};
constexpr bool fxIsInsert(FxSlot s) noexcept
{
    return base::insertFxUnit(s) >= 0;
}
constexpr bool fxActive(FxSlot s, FxMode m) noexcept // the slot runs in FX mode m
{
    return fxIsInsert(s) || m == FxMode::Both ||
           base::isFxSend(s) == (m == FxMode::Send);
}
constexpr std::string_view fxModeName(FxMode m) noexcept
{
    constexpr std::string_view n[] = {"BOTH", "SEND", "MASTER"};
    return n[static_cast<int>(m)];
}

// One option of the effect's option row (enum / bool parameter), as the effect's UI spec shows it (UID-215/827).
struct FxOptionView
{
    enum class Control : std::uint8_t
    {
        None, // no option here
        Toggle,
        Segmented,
        Selector
    };
    std::string_view key{}; // the parameter
    Control control = Control::None;
    int cell = -1; // 0–5, the option cell it sits in
    bool momentary = false; // a Bool option whose button also holds: tap toggles its stored value, hold sets it live
};

struct FxSlotView
{
    std::string_view effect{}; // descriptor id; empty / "none" = NONE
    std::string_view name{};   // display name ("DELAY"); empty = the id
    std::string_view icon{};   // icon id (EffectIcon); empty = the effect id's own, else EXT
    bool bypass = false;
    bool stock = false; // same group as SELECT FX, including the bus version of DELAY
    // The strip's six knob keys (the synced forms while the effect's SYNC is on); empty = an empty column.
    std::array<std::string_view, base::kKnobs> columns {}, shiftColumns {};
    int eqBand = 0;
    std::span<const std::string_view> allKnobs {}; // paged effects in internal parameter order
    std::uint8_t shiftFine = 0; // StripSpec::shiftFine: SHIFT columns that repeat their column, turned finely
    std::array<FxOptionView, base::kKnobs> options {}; // descriptor option order (≤ 6)
    int bracketOption = -1;         // UID-828: the option bracketed to knobs (LO-FI PRE | POST), -1 = none
    std::uint8_t bracketKnobs = 0;  // bit n = knob n + 1
    std::string_view pluginMixKey{}; // host wet/dry control, also available while an external editor owns the encoders
    bool mixHint = false;           // UID-837: knob 6 (MIX) defaults to 0 and is 0 now
    bool sync = false;              // the effect's SYNC is on (the visual reads rates / times on the beat grid)
    std::string_view status {};     // live status for a control-only insert
    std::string_view visual {};     // the visual kind (lfoCurve, eqCurve, meters …; effects/visuals/), "none" = none
};

struct FxSlotsView
{
    std::array<FxSlotView, base::kFxSlotCount> slots {}; // by FxSlot
    // Each chain's slots in the order its devices run: the selected track's, SEND's and MASTER's.
    std::array<FxSlot, base::kInsertFxSlots.size()> trackOrder = base::kInsertFxSlots;
    std::size_t trackRoom = base::kInsertFxSlots.size(); // how many of them the track takes: a DECK's chain is shorter
    std::array<FxSlot, base::kSendFxSlots.size()> sendOrder = base::kSendFxSlots;
    std::array<FxSlot, base::kMasterFxSlots.size()> masterOrder = base::kMasterFxSlots;
    FxMode mode = FxMode::Both;         // the current scene's FX mode (the bus page)
    std::uint32_t changes = 0;          // bumps on every change (strips rebind)
};

inline std::span<const FxSlot> deviceChain(const FxSlotsView* view, base::FxScope scope) noexcept
{
    switch (scope)
    {
    case base::FxScope::Send: return view ? view->sendOrder : base::kSendFxSlots;
    case base::FxScope::Master: return view ? view->masterOrder : base::kMasterFxSlots;
    case base::FxScope::Track: break;
    }
    const std::span<const FxSlot> track = view ? view->trackOrder : base::kInsertFxSlots;
    return view ? track.first(view->trackRoom) : track;
}

// View "fx.master": the first master slot's hardware controls, independent of the editor's current page.
struct MasterFxView
{
    bool assigned = false;
    bool active = false;
    std::string_view mixKey;
};

// View "fx.live": the live telemetry of the slot the panel metered with command `fx.meter` (UID-834; the engine
// measures one slot at a time). Null or !valid = none (no engine, or another slot is metered): the visual draws idle.
struct FxLiveView
{
    bool valid = false;
    std::array<float, 2> in{}, out{}; // IN / OUT peaks since the frame before, linear, left and right
    std::array<float, base::kEffectTelemetry> telemetry{}; // standard meter pair or four EQ changes and levels
    std::array<float, base::deq::kBins> spectrum{};
    std::uint32_t triggerMask = 0;    // bit t = track t + 1's SOURCE lamp is lit
};

inline const FxSlotView& fxSlotOf(const FxSlotsView* v, FxSlot s) noexcept
{
    static constexpr FxSlotView kNone{};
    return v == nullptr ? kNone : v->slots[static_cast<std::size_t>(s)];
}
} // namespace gui::screens
