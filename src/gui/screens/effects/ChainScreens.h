// The device chain screens (screens/effects.md): one DEVICE CHAIN, the EffectPanel rack, opened from two places.
//   track.rack   from TRACK MENU's DEVICE CHAIN card (and its devices); BACK returns to TRACK MENU.
//   mixer.busFx  from MIXER's FX SETTING › TYPE rows (SEND, MASTER) and the DJS-1000's MASTER FX key; BACK returns to
//                MIXER.
// Each has its own DEVICE PANEL (the expanded plug-in screen) and PLUGIN XY, so their BACK returns to the chain they
// were opened from. All of them edit the device at UiState::rackSlot; the TRACK, SEND and MASTER keys on either chain
// move it between the selected track's inserts, SEND 1–4 and MASTER 1–6.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/effects/FxView.h"

#include <string_view>

namespace gui::screens
{
namespace chain
{
inline constexpr std::string_view kTrack = "track.rack", kTrackEditor = "track.rack.editor",
                                  kTrackXy = "track.rack.xy";
inline constexpr std::string_view kMixer = "mixer.busFx", kMixerEditor = "mixer.busFx.editor",
                                  kMixerXy = "mixer.busFx.xy";
} // namespace chain

constexpr bool isDeviceChain(std::string_view id) noexcept { return id == chain::kTrack || id == chain::kMixer; }
constexpr bool isDeviceEditor(std::string_view id) noexcept
{
    return id == chain::kTrackEditor || id == chain::kMixerEditor;
}
constexpr bool isDeviceXy(std::string_view id) noexcept { return id == chain::kTrackXy || id == chain::kMixerXy; }
// A screen that shows the device at UiState::rackSlot: a chain, its DEVICE PANEL or its PLUGIN XY.
constexpr bool showsRackSlot(std::string_view id) noexcept
{
    return isDeviceChain(id) || isDeviceEditor(id) || isDeviceXy(id);
}
constexpr bool fromMixer(std::string_view id) noexcept
{
    return id == chain::kMixer || id == chain::kMixerEditor || id == chain::kMixerXy;
}
// The DEVICE PANEL and PLUGIN XY under the chain screen `id`.
constexpr std::string_view deviceEditorOf(std::string_view id) noexcept
{
    return fromMixer(id) ? chain::kMixerEditor : chain::kTrackEditor;
}
constexpr std::string_view deviceXyOf(std::string_view id) noexcept
{
    return fromMixer(id) ? chain::kMixerXy : chain::kTrackXy;
}

// MIXER's way in: DEVICE CHAIN on the SEND or MASTER bus, at its first device (its first place when it has none).
inline bool openBusChain(ScreenHost& host, base::FxScope bus)
{
    const auto* view = host.viewAs<FxSlotsView>("fx.slots");
    const auto slots = deviceChain(view, bus);
    auto slot = slots.front();
    for (const auto s : slots)
        if (! fxIsNone(fxSlotOf(view, s).effect))
        {
            slot = s;
            break;
        }
    host.state().rackSlot = slot;
    return host.open(chain::kMixer);
}
} // namespace gui::screens
