// Resolve sample identities while building the scene or handling an edit. The audio thread only needs the role.
#pragma once

#include "model/Project.h"

#include <array>
#include <string_view>

namespace model::kit
{
inline Role identify(std::string_view name) noexcept
{
    // Inspect the basename only. Numbered machine samples (BD01, 909_CH) work without
    // matching the "ch" in "chord" or "oh" in an unrelated word.
    name.remove_prefix(name.find_last_of("/\\") + 1);
    std::array<char, 20> token{};
    bool open = false, hat = false, bass = false;
    Role found = Off;
    for (std::size_t i = 0; i < name.size();)
    {
        std::size_t n = 0;
        while (i < name.size())
        {
            // Split DeepKick and ClosedHH but keep abbreviations like CHH intact.
            if (n && name[i] >= 'A' && name[i] <= 'Z' && name[i - 1] >= 'a' && name[i - 1] <= 'z')
                break;
            char c = name[i++];
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c + 'a' - 'A');
            if (c < 'a' || c > 'z')
                break;
            if (n < token.size())
                token[n++] = c;
        }
        if (n == 0)
            continue;
        const std::string_view s(token.data(), n);
        if (s == "loop" || s == "loops" || s == "breakbeat" || s == "drumloop")
            return Off;
        const bool openHat = s == "oh" || s == "ohh" || s == "openhh" || s == "hho" || s == "openhat" ||
                             s == "openhihat" || s == "hatopen";
        open |= s == "open" || openHat;
        hat |= s == "hh" || s == "ch" || s == "chh" || s == "hihat" || s == "hat" || s == "hats" ||
               s == "closedhat" || s == "closedhihat" || s == "hatclosed" || s == "hhc" || s == "closedhh" ||
               openHat;
        Role r = Off;
        if (s == "kick" || s == "bd" || s == "kik" || s == "kickdrum" || s == "bassdrum" || (bass && s == "drum"))
            r = Kick;
        else if (s == "snare" || s == "sn" || s == "sd" || s == "snaredrum")
            r = Snare;
        else if (s == "clap" || s == "cp" || s == "handclap" || s == "claps")
            r = Clap;
        else if (s == "shaker" || s == "shak" || s == "tamb" || s == "tambourine" || s == "maracas")
            r = Shaker;
        else if (s == "tom" || s == "toms" || s == "lowtom" || s == "hightom" || s == "midtom")
            r = Tom;
        else if (s == "perc" || s == "percussion" || s == "conga" || s == "bongo" || s == "rim" ||
                 s == "rimshot" || s == "clave" || s == "cowbell" || s == "woodblock")
            r = Perc;
        bass = s == "bass";
        if (r != Off && found != Off && found != r)
            return Off;
        if (r != Off)
            found = r;
    }
    if (hat)
        return found != Off ? Off : open ? Open : Closed;
    return found;
}

inline Role detect(const Project& project, const Track& track) noexcept
{
    if (track.type != TrackType::Sample || track.isFrozen() || track.playback.sample.empty())
        return Off;
    if (const auto* ref = project.sample(track.playback.sample))
    {
        if (const auto role = identify(ref->name); role != Off)
            return role;
        return identify(ref->path);
    }
    // Unresolved pool references can be hashes. Never interpret a pair of hex digits as BD.
    const std::string_view id = track.playback.sample;
    if (id.starts_with("sha256:") ||
        (id.size() >= 32 && id.find_first_not_of("0123456789abcdefABCDEF") == std::string_view::npos))
        return Off;
    return identify(id);
}

inline Role resolve(const Project& project, const Track& track) noexcept
{
    const auto role = checked(track.seq.gen.kitRole);
    return role == Auto ? detect(project, track) : role;
}
} // namespace model::kit
