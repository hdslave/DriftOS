// RETRIGGER SPEED in the projects of importers before 18 (kStockRetrigImporterVersion). They took the stock file's
// fraction of a beat for one of a step, so the project plays its retriggers four times too fast. The file is still in the
// bundle (source/original.prj): it says which speeds were read from it, and what they are.
#pragma once

#include "services/store/Bundle.h"

#include <filesystem>

namespace services::interop::sp16
{
// After store::openBundle. Gives each speed that is still as it was read from the file in `bundle` the one that this
// importer reads there, on the tracks and in the step locks. Scenes, patterns and tracks that were copied or swapped since
// are known by their steps and samples. What was made here stays: a speed set by hand, the retriggers on a track that has
// none in the file, and every speed of a project that came with DriftOS settings. What cannot be told from that stays too:
// the lock of a step that was moved, a MIDI track put elsewhere, a track's settings pasted without its steps. A scene that
// was not read whole waits for an open that can. Nothing is written: `opened.migrated` has the changed chunks for the next
// save. Returns how many speeds changed.
int correctRetrigSpeeds(store::OpenedProject& opened, const std::filesystem::path& bundle);
} // namespace services::interop::sp16
