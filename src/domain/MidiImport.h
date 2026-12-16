// Import a Standard MIDI File into one track using the project's existing pattern sizes.
#pragma once

#include "base/Limits.h"
#include "base/Result.h"

#include <cstddef>
#include <span>

namespace edit
{
class CommandBus;
}

namespace domain
{
struct MidiImportStats
{
    int patterns = 0;
    int steps = 0;
    int notes = 0;
    int dropped = 0;
};

// Model edits are atomic and undoable. Only the destination track in the touched
// patterns is replaced. Scene, pattern and track indices are zero-based.
// maxSteps: BAR MODE's longest pattern (model/BarMode.h); a pattern takes the steps it plays.
base::Result<MidiImportStats> importMidiFile(edit::CommandBus&, std::span<const std::byte>, int scene, int pattern, int track,
                                             int maxSteps = base::kStepsPerPattern);
} // namespace domain
