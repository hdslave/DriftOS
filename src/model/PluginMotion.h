// MOTION RECORD's lanes of plug-in parameters. A lane is a MotionLane of its track like any other; its key names the
// parameter for good, where the app's own parameters have a key of the catalogue (params/Params.h):
//
//   plugin:<insert>:<plug-in id>:<parameter>
//
//   insert      -1 = the track's instrument, 0-5 = FX1-FX6 (the slot, not its place in the chain)
//   plug-in id  as the project names the plug-in; it may hold ':' (the key is read from both ends)
//   parameter   the CLAP parameter id in decimal, or the symbol of an LV2 port
//
// What the catalogue knows of the app's own parameters the lane keeps itself (MotionLane's device, name, low, high and
// stepped), so that it can be shown and copied while the plug-in is away. It plays only while the insert holds that
// plug-in and the parameter still has that range, the rule of the plug-in step locks (PluginClip). Builds before this
// one keep such a lane as they keep any key they do not know: listed under its key, saved again, not played.
#pragma once

#include "model/Track.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace model::pluginmotion
{
struct Address
{
    int insert = -1;
    std::string_view plugin, parameter; // into the key that was read
    // The CLAP parameter id; empty = an LV2 port symbol.
    std::optional<std::uint32_t> id() const noexcept;
};

bool isKey(std::string_view key) noexcept;
std::string key(int insert, std::string_view plugin, std::string_view parameter);
std::string key(int insert, std::string_view plugin, std::uint32_t parameter);
std::optional<Address> parse(std::string_view key) noexcept; // empty: not one, or damaged

// A plug-in parameter that moves: what its lane is written with.
struct Target
{
    std::string key, device, name; // the lane's key, the plug-in's and the parameter's names
    double low = 0.0, high = 1.0;
    bool stepped = false;
    double clamp(double value) const noexcept; // into the range; a stepped one to a whole number
    friend bool operator== (const Target&, const Target&) = default;
};
void describe(MotionLane& lane, const Target& target);
Target targetOf(const MotionLane& lane);
} // namespace model::pluginmotion
