// What a project keeps about one parameter of a hosted plug-in, apart from the plug-in's own state: motion lanes and
// step clips (automation), the track's modulation links, HOME pins, an effect's X/Y axes and MIDI links. A plug-in that
// asks to have its parameter forgotten (CLAP's params.clear) gets them removed here.
#pragma once

#include "base/FxSlot.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace edit
{
class Command;
}
namespace model
{
struct Project;
}

namespace domain::plugins
{
// Which references go: AUTOMATIONS and MODULATIONS of CLAP, or everything.
struct ParamReferences
{
    bool automation = false, modulation = false, everything = false;
};
// Where the plug-in is: a track's instrument (no slot), one of its inserts, or a SEND / MASTER slot of the scene
// (`track` is not read then).
struct PluginPlace
{
    int scene = 0, track = 0;
    std::optional<base::FxSlot> slot {};
};

// The references to CLAP parameter `param` of plug-in `id` at `place`, removed as one undo step. Null = there are none,
// or the plug-in is not there. A MIDI link serves every scene, and one without a track every track: it goes only when
// none of the other places it reaches holds that plug-in too.
std::unique_ptr<edit::Command> clearParamReferences(const model::Project&, const PluginPlace& place, std::string_view id,
                                                    std::uint32_t param, ParamReferences which);
} // namespace domain::plugins
