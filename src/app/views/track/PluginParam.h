// Stable parameter identity shared by MIDI maps, HOME encoders and plug-in XY pads.
#pragma once

#include "model/PluginMotion.h"
#include "plugin/clap/Instance.h"
#include "plugin/lv2/Metadata.h"

#include <algorithm>
#include <charconv>

namespace app { struct AppContext; }

namespace app::track
{
plugin::clap::Instance* livePlugin(AppContext&, int scene, int track, int slot);

// Resolve the currently displayed bank once for both lock creation and live modulation.
struct Shared;
const plugin::clap::ParamInfo* visibleControl(Shared&, plugin::clap::Instance&, int slot, int control,
                                            std::string_view& group, bool& fine);

inline bool assignable(const plugin::clap::ParamInfo* p)
{
    return p && p->assignable();
}

inline std::string_view portSymbol(const plugin::lv2::Description& desc, std::uint32_t id)
{
    const auto it = std::ranges::lower_bound(desc.ports, id, {}, &plugin::lv2::Port::index);
    if (it != desc.ports.end() && it->index == id && it->input && it->type == plugin::lv2::PortType::Control)
        return it->symbol;
    return {};
}

inline std::uint32_t portId(const plugin::lv2::Description& desc, std::string_view symbol)
{
    const auto it = std::ranges::find_if(desc.ports, [symbol](const plugin::lv2::Port& port) {
        return port.input && port.type == plugin::lv2::PortType::Control && port.symbol == symbol;
    });
    return it != desc.ports.end() ? it->index : CLAP_INVALID_ID;
}

// MIDI mappings and HOME pins store CLAP ids as decimal strings and LV2 ports by symbol.
inline clap_id parameterId(const plugin::clap::Instance& inst, std::string_view key)
{
    if (key.empty())
        return CLAP_INVALID_ID;
    if (const auto* desc = inst.lv2Description())
        return portId(*desc, key);
    clap_id id = CLAP_INVALID_ID;
    const auto* end = key.data() + key.size();
    const auto r = std::from_chars(key.data(), end, id);
    return r.ec == std::errc{} && r.ptr == end ? id : CLAP_INVALID_ID;
}

// The key of parameter `id`'s MOTION RECORD lanes (model/PluginMotion.h) with the plug-in in `insert` (-1: the track's
// instrument). Empty: no lane can name it.
inline std::string motionKey(const plugin::clap::Instance& inst, int insert, clap_id id)
{
    if (const auto* desc = inst.lv2Description())
    {
        const auto symbol = portSymbol(*desc, id);
        return symbol.empty() ? std::string{} : model::pluginmotion::key(insert, inst.info().id, symbol);
    }
    return model::pluginmotion::key(insert, inst.info().id, id);
}
} // namespace app::track
