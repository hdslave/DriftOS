// AUTO PAN (tristantinus's SP-16 APP): the descriptor; the DSP is LfoGain (LfoGain.h).
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"
#include "fx/effects/LfoGain.h"

#include <string_view>

namespace
{
constexpr std::string_view kAutoPanOptions[] = {"fx.autopan.sync"};
} // namespace

const fx::EffectDescriptor fx::effects::kAutoPanEffect{
    .id = "autopan",
    .name = "AUTO PAN",
    .slots = static_cast<std::uint8_t>(fx::SlotKind::Insert),
    .params = {"fx.autopan.rate", "fx.autopan.depth", "fx.autopan.shape", "", "", ""},
    .options = kAutoPanOptions,
    .visual = "lfoCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::AutoPan>,
    .featureFlag = {}};
