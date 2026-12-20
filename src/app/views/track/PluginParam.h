// Stable parameter identity shared by MIDI maps and plug-in XY pads.
#pragma once

#include "plugin/clap/Instance.h"
#include "plugin/lv2/Metadata.h"

#include <algorithm>
#include <cmath>

namespace app::track
{
inline bool assignable(const plugin::clap::ParamInfo* p)
{
    return p && ! p->hidden() && ! p->readOnly() && std::isfinite(p->minValue) &&
           std::isfinite(p->maxValue) && p->maxValue > p->minValue;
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
} // namespace app::track
