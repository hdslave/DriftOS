#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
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

// What each bundled plug-in is, in the few words a picker has room for: their own descriptions are whole sentences.
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 14> kPluginSummaries {{
    {"com.hdslave.anvil", "Morphing percussion synthesizer"},
    {"com.hdslave.cortex-filter", "Morphing stereo filter"},
    {"com.hdslave.echelon", "Eight-oscillator synth and sequencer"},
    {kFonicPlugin, "Monophonic drum synth"},
    {"com.hdslave.foundry", "16-voice analog-style drum machine"},
    {"com.hdslave.kerf", "Monophonic subtractive synth"},
    {"com.hdslave.machine", "18-engine synth and drum kit"},
    {"com.hdslave.riptide", "Eight-voice Super Saw synth"},
    {"com.hdslave.moonbass", "Analog-style kick synth"},
    {"com.hdslave.mystik", "Hand percussion synth"},
    {"com.hdslave.nexus", "Macro oscillator synth"},
    {"com.hdslave.reverie", "Pad and chord synth"},
    {"com.hdslave.tb-mpc-3-p-0", "Acid bass synth and step sequencer"},
    {"com.hdslave.syllable", "Vocal harmony and vocoder"},
}};

// What a picker says a plug-in is: the words above, else the first line of the plug-in's own description, at most
// kDescriptionBytes of it. "" = it has none.
inline constexpr std::size_t kDescriptionBytes = 200;
inline std::string pluginDescription(std::string_view id, std::string_view description)
{
    for (const auto& [plugin, summary] : kPluginSummaries)
        if (id == plugin)
            return std::string(summary);
    std::string line;
    bool cut = false;
    for (const char c : description)
    {
        const auto byte = static_cast<unsigned char>(c);
        const bool space = byte <= 0x20 || byte == 0x7F;
        if ((c == '\n' || c == '\r') && ! line.empty())
            break;
        if (space && (line.empty() || line.back() == ' '))
            continue;
        if (line.size() >= kDescriptionBytes && (byte & 0xC0) != 0x80) // whole characters
        {
            cut = true;
            break;
        }
        line += space ? ' ' : c;
    }
    while (! line.empty() && line.back() == ' ')
        line.pop_back();
    return cut ? line + "\xE2\x80\xA6" : line;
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
