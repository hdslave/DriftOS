// What a project stores for a PLUGIN slot (plan §10.2 "Persistence"): the plug-in id, where its binary was (a hint:
// the scanner finds it by id when it moved), a preset reference, bypass, and the state file — the content id of a
// blob in the bundle's StateStore (empty = the plug-in's defaults). The model / codec side maps these fields; this
// module only resolves and fills them.
#pragma once

#include "base/Result.h"

#include <string>

namespace plugin::scan
{
class Scanner;
}

namespace plugin::host
{
// Restrict state capture to a scene or to one instrument and its insert effects. Defaults include all slots.
struct StatePlace
{
    int scene = -1, track = -1;
    bool includes(int sc, int tr) const noexcept
    {
        return (scene < 0 || scene == sc) && (track < 0 || track == tr);
    }
};

struct PluginRef
{
    std::string pluginId;
    std::string pathHint;
    std::string presetRef;
    std::string stateFile; // "sha256:<hex>" (clap::StateStore), empty = defaults
    bool bypass = false;
};

// The scanner's preferred binary for the plug-in ID. A saved path can explain why an unavailable binary was blocked.
base::Result<std::string> resolveBinary(const PluginRef& ref, const scan::Scanner& scanner);
} // namespace plugin::host
