// A data file that comes with DriftOS and that a user can replace by an own copy in the library: MIDI/presets.tsv and
// Chords/MIDI.tsv. The stick ZIP keeps its copy in base::kPackageFolder. ZIPs up to 0.0.7 put it in the library.
#pragma once

#include <filesystem>

namespace app
{
// The file to read for `name` (relative to the library), or "" when there is none: the user's own copy in the library,
// then the ZIP's. A copy that an earlier ZIP left in the library, unchanged since, counts as the ZIP's, so it does not
// hide a newer one. `stick` is the boot stick's root ("" without a boot menu).
std::filesystem::path packagedFile(const std::filesystem::path& library, const std::filesystem::path& stick,
                                   const std::filesystem::path& name);
} // namespace app
