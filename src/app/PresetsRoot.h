// Where the user presets of a kind ("Plugins", "FX") are, shared by the programs of the stick:
//   <stick>/data/presets/<kind>   on the unit, started from the boot menu; <stick>/Presets/<kind>, from before, is read
//   <data>/Presets/<kind>         else
// Made when the first preset is saved.
#pragma once

#include "base/StickFolders.h"
#include "presets/PresetFiles.h"

#include <filesystem>
#include <string_view>

namespace app
{
inline presets::Root presetsRoot(const std::filesystem::path& shared, const std::filesystem::path& bootUsbRoot,
                                 std::string_view kind)
{
    if (shared.empty())
        return {};
    auto own = (shared / "Presets" / kind).string();
    if (bootUsbRoot.empty())
        return own;
    return {(bootUsbRoot / base::stick::kData / base::stick::kPresets / kind).string(), std::move(own)};
}
} // namespace app
