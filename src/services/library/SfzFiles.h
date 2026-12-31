// The files that an SFZ instrument needs beside itself: the samples of its regions, and the parts that it includes. An SFZ
// names them from its own folder, with a `default_path` before them, macros in them, and "../" to a folder beside it. They
// are found as the Palette plug-in finds them, which plays them (domain/PluginFiles.h copies them into a project): one that
// is not where the instrument says is looked for by the last parts of its path, since kits get moved, and some name their
// samples by a folder on the computer they were made on. A path can go into a folder and out of it again ("x/../a.wav"). It
// is followed without that folder too, since a project has only the folders that something is in.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace services::library
{
// Each one once, as a path from the folder of `sfz` ("Piano/A4.wav", "../Shared/A4.wav"). One that is nowhere is where the
// instrument says, or has only its own name when it may have nothing there. (Only a file below its own folder, or in the same
// Samples folder, is the instrument's.)
// `other`: another copy of it, whose folder may have what that of `sfz` lacks.
std::vector<std::string> sfzFiles(const std::filesystem::path& sfz, const std::filesystem::path& other = {});
} // namespace services::library
