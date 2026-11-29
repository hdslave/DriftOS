// TREMOLO (tristantinus's SP-16 APP): the descriptor; the DSP is LfoGain (LfoGain.h).
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"
#include "fx/effects/LfoGain.h"

#include <string_view>

namespace
{
constexpr std::string_view kTremoloOptions[] = {"fx.tremolo.sync"};
} // namespace

const fx::EffectDescriptor fx::effects::kTremoloEffect{
    .id = "tremolo",
    .name = "TREMOLO",
    .slots = static_cast<std::uint8_t>(fx::SlotKind::Insert),
    .params = {"fx.tremolo.rate", "fx.tremolo.depth", "fx.tremolo.shape", "fx.tremolo.phase", "", ""},
    .options = kTremoloOptions,
    .visual = "lfoCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::Tremolo>,
    .featureFlag = {}};
