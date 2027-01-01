// Destination picker shared by the source instrument's track menu and the project routing overview.
#pragma once

#include "base/NoteRouting.h"
#include "gui/core/Popup.h"
#include "gui/screens/TrackInfo.h"

#include <array>
#include <memory>
#include <string>

namespace gui::screens
{
inline constexpr std::string_view kThruKey = "midi.out.pluginThru", kCaptureKey = "midi.out.pluginCapture";

inline void pickPluginRoute(ScreenHost& host, std::uint16_t source, bool capture)
{
    if (source >= base::kTracks)
        return;
    const auto key = capture ? kCaptureKey : kThruKey;
    const int current = static_cast<int>(host.values().get(key, source));
    // Copy the names. Track summaries can be replaced while the list remains open.
    struct Text
    {
        std::string title;
        std::array<std::string, base::kTracks + base::kMidiChannels> names;
    };
    auto text = std::make_shared<Text>();
    text->title = std::string(capture ? "CAPTURE" : "NOTE THRU") + "    ·    TRACK " + std::to_string(source + 1);
    ListRequest req;
    req.title = text->title;
    req.touchScroll = true;
    const auto add = [&](std::string_view label, int dest, std::string_view detail = {}, bool enabled = true,
                         ListChip chip = {}) {
        if (dest == current)
            req.current = static_cast<int>(req.items.size());
        req.items.push_back({label, {}, {}, dest, enabled, detail});
        req.chips.push_back(chip);
    };
    add("OFF", 0);
    if (capture)
        add("BY CHANNEL", base::kTracks + 1);

    unsigned plugins = 0;
    std::array<int, base::kTracks> thru {};
    for (std::uint16_t i = 0; i < base::kTracks; ++i)
    {
        thru[i] = static_cast<int>(host.values().get(kThruKey, i));
        if (trackMode(host, i + 1) == 4)
            plugins |= 1u << i;
    }
    for (std::uint16_t i = 0; i < base::kTracks; ++i)
    {
        const auto& track = host.state().tracks[i];
        const bool loop = !capture && base::noteRouteLoops(thru, plugins, source, i + 1);
        auto& label = text->names[i];
        label = track.name.empty() ? "TRACK " + std::to_string(i + 1) : std::string(track.name);
        add(label, i + 1, loop ? std::string_view("LOOP") : track.typeBadge, !loop,
            {i + 1, padColour(host, i + 1), !track.hasContent, track.muted});
    }
    if (!capture)
        for (int ch = 1; ch <= base::kMidiChannels; ++ch)
        {
            auto& name = text->names[static_cast<std::size_t>(base::kTracks + ch - 1)];
            name = "MIDI OUT  " + std::to_string(ch);
            add(name, base::kTracks + ch);
        }
    req.onChoose = [&host, text, source, key](int, const ListItem& item) {
        host.values().set(key, source, static_cast<float>(item.value));
    };
    host.showList(std::move(req));
}
} // namespace gui::screens
