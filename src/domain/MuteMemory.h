// MUTE / SOLO MEMORY's edits (a setting of tristantinus's SP-16 APP; the rule is model/MuteLayers.h): what the UI's
// mute and solo gestures read and write. A track's mute (solo) is shown and toggled as the engine plays it: its own
// flag or the playing pattern's. An edit writes the layer the setting names, as one undo step that is exact both ways.
// Message thread only.
#pragma once

#include "edit/Command.h"
#include "model/MuteLayers.h"
#include "model/Project.h"

#include <cstdint>
#include <memory>

namespace domain::mutes
{
using model::mutes::Memory;
enum class Flag : std::uint8_t { Mute, Solo };

// One flag of one scene as its two layers.
model::mutes::Layers layersOf(const model::Project&, Flag, int scene) noexcept;
// As the engine plays it in (scene, pattern).
bool on(const model::Project&, Flag, int scene, int pattern, int track) noexcept;
bool anySolo(const model::Project&, int scene, int pattern) noexcept;

// The edit that turns the tracks in `set` on and those in `clear` off while `pattern` plays (labelled `label`); null
// when nothing changes.
std::unique_ptr<edit::Command> change(const model::Project&, Memory, Flag, int scene, int pattern, std::uint16_t set,
                                      std::uint16_t clear, std::string_view label);
// One track to `want`.
std::unique_ptr<edit::Command> set(const model::Project&, Memory, Flag, int scene, int pattern, int track, bool want);
} // namespace domain::mutes
