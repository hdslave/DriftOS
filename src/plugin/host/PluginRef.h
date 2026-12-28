// What a project stores for a PLUGIN slot (plan §10.2 "Persistence"): the plug-in id, where its binary was (a hint:
// the scanner finds it by id when it moved), a preset reference, bypass, and the state file — the content id of a
// blob in the bundle's StateStore (empty = the plug-in's defaults). The model / codec side maps these fields; this
// module only resolves and fills them.
#pragma once

#include "base/Result.h"

#include <optional>
#include <string>

namespace plugin::scan
{
class Scanner;
}

namespace plugin::host
{
// A whole scene includes its buses. TRACK ALL (-1) includes just instruments and inserts.
struct StatePlace
{
    int scene = -1;
    std::optional<int> track = {};
    bool includes(int sc, int tr) const noexcept
    {
        if (scene >= 0 && scene != sc)
            return false;
        return ! track || (*track == -1 ? tr >= 0 : tr == *track);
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
