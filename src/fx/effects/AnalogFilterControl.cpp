// Audio passes through the insert. The engine reads its knob values at the start of each block.
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"
#include "fx/effects/None.h"

const fx::EffectDescriptor fx::effects::kAnalogFilterControlEffect {
    .id = "afsControl",
    .name = "ANALOG FILTER CTRL",
    .slots = static_cast<std::uint8_t>(fx::SlotKind::Insert),
    .params = {"fx.afsControl.hpCutoff", "fx.afsControl.drive", "fx.afsControl.active"},
    .options = {},
    .visual = "none",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::None>};
