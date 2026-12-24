// LV2 discovery uses bundle metadata; it does not load or execute the plug-in.
#pragma once

#include "base/Result.h"
#include "plugin/scan/ElfCheck.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace plugin::lv2
{
constexpr std::string_view kIdPrefix = "lv2:";
enum class PortType
{
    Unsupported,
    Audio,
    Control,
    Sequence
};
struct Port
{
    std::uint32_t index = 0;
    PortType type = PortType::Unsupported;
    bool input = false, midi = false, time = false, optional = false, stepped = false, toggled = false;
    float minimum = 0, maximum = 1, initial = 0;
    std::string symbol, name;
};
struct Description
{
    std::string uri, name, bundle, binary;
    std::string version; // "minorVersion.microVersion"; "" = the bundle gives neither
    std::vector<Port> ports;
    std::vector<std::string> required;
    bool instrument = false, effect = false, notes = false, worker = false;
    int inputs = 0, outputs = 0;
    std::string id() const { return std::string(kIdPrefix) + uri; }
};

std::vector<std::string> defaultSearchPaths();
std::vector<std::string> findBundles(const std::vector<std::string>& paths,
                                     const std::filesystem::path& excludedFolder = {});
base::Result<std::vector<Description>> readBundle(const std::string& path);
base::Result<void> check(const Description& plug, scan::AbiPolicy abi = {});
} // namespace plugin::lv2
