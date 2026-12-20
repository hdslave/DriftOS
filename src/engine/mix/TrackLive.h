// What every track's VOLUME, PAN, SEND and PITCH are heard at now, for the GUI's live marks (the HOME / TRACK MENU
// docks, PLAYBACK, the MIXER and OUTPUT SETTING strips): the stored value, a step's lock over it, then the
// modulation (LFO, ENV, AT, the touch strip, motion lanes), as the mixer and the voices apply them. A bit per track
// says where that differs from the stored value. The engine fills it once per period (publishFeed): 16 tracks, a
// few integer and float operations each.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <type_traits>

namespace engine::sources
{
class SourceBank;
}

namespace engine::mix
{
class Mixer;

struct TrackLive
{
    std::array<std::uint8_t, base::kTracks> volume {}, send {}; // 0–127
    std::array<std::int8_t, base::kTracks> pan {};              // −64…+64
    std::array<float, base::kTracks> pitch {};                  // semitones (the playback.pitch unit)
    std::uint16_t movedVolume = 0, movedPan = 0, movedSend = 0, movedPitch = 0; // bit t: differs from the stored
    friend bool operator== (const TrackLive&, const TrackLive&) = default;
};
static_assert(std::is_trivially_copyable_v<TrackLive>);

// A retained snapshot can keep the previous strip levels until the mixer next changes them.
void publishTrackLive(const Mixer&, const sources::SourceBank&, TrackLive&, bool refreshLevels = true) noexcept;
} // namespace engine::mix
