#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>

namespace gui
{
// Display branding. A renamed plug-in is shown by its current name, whichever name its file or a saved project still
// holds. Plug-in IDs keep their old spelling, because saved projects and presets find the plug-in by them.
inline constexpr std::string_view kFonicPlugin = "io.github.minitonic.minitonic";
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kRenamedPlugins {{
    {kFonicPlugin, "Fonic"},
    {"com.hdslave.riptide", "Mist"},
    {"com.hdslave.syllable", "Zilla"},
    {"com.hdslave.tb-mpc-3-p-0", "Slink"},
}};

inline constexpr std::string_view pluginName(std::string_view id, std::string_view name) noexcept
{
    for (const auto& [renamed, current] : kRenamedPlugins)
        if (id == renamed)
            return current;
    if (name.starts_with("hdslave ") && name.size() > 8)
        name.remove_prefix(8);
    return name.empty() ? id : name;
}

inline std::string_view pluginCredit(std::string_view id, std::string_view vendor) noexcept
{
    return id == kFonicPlugin ? std::string_view("hdslave x nicokaniak") : vendor;
}

inline std::string pluginLabel(std::string_view id, std::string_view name, std::string_view vendor)
{
    std::string label(pluginName(id, name));
    const auto credit = pluginCredit(id, vendor);
    if (! credit.empty())
        label.append(" \xC2\xB7 ").append(credit);
    return label;
}

// The pickers' detail column: the version exactly as the plug-in reports it, then what else the picker shows there.
// Either may be empty.
inline std::string pluginDetail(std::string_view version, std::string_view format)
{
    std::string detail(version);
    if (! version.empty() && ! format.empty())
        detail.append(" \xC2\xB7 ");
    return detail.append(format);
}

// The pickers' order: A to Z by the name they show, upper and lower case alike.
inline bool pluginBefore(std::string_view idA, std::string_view nameA, std::string_view idB, std::string_view nameB)
{
    const auto a = pluginName(idA, nameA), b = pluginName(idB, nameB);
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
                                        [&](char x, char y) { return lower(x) < lower(y); });
}
} // namespace gui
