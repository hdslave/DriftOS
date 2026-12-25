// DRUM MACHINE (GENERATE, KIT): which note of its instrument each drum of the kit plays. AUTO reads the track's DRUM
// MAP by its pads' names, else Foundry's pads, else General MIDI's drum keys.
#pragma once

#include "model/DrumPads.h"
#include "model/GenerateKit.h"

#include <array>
#include <cstddef>
#include <string_view>

namespace model::drums
{
static_assert(kGenDrums == kit::Count - kit::Kick);

// A track that sends notes to one instrument. A SAMPLE track has one sound, and the AS-1 plays one note at a time.
inline bool canPlayKit(const Track& track) noexcept
{
    return ! track.isFrozen() && (track.type == TrackType::Plugin || (isExternalMidi(track.type) && ! track.usesAs1()));
}

// `word` in lower case, anywhere in the name.
constexpr bool mentions(std::string_view name, std::string_view word) noexcept
{
    for (std::size_t at = 0; at + word.size() <= name.size(); ++at)
    {
        std::size_t n = 0;
        while (n < word.size() &&
               (name[at + n] >= 'A' && name[at + n] <= 'Z' ? static_cast<char>(name[at + n] - 'A' + 'a')
                                                           : name[at + n]) == word[n])
            ++n;
        if (n == word.size())
            return true;
    }
    return false;
}

struct KitPad
{
    int note = -1;
    std::string_view name;
};
// What the instrument calls its pads: the map's names, or Foundry's. Without either every name is empty.
inline std::array<KitPad, base::kPads> kitPads(const Track& track) noexcept
{
    std::array<KitPad, base::kPads> pads;
    const auto& map = track.midiScale;
    bool named = false;
    if (map.type == scales::kDrumMap)
        for (std::size_t i = 0; i < pads.size(); ++i)
            if (map.drumNotes[i] < scales::kDrumOff)
            {
                pads[i] = {map.drumNotes[i], map.drumNames[i]};
                named = named || ! map.drumNames[i].empty();
            }
    if (! named && isFoundry(track))
        for (std::size_t i = 0; i < pads.size(); ++i)
            pads[i] = {kFoundryPadRoot + static_cast<int>(i), kFoundryNames[i]};
    return pads;
}

// The note AUTO gives drum `drum` (kit::Kick + drum), -1 = the instrument has no such drum.
inline int autoKitNote(const Track& track, int drum) noexcept
{
    const auto role = kit::checked(kit::Kick + drum);
    // The style whose percussion is a bell line.
    const bool bell = track.seq.gen.style == kGenStyleElectro;
    const auto pads = kitPads(track);
    bool named = false;
    int first = -1;
    for (const auto& pad : pads)
    {
        named = named || ! pad.name.empty();
        if (pad.note < 0 || pad.note >= kGenDrumAuto || kit::identify(pad.name) != role)
            continue;
        if (role != kit::Perc || mentions(pad.name, bell ? "cowbell" : "conga"))
            return pad.note;
        if (first < 0)
            first = pad.note;
    }
    if (named)
        return first;
    constexpr std::array<int, kGenDrums> kGeneralMidi{36, 38, 39, 42, 46, 70, 63, 45};
    return role == kit::Perc && bell ? 56 : kGeneralMidi[static_cast<std::size_t>(drum)]; // 56: its cowbell
}

inline int kitNote(const Track& track, int drum) noexcept
{
    const int own = track.seq.gen.drumNotes[static_cast<std::size_t>(drum)];
    return own < kGenDrumAuto ? own : autoKitNote(track, drum);
}
// What the instrument calls that note, or nothing.
inline std::string_view kitNoteName(const Track& track, int note) noexcept
{
    for (const auto& pad : kitPads(track))
        if (pad.note >= 0 && pad.note == note)
            return pad.name;
    return {};
}
} // namespace model::drums
