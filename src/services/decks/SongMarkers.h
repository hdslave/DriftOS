// Source frames on the final automatic grid. The DJ's cue edits live separately.
#pragma once

#include <cstdint>

namespace services::decks
{
struct SongMarkers
{
    std::int64_t first = -1; // first audible downbeat
    std::int64_t full = -1;  // sustained beat after the intro, if distinct
    friend bool operator== (const SongMarkers&, const SongMarkers&) = default;
};
} // namespace services::decks
