// TRACK NAME (freesp16): the view "track.name" the app provides — renames a track (text, which a UiCommand cannot
// carry; one undo step, domain::scenes::renameTrack). The names themselves come with the UI state (TrackSummary).
#pragma once

#include <functional>
#include <string_view>

namespace gui::screens
{
inline constexpr std::string_view kTrackNameView = "track.name";
inline constexpr int kTrackNameMax = 16; // = domain::scenes::kMaxTrackName (UTF-8 code points)

struct TrackNameView
{
    std::function<void(int scene0, int track0, std::string_view name)> setName; // empty = the sample's name again
};
} // namespace gui::screens
