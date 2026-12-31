// The files that an SFZ instrument needs beside itself: the samples of its regions, and the parts that it includes. An SFZ
// names them from its own folder, with a `default_path` before them, macros in them, and "../" to a folder beside it. They
// are found as the Palette plug-in finds them, which plays them (domain/PluginFiles.h copies them into a project).
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace services::library
{
// Each one once, as a path from the folder of `sfz` ("Piano/A4.wav", "../Shared/A4.wav"), whether or not it is there. Each
// folder that a path goes through has to be there, also Piano in "Piano/../Shared/A4.wav". Not those that the instrument
// may not have: only a file below its own folder, or in the same Samples folder, is.
std::vector<std::string> sfzFiles(const std::filesystem::path& sfz);
} // namespace services::library
