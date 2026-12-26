// A data file that comes with DriftOS and that a user can replace by an own copy in the library: MIDI/presets.tsv and
// Chords/MIDI.tsv. DriftOS's own folder has a copy. ZIPs up to 0.0.7 put it in the library.
#pragma once

#include <filesystem>

namespace app
{
// DriftOS's own folder on the stick, apps/driftos: the program with what comes with it. "" when there is none, as with
// a program that was copied to the stick on its own. Its files go with the next update, so nothing a user makes, edits
// or adds may live in it. The launcher names the folder (BOOTMENU_APP_DIR). `stick` is the boot stick's root.
std::filesystem::path packageFolder(const std::filesystem::path& stick);

// The file to read for `name` (relative to the library), or "" when there is none: the user's own copy in the library,
// then the one of `packageFolder`. A copy that an earlier ZIP left in the library, unchanged since, does not hide a
// newer one. `stick` is the boot stick's root ("" without a boot menu).
std::filesystem::path packagedFile(const std::filesystem::path& library, const std::filesystem::path& stick,
                                   const std::filesystem::path& name);

// The file `name` that comes with DriftOS and that nobody replaces, or "": the one of `packageFolder`, on the stick or
// in the unit, else the one in `resources`, the folder of a build or of an installation on a computer.
std::filesystem::path packagedResource(const std::filesystem::path& stick, const std::filesystem::path& resources,
                                       const std::filesystem::path& name);
} // namespace app
