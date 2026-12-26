// What SELECT FX lists (v1 ui/screens/effects/FxCatalogue.h listFor + FxSlots): the effects each slot kind may run, in
// SELECT FX order (UID-831: the reference ids in the reference order, then the extensions), and the effect each slot
// of the selected track holds in the current scene. The effect registry lives below the GUI (fx/), so the viewmodel
// keeps this view ("fx.select") current; null: a list with NONE only.
//
// SELECT FX opens on three groups: STOCK (NONE, then the choices with a `stock` place, in that order, the same in every
// slot), NEW (NONE, then every other effect by the name shown, the EQs first) and PLUGIN (the choice marked `picker`);
// a group with nothing to list is hidden. A choice is the command "fx.select": a = slot (FxSlot), b = the scope
// (UiState::trackScope of the selected track), c = the index into the slot kind's list (not into the group's grid).
// PLUGIN opens SELECT EFFECT PLUGIN instead ("fx.pluginSelect": view FxPluginSelectView, its choice the command
// "fx.pluginSelect", same a and b, c = the index into `plugins`, −1 = NONE: the slot goes Off).
#pragma once

#include "base/FxSlot.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui::popups
{
using FxSlot = base::FxSlot;

struct FxChoice
{
    std::string_view label; // the grid label (PanelHints::gridLabel, else the effect's name)
    std::string_view icon;  // the EffectIcon id ("chorus", "ext" …)
    bool picker = false;    // PLUGIN: it opens SELECT EFFECT PLUGIN instead of choosing
    int stock = -1;         // its place in STOCK (fx::stockStyleRank, the same in every slot); −1: not a stock effect
};

struct FxSelectView
{
    std::span<const FxChoice> insert, send, master; // per slot kind; NONE first
    std::array<int, base::kFxSlotCount> current {};                  // per FxSlot: the index of its effect, −1 = none listed
};

// What SELECT EFFECT PLUGIN lists (freesp16 PR #16's effect picker): the effect-capable CLAP and LV2 plug-ins the scan found,
// A→Z, and the plug-in each slot of the selected track hosts in the current scene. Null: no plug-in host.
struct FxPluginChoice
{
    std::string_view id, name, vendor, format{};
    std::string_view version{}; // as the plug-in reports it; "" = it reports none
    std::string_view description{}; // what it is, in a few words (gui::pluginDescription); "" = it does not say
};
struct FxPluginSelectView
{
    std::span<const FxPluginChoice> plugins;
    std::array<int, base::kFxSlotCount> current = [] {
        std::array<int, base::kFxSlotCount> result;
        result.fill(-1);
        return result;
    }(); // index of a slot's plug-in, −1 = none listed
    bool scanning = false;                      // the scan is still running: the list may grow
    bool scanned = false;                       // a scan has finished: `plugins` are its effects (else none yet)
    std::string_view folder;                    // where to put .clap files
};

// The knob-strip tab and SELECT FX title note of a slot (screens/effects.md "Knob strip").
constexpr std::string_view slotTab(FxSlot s) noexcept
{
    return base::effectSlotTab(s);
}
constexpr bool isInsert(FxSlot s) noexcept
{
    return base::insertFxUnit(s) >= 0;
}
} // namespace gui::popups
