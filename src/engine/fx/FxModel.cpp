// The model's effects → the FX slot bank — see FxModel.h.
#include "engine/fx/FxModel.h"

#include "engine/fx/FxSlotBank.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"
#include "fx/effects/Plugin.h"
#include "model/Project.h"

namespace engine::fxbank
{
namespace
{
using model::EffectType;

constexpr std::uint8_t slotBitOf(::fx::SlotKind k) noexcept
{
    return k == ::fx::SlotKind::Insert ? ::fx::kSlotInsert
                                       : (k == ::fx::SlotKind::Send ? ::fx::kSlotSend : ::fx::kSlotMaster);
}

float clamp01(double v) noexcept
{
    return v >= 0.0 ? (v <= 1.0 ? static_cast<float>(v) : 1.0f) : 0.0f; // NaN → 0
}
} // namespace

int optionIndexOf(const ::fx::EffectDescriptor& d, std::string_view effect, std::string_view key) noexcept
{
    constexpr std::string_view kPrefix = "fx.";
    for (std::size_t i = 0; i < d.options.size(); ++i)
    {
        const std::string_view o = d.options[i];
        if (o.size() == kPrefix.size() + effect.size() + 1 + key.size() && o.substr(0, kPrefix.size()) == kPrefix &&
            o.substr(kPrefix.size(), effect.size()) == effect && o[kPrefix.size() + effect.size()] == '.' &&
            o.substr(kPrefix.size() + effect.size() + 1) == key)
            return static_cast<int>(i);
    }
    return -1;
}

std::string_view effectIdOf(EffectType t) noexcept
{
    switch (t)
    {
        case EffectType::Chorus: return "chorus";
        case EffectType::Flanger: return "flanger";
        case EffectType::Phaser: return "phaser";
        case EffectType::ParametricEq2: return "eq2";
        case EffectType::MultiModeFilter: return "filter";
        case EffectType::InsertDelay: return "delay";
        case EffectType::SendDelay: return "delayBus";
        case EffectType::Reverb: return "reverb";
        case EffectType::LoFi: return "lofi";
        case EffectType::Distortion: return "distortion";
        case EffectType::Compressor: return "compressor";
        case EffectType::Ducker: return "ducker";
        case EffectType::VintagePitch: return "vpitch";
        case EffectType::Plugin:
            return "plugin";
        case EffectType::RingMod: return "ringmod";
        case EffectType::Tremolo: return "tremolo";
        case EffectType::AutoPan: return "autopan";
        case EffectType::AutoWah: return "autowah";
        case EffectType::Limiter: return "limiter";
        case EffectType::ChannelEq: return "channeleq";
        case EffectType::Transient: return "transient";
        case EffectType::TapeEcho: return "tapeecho";
        case EffectType::ParametricEqFour: return "parameq";
        case EffectType::AnalogFilterControl: return "afsControl";
        case EffectType::PlateReverb: return "platereverb";
        case EffectType::StereoImager:
            return "imager";
        case EffectType::FreqShifter:
            return "freqshift";
        case EffectType::Resonator:
            return "resonator";
        case EffectType::PingPong:
            return "pingpong";
        case EffectType::ReverseReverb:
            return "reversereverb";
        case EffectType::Off: break;
    }
    return {};
}

EffectType effectTypeOf(std::string_view id) noexcept
{
    for (int i = 1; i <= static_cast<int>(EffectType::ReverseReverb); ++i)
        if (effectIdOf(static_cast<EffectType>(i)) == id)
            return static_cast<EffectType>(i);
    return EffectType::Off;
}

FxSlotSettings settingsOf(const model::EffectSlot& slot, ::fx::SlotKind kind,
                          std::span<const ::fx::EffectDescriptor* const> types) noexcept
{
    FxSlotSettings out;
    out.bypass = slot.bypass ? 1 : 0; // FX-045/046 (kept for Off too: the slot remembers it)
    const std::string_view id = effectIdOf(slot.type);
    if (id.empty())
        return out;
    const int type = ::fx::typeIndexOf(types, id);
    if (type < 0)
        return out;
    out.type = static_cast<std::int8_t>(type);
    for (int k = 0; k < base::kKnobs; ++k)
        out.params[k] = clamp01(slot.params[static_cast<std::size_t>(k)]);
    const auto& d = *types[static_cast<std::size_t>(type)];
    // PLUGIN: the hosted effect's own bypass (latency-aligned) and the slot kind, not the processor's bypass.
    if (::fx::isPluginEffect(d))
    {
        using ::fx::effects::Plugin;
        out.bypass = 0;
        out.options[Plugin::kBypass] = slot.bypass ? 1 : 0;
        out.options[Plugin::kSend] = kind == ::fx::SlotKind::Send ? 1 : 0;
        out.optionMask = static_cast<std::uint8_t>(1u << Plugin::kBypass | 1u << Plugin::kSend);
        return out;
    }
    const auto* set = ::fx::effectParams(id, slotBitOf(kind));
    if (set == nullptr)
        return out;
    for (const auto& param : set->params)
        if (param.k >= base::kKnobs && param.k < base::kEffectKnobs)
        {
            const auto i = static_cast<std::size_t>(param.k - base::kKnobs);
            out.params[param.k] = slot.shiftParams ? clamp01((*slot.shiftParams)[i])
                                                   : ::fx::defaultFor(param, slotBitOf(kind));
        }
    for (const auto& o : set->options)
    {
        int v = 0;
        if (o.key == "type1")
            v = slot.type1;
        else if (o.key == "type2")
            v = slot.type2;
        else if (o.key == "sync")
            v = slot.sync ? 1 : 0;
        else if (o.key == "lookAhead")
            v = slot.lookAhead ? 1 : 0;
        else
            continue; // the effect's own options are not in the model yet
        const int i = optionIndexOf(d, id, o.key);
        if (i < 0 || i >= kSlotOptions)
            continue;
        out.optionMask = static_cast<std::uint8_t>(out.optionMask | (1u << i));
        out.options[i] = static_cast<std::int16_t>(v);
    }
    return out;
}

FxSlotState sceneState(const model::Project& p, int scene, const FxSlotBank& bank, std::uint32_t quirkMask) noexcept
{
    FxSlotState st;
    const int s = scene >= 0 && scene < base::kScenes ? scene : 0;
    const auto& sc = p.scenes[static_cast<std::size_t>(s)];
    st.scene = static_cast<std::uint8_t>(s);
    st.fxMode = static_cast<std::uint8_t>(sc.routing.fxMode);
    st.quirkMask = quirkMask;
    const auto ins = bank.types(::fx::SlotKind::Insert);
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = sc.tracks[static_cast<std::size_t>(t)];
        st.insertOrder[static_cast<std::size_t>(t)] = base::validInsertOrder(track.insertOrder);
        for (int u = 0; u < kInsertUnits; ++u)
            st.slot[static_cast<std::size_t>(insertSlot(t, u))] =
                settingsOf(track.insertFx[static_cast<std::size_t>(u)], ::fx::SlotKind::Insert, ins);
    }
    st.slot[kSendSlot] = settingsOf(sc.sendFx, ::fx::SlotKind::Send, bank.types(::fx::SlotKind::Send));
    st.slot[kMasterSlot] = settingsOf(sc.masterFx, ::fx::SlotKind::Master, bank.types(::fx::SlotKind::Master));
    const auto fillBus = [&](const auto& addresses, const auto& devices, std::size_t offset, ::fx::SlotKind kind) {
        const auto types = bank.types(kind);
        for (std::size_t i = 0; i < devices.size(); ++i)
            st.slot[static_cast<std::size_t>(busSlot(addresses[i + offset]))] = settingsOf(devices[i], kind, types);
    };
    fillBus(base::kRackFxSlots, sc.rackFx, 0, ::fx::SlotKind::Master);
    fillBus(base::kSendAFxSlots, sc.sendFxExtra, 1, ::fx::SlotKind::Send);
    fillBus(base::kSendBFxSlots, sc.sendBFx, 0, ::fx::SlotKind::Send);
    fillBus(base::kMasterFxSlots, sc.masterFxExtra, 1, ::fx::SlotKind::Master);
    return st;
}
} // namespace engine::fxbank
