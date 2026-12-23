// The one folder the stick ZIP installs, at the root of the stick beside `driftos` and `autoexec.bin`. Dragging a new
// ZIP onto a stick can replace this whole folder (Finder's Replace deletes the old one), so nothing a user makes, edits
// or adds may live in it: DriftOS only reads it. tools/stick-package.py refuses a ZIP with any other folder.
#pragma once

#include <string_view>

namespace base
{
inline constexpr std::string_view kPackageFolder = "driftos-system";
} // namespace base
