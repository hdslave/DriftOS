// The data folders that DriftOS had on the stick before the one it uses now. DriftOS's own launcher moves an older one
// to data/ (boot/README.md); any other launcher just binds data/ and starts DriftOS in it. So what the user made is read
// where it is (Document::projectFolders, SampleRoots::olderLibraries), and the first start in a new folder takes over
// what DriftOS writes in one place only: the settings, the user's own lists and the recovery copies.
#pragma once

#include "base/Result.h"

#include <string>
#include <vector>

namespace platform::shared
{
// The older data folders of the program `id` on `stick` that are there, the newest first. `data`, the folder in use,
// is left out, also under another path (a bind mount).
std::vector<std::string> olderDataFolders(const std::string& stick, const std::string& id, const std::string& data);

// Copies the settings, the lists and the recovery copies into `data` when nothing was saved in it yet, from the first of
// `older` that was in use. The older folder is only read. `data` gets everything at once, by one rename at the end: a
// stick pulled before that leaves it new, and the next start copies again. Returns the folder it took them from, "" when
// there was nothing to do. Call it before anything reads or writes `data`.
base::Result<std::string> takeOverData(const std::string& data, const std::vector<std::string>& older);
} // namespace platform::shared
