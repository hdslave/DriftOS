#pragma once

#include "base/PluginIds.h"
#include "model/PluginMotion.h"
#include "model/Project.h"

#include <string>
#include <string_view>
#include <type_traits>

namespace services::store::codec
{
inline const base::PluginRename* projectPluginRename(std::string_view id)
{
    for (const auto& entry : base::kPluginRenames)
        if (id == entry.previous)
            return &entry;
    return nullptr;
}

// Run after reading the whole record so field order cannot undo the new label. State, preset keys,
// parameter numbers, user labels and unrelated strings are independent of the plug-in ID.
template <typename S>
bool migrateProjectPlugin(S& value)
{
    if constexpr (std::is_same_v<S, model::PluginInstrument> || std::is_same_v<S, model::PluginFx>)
    {
        if (const auto* entry = projectPluginRename(value.id))
        {
            value.id = entry->current;
            value.name = entry->name;
            if constexpr (std::is_same_v<S, model::PluginFx>)
            {
                const auto start = value.path.find_last_of("/\\") + 1;
                if (std::string_view(value.path).substr(start) == entry->oldFile)
                    value.path.replace(start, entry->oldFile.size(), entry->file);
            }
            return true;
        }
    }
    else if constexpr (std::is_same_v<S, model::ModLink> || std::is_same_v<S, model::PluginClip> ||
                       std::is_same_v<S, model::MidiLearn>)
    {
        if (const auto* entry = projectPluginRename(value.pluginId))
        {
            value.pluginId = entry->current;
            if constexpr (! std::is_same_v<S, model::MidiLearn>)
                value.device = entry->name;
            return true;
        }
    }
    else if constexpr (std::is_same_v<S, model::MotionLane>)
    {
        if (const auto address = model::pluginmotion::parse(value.param))
            if (const auto* entry = projectPluginRename(address->plugin))
            {
                value.param = model::pluginmotion::key(address->insert, entry->current, address->parameter);
                value.device = entry->name;
                return true;
            }
    }
    return false;
}
} // namespace services::store::codec
