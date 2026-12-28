#pragma once

#include "model/PluginMotion.h"
#include "model/Project.h"

#include <string>
#include <string_view>
#include <type_traits>

namespace services::store::codec
{
// Project input only. Scanning, creating a plug-in and saving a project all use the actual descriptor ID.
struct ProjectPluginRename
{
    std::string_view previous, current, name, oldFile, file;
};

inline const ProjectPluginRename* projectPluginRename(std::string_view id)
{
    static constexpr ProjectPluginRename renames[] {
        {"com.hdslave.tb-mpc-3-p-0", "com.hdslave.slink", "Slink", "TB-MPC-3-P-0.clap", "Slink.clap"},
        {"com.hdslave.riptide", "com.hdslave.mist", "Mist", "Riptide.clap", "Mist.clap"},
        {"io.github.minitonic.minitonic", "com.hdslave.fonic", "Fonic", "minitonic.clap", "Fonic.clap"},
        {"com.hdslave.syllable", "com.hdslave.zilla", "Zilla", "Syllable.clap", "Zilla.clap"},
        {"com.hdslave.pro8-sp16", "com.hdslave.pro1", "PRO1", "PRO8.clap", "PRO1.clap"},
    };
    if (! id.empty())
        for (const auto& entry : renames)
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
