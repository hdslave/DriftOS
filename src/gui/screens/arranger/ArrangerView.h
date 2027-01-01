// What ARRANGER shows of the arrangement (v1 read the project's sections, core::arrangement::liveSongStatus() and the
// screen's clipboard): view name "arranger"; null = an empty arrangement (END OF ARRANGEMENT only), not playing.
#pragma once

#include <cstdint>
#include <span>

namespace gui::screens
{
struct ArrangerRow
{
    int scene = 0, pattern = 0; // 0-based
    int repeats = 1;
    float bpm = 0;              // fixed tempo of the row; < 20 = "--" (the tempo in force, ARR-002)
    long length16 = 16;         // repeats × the pattern's length, in 16th steps
};
struct ArrangerView
{
    std::span<const ArrangerRow> rows {};
    int playing = -1;           // the row the song plays (−1 = none, or it was deleted while it plays)
    int remaining = 0;          // passes left on that row, the current one included (0 = the song does not play)
    int repeats = 1;            // of its REPEAT as the engine has it: a turned knob reaches it a moment later
    bool clipboardHasRow = false;
    std::uint64_t changes = 0, copyNumber = 0; // reject an answer to a question about an older edit or copy
};
} // namespace gui::screens
