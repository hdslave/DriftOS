// What the screens know about a track's loaded sample (v1 ui/screens/playback/SampleViews.h): its overview pyramid (the
// waveform widgets), length, rate and name — view "samples" (SampleViews, one per track). The app fills it from the
// library's pool and the model's sample references; null or an empty entry = the track reads as empty (editor and
// thumbnails drawn empty, PLAYBACK columns 2–4 still editable). A view that draws a stereo sample's channels apart
// asks for one track's (command samples.channels, a = track + 1, 0 = none): `channels` then holds its L and R
// pyramids once a worker has built them.
#pragma once

#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/widgets/WaveformEditor.h"

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
struct SampleView
{
    const WaveOverview* overview = nullptr;
    std::int64_t frames = 0;
    double sampleRate = 44100;
    std::string_view name {};
    double resampleRate = 1.0; // tempo ratio for the 2000 pad graph
    std::array<const WaveOverview*, 2> channels {}; // L, R apart (samples.channels' track, stereo, built); else null
    bool empty() const noexcept { return overview == nullptr || frames <= 0; }
};

struct SampleViews
{
    std::array<SampleView, base::kTracks> tracks {};
    int auditionTrack = 0; // 1–16: whose sample the last audition plays (wave.audition, wave.loop); 0 = none, or the
                           // track has another sample by now
    bool auditionLoop = false;
};

// The sample of track t (1–16); an empty view when none is known.
inline SampleView sampleOf(const ScreenHost& host, int track) noexcept
{
    const auto* v = host.viewAs<SampleViews>("samples");
    return v == nullptr ? SampleView {} : v->tracks[static_cast<std::size_t>((track - 1) & (base::kTracks - 1))];
}
// The frame of track t's sample the audition plays now, −1 = none.
inline std::int64_t auditionFrame(const ScreenHost& host, int track) noexcept
{
    const auto at = host.feeds().auditionFrame();
    if (at < 0) // most frames: the view is not filled for it
        return -1;
    const auto* v = host.viewAs<SampleViews>("samples");
    return v != nullptr && v->auditionTrack == track ? at : -1;
}
} // namespace gui::screens
