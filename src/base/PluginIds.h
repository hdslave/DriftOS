#pragma once

#include <string_view>

namespace base
{
// Only for loading projects and identifying older preset folders. Discovery
// and new files always use the actual ID published by the plug-in.
struct PluginRename
{
    std::string_view previous, current, name, oldFile, file;
};

inline constexpr PluginRename kPluginRenames[] {
    {"com.hdslave.tb-mpc-3-p-0", "com.hdslave.slink", "Slink", "TB-MPC-3-P-0.clap", "Slink.clap"},
    {"com.hdslave.riptide", "com.hdslave.mist", "Mist", "Riptide.clap", "Mist.clap"},
    {"io.github.minitonic.minitonic", "com.hdslave.fonic", "Fonic", "minitonic.clap", "Fonic.clap"},
    {"com.hdslave.syllable", "com.hdslave.zilla", "Zilla", "Syllable.clap", "Zilla.clap"},
    {"com.hdslave.pro8-sp16", "com.hdslave.pro1", "PRO1", "PRO8.clap", "PRO1.clap"},
};

inline std::string_view previousPluginId(std::string_view id)
{
    for (const auto& entry : kPluginRenames)
        if (id == entry.current)
            return entry.previous;
    return {};
}
} // namespace base
