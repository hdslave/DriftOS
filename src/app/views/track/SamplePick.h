// A file the player chooses in BROWSE for the selected track's plug-in (org.sixteen.sample-menu/1) instead of for the
// track itself. The PLUGIN page's part makes one and opens the screen "plugin.browse"; the BROWSE part shows it and
// hands each loaded file over; leaving the screen, or losing the plug-in, ends it (Shared::endPick).
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace app::track
{
struct SamplePick
{
    std::string label;              // what the file is for ("KICK"), "" = unnamed
    std::filesystem::path current;  // the file it has, empty = none
    std::vector<std::string> types; // file types it takes, lower case without the dot; empty = every one
    std::function<bool(const std::filesystem::path&, std::string& why)> load; // false: refused, `why` may say why
    std::function<void()> closed;
};
} // namespace app::track
