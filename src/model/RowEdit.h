// One edit of the arrangement's list of rows: what stood at `from` stands at `to` now. The commands report it
// (domain/Arrangement.h → edit::ChangeSet; CLEAR, which replaces the whole list, reports none) and the engine's plan
// carries it (engine/seq/ArrangementPlan.h), so a song that plays goes on with its row and not with the row now at its
// place. Not stored.
#pragma once

#include <cstdint>

namespace model
{
struct RowEdit
{
    int from = -1, to = -1;     // 0-based; from −1 = a row was inserted, to −1 = it was deleted
    std::uint32_t deletion = 0; // the number of a deletion; UNDO inserts the row with it again (0 = a new row)
    friend bool operator== (const RowEdit&, const RowEdit&) = default;
};
} // namespace model
