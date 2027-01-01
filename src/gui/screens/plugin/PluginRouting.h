// Destination picker shared by the source instrument's track menu and the project routing overview.
#pragma once

#include "base/NoteRouting.h"
#include "gui/core/Popup.h"
#include "gui/screens/TrackInfo.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>

namespace gui::screens
{
inline constexpr std::string_view kThruKey = "midi.out.pluginThru", kCaptureKey = "midi.out.pluginCapture";

inline constexpr std::string_view kNotesToKey = "midi.out.notesTo";
inline constexpr std::array<std::string_view, 5> kCaptureModes {"OFF", "CONTINUOUS", "1 BAR", "2 BARS", "4 BARS"};

inline int captureMode(ScreenHost& host)
{
    const auto* modes = host.viewAs<std::array<std::uint8_t, base::kTracks>>("plugin.captureModes");
    return modes ? std::clamp<int>((*modes)[host.state().trackScope() % base::kTracks], 0, 4) : 0;
}

inline void pickCaptureMode(ScreenHost& host)
{
    const auto scope = host.state().trackScope();
    ListRequest req;
    req.title = "CAPTURE    ·    REC + PLAY";
    req.current = captureMode(host);
    for (int mode = 0; mode < static_cast<int>(kCaptureModes.size()); ++mode)
        req.items.push_back({kCaptureModes[static_cast<unsigned>(mode)], {}, {}, mode, true,
                             mode > 1 ? "AUTO STOP" : ""});
    req.onChoose = [&host, scope](int, const ListItem& item) {
        if (scope != host.state().trackScope() || !host.command({"plugin.captureMode", scope, item.value}))
            host.showToast("Capture unavailable on this track");
    };
    host.showList(std::move(req));
}

inline void pickPartChannel(ScreenHost& host)
{
    const auto scope = host.state().trackScope();
    const int current = static_cast<int>(host.values().get(kNotesToKey, scope));
    const int dest = base::partTrack(current);
    if (!dest)
    {
        host.open("track.midiChannel");
        return;
    }
    ListRequest req;
    req.title = "PART CHANNEL";
    req.current = base::partChannel(current) - 1;
    req.touchScroll = true;
    auto names = std::make_shared<std::array<std::string, base::kMidiChannels>>();
    for (int ch = 1; ch <= base::kMidiChannels; ++ch)
    {
        auto& name = (*names)[static_cast<unsigned>(ch - 1)];
        name = "CHANNEL " + std::to_string(ch);
        req.items.push_back({name, {}, {}, base::part(dest, ch)});
    }
    req.onChoose = [&host, names, scope](int, const ListItem& item) {
        host.values().set(kNotesToKey, scope, static_cast<float>(item.value));
    };
    host.showList(std::move(req));
}

inline void pickPluginRoute(ScreenHost& host, std::uint16_t source, bool capture, bool part = false)
{
    if (source >= base::kTracks)
        return;
    const auto key = part ? kNotesToKey : capture ? kCaptureKey : kThruKey;
    const auto scope = host.state().trackScope(source + 1);
    const int raw = static_cast<int>(host.values().get(key, scope));
    const int current = part ? base::partTrack(raw) : raw;
    const int channel = part && current ? base::partChannel(raw) : 1;
    // Copy the names. Track summaries can be replaced while the list remains open.
    struct Text
    {
        std::string title;
        std::array<std::string, base::kTracks + base::kMidiChannels> names;
    };
    auto text = std::make_shared<Text>();
    text->title = std::string(part ? "NOTES TO" : capture ? "CAPTURE TO" : "NOTE THRU") + "    ·    TRACK " + std::to_string(source + 1);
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
    add(part ? "MIDI OUT" : capture ? "THIS TRACK" : "OFF", 0);
    if (capture)
    {
        add("BY CHANNEL", base::kByChannel, "CH = TRACK");
        add("SPLIT PARTS", base::kSplitParts, "NOTES TO");
    }
    unsigned active = 0;
    std::array<int, base::kTracks> thru {};
    for (std::uint16_t i = 0; i < base::kTracks; ++i)
    {
        const auto s = host.state().trackScope(i + 1);
        const int mode = trackMode(host, i + 1);
        if (mode == 4)
            thru[i] = static_cast<int>(host.values().get(kThruKey, s));
        else if (mode == kExternalMidi)
            thru[i] = base::partTrack(static_cast<int>(host.values().get(kNotesToKey, s)));
        if (thru[i])
            active |= 1u << i;
    }
    for (std::uint16_t i = 0; i < base::kTracks; ++i)
    {
        const auto& track = host.state().tracks[i];
        const bool unavailable = part && trackMode(host, i + 1) != 4;
        if (unavailable && current != i + 1)
            continue;
        const bool loop = !capture && base::noteRouteLoops(thru, active, source, i + 1);
        auto& label = text->names[i];
        label = track.name.empty() ? "TRACK " + std::to_string(i + 1) : std::string(track.name);
        add(label, i + 1, unavailable ? "MISSING" : loop ? std::string_view("LOOP") : track.typeBadge, !loop && !unavailable,
            {i + 1, padColour(host, i + 1), !track.hasContent, track.muted});
    }
    if (part && req.items.size() == 1)
        add("NO PLUG-IN TRACKS", -1, {}, false);
    if (!capture && !part)
        for (int ch = 1; ch <= base::kMidiChannels; ++ch)
        {
            auto& name = text->names[static_cast<std::size_t>(base::kTracks + ch - 1)];
            name = "MIDI OUT  " + std::to_string(ch);
            add(name, base::kTracks + ch);
        }
    req.onChoose = [&host, text, scope, key, part, channel](int, const ListItem& item) {
        const int value = part && item.value ? base::part(item.value, channel) : item.value;
        host.values().set(key, scope, static_cast<float>(value));
    };
    host.showList(std::move(req));
}
} // namespace gui::screens
