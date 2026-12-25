// The effects' knob and option keys as a parameter layer (app/UiRouter.h addValues): "<slot>.<effect>.<key>" with
// slot fx1, fx2, send, master (v1 fx::registerEffect's ids), the knobs' SYNC forms "<…>.div" (UID-830: the same
// knob on the sync grid), the options by their knob-set key. Columns are made from the knob sets (fx/Knobs.h:
// grids, SHIFT law FX-064, formatters FX-068); values come from the model's slot while it holds that effect (else the
// slot kind's default), edits go through domain/FxEdits; insert knobs lock through Fx1P1 … Fx2P6 on the current
// pattern. Scope = UiState::trackScope (scene << 4 | track). Message thread only.
#pragma once

#include "engine/fx/FxSlotState.h"
#include "gui/core/ScreenHost.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace fx
{
struct EffectDescriptor;
struct EffectParamDef;
struct EffectOptionDef;
} // namespace fx

namespace model
{
struct StepLock;
}

namespace app::track
{
struct Shared;

class FxKeys final : public gui::ParamSource
{
public:
    explicit FxKeys(Shared& shared);

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    void setParams(std::uint16_t scope, std::span<const ParamEdit> edits, std::uint64_t gesture = 0) override;
    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override;
    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override; // keeps the end mode
    void setLocks(std::uint16_t scope, std::span<const LockEdit> edits, std::uint64_t gesture = 0) override;
    int clearLocks(std::string_view key, std::uint16_t scope, base::StepMask steps, bool apply = true) override;
    // Lock end modes (model/LockEnds.h): an insert knob's lock is STEP or LATCH.
    int lockEndOf(std::string_view key, std::uint16_t scope, int step) const override;
    unsigned lockEnds(std::string_view key) const override;
    void setLockEnd(std::string_view key, std::uint16_t scope, int step, int mode) override;
    void setLockEnds(std::string_view key, std::uint16_t scope, base::StepMask steps, int mode) override;
    // An insert knob of the track the engine reports (its selected one) in the current scene: the value its effect
    // hears now (UiFeed::fxInserts). Read from the engine's feed at most every kLivePollMs, and only when asked (a knob
    // or column on screen asks); liveSerial() counts the changes seen, liveSerialOf() those of a key's insert unit.
    bool liveOf(std::string_view key, std::uint16_t scope, float& value) const override;
    std::uint32_t liveSerial() const override;
    std::uint32_t liveSerialOf(std::string_view key) const override; // an insert knob's only: MIXER does not redraw
    void frame(double nowMs) noexcept { frameMs_ = nowMs; } // once per GUI frame (the router's frame hook)
    static constexpr double kLivePollMs = 33.0;             // ≈ 30 updates a second
    std::string_view motionKey(std::string_view key, std::uint16_t scope) const override; // the insert knob's fxN.pK

    // Shared by the effect editor and controls that point at an insert knob by index.
    static std::string_view knobLabel(const fx::EffectParamDef&, bool sync) noexcept;
    // The key slot `slot` (FxSlot order) binds for a descriptor knob "fx.<effect>.<key>" (its .div form while SYNC
    // is on); "" when there is none. Views into this layer's table (stable).
    std::string_view knobKey(int slot, const fx::EffectDescriptor&, std::string_view param, bool sync) const;
    std::string_view optionKey(int slot, std::string_view option) const;
    // Whether option `option` of `slot`'s key table is a momentary control (EffectOptionDef::momentary).
    bool optionMomentary(int slot, std::string_view option) const;
    float defaultOf(std::string_view key) const;
    // The knob key of internal index k (FX-060) of `effect` in slot `slot` (its .div form while SYNC); "" = none.
    std::string_view keyOfKnob(int slot, std::string_view effect, int k, bool sync) const;
    // The knob's internal index (FX-060) and the effect of a key; −1 / "" when not a knob key.
    int knobOf(std::string_view key) const;
    std::string_view effectOf(std::string_view key) const;
    int slotOf(std::string_view key) const;

    struct Entry
    {
        gui::ColumnSpec spec;
        int slot = 0;
        std::uint8_t bit = 0;
        std::string_view effect;
        const fx::EffectParamDef* def = nullptr;   // a knob
        const fx::EffectOptionDef* opt = nullptr;  // an option
        bool div = false;
        float defaultValue = 0;
    };

private:
    const Entry* find(std::string_view key) const;
    const model::StepLock* lockAt(const Entry&, std::uint16_t scope, int step) const; // 1-based step; null: none
    void pollLive() const;
    Shared& shared_;
    std::map<std::string, Entry, std::less<>> entries_;
    double frameMs_ = 0.0;
    mutable double polledMs_ = -1.0; // −1 = never
    mutable engine::fxbank::FxInsertLive live_ {};
    mutable int liveScene_ = -1;
    mutable std::uint32_t liveSerial_ = 0;
    mutable std::array<std::uint32_t, engine::fxbank::kInsertUnits> unitSerial_ {}; // each insert unit's changes
};
} // namespace app::track
