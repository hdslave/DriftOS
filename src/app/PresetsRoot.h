// Where the user presets of a kind ("Plugins", "FX") are, shared by the programs of the stick:
//   <root>/data/presets/<kind>    on the unit, started from a start menu: <root> is SAVE TO's place (app/SavePlace.h).
//                                 The other place's are read too, and <shared>/Presets/<kind>, from before
//   <data>/Presets/<kind>         else
// Made when the first preset is saved.
#pragma once

#include "app/SavePlace.h"
#include "base/StickFolders.h"
#include "presets/PresetFiles.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace app
{
inline presets::Root presetsRoot(const std::filesystem::path& shared, const std::shared_ptr<const SavePlace>& place,
                                 std::string_view kind)
{
    if (shared.empty())
        return {};
    const auto own = (shared / "Presets" / kind).string();
    if (place == nullptr || place->session().empty())
        return own;
    const auto below = [kind = std::string(kind)](const std::filesystem::path& root) {
        return root.empty() ? std::string {} : (root / base::stick::kData / base::stick::kPresets / kind).string();
    };
    if (! place->offered())
        return {below(place->session()), own};
    return presets::Root([place, below, own] {
        const auto now = place->now();
        presets::Places at {below(now.root), {}, std::string(now.problem)};
        for (auto folder : {below(place->stickRoot()), below(place->inside()), own})
            if (folder != at.path)
                at.others.push_back(std::move(folder));
        return at;
    });
}
} // namespace app
