#include "engine/mix/TrackLive.h"

#include "engine/mix/Mixer.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/PlaybackParams.h"

#include <cmath>

namespace engine::mix
{
void publishTrackLive(const Mixer& mixer, const sources::SourceBank& sources, TrackLive& out, bool refreshLevels) noexcept
{
    if (refreshLevels)
    {
        out.movedVolume = out.movedPan = out.movedSend = 0;
        for (int t = 0; t < base::kPlaybackTracks; ++t)
        {
            const auto i = static_cast<std::size_t>(t);
            const auto bit = static_cast<std::uint16_t>(1u << t);
            const auto heard = mixer.levels(t);
            const auto& stored = mixer.strip(mixer.scene(), t);
            out.volume[i] = heard.volume;
            out.pan[i] = heard.pan;
            out.send[i] = heard.send;
            out.movedVolume |= heard.volume != stored.volume ? bit : 0;
            out.movedPan |= heard.pan != stored.pan ? bit : 0;
            out.movedSend |= heard.send != stored.send ? bit : 0;
        }
    }
    out.movedPitch = 0;
    for (int t = 0; t < base::kPlaybackTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        const auto bit = static_cast<std::uint16_t>(1u << t);
        const auto& s = sources.sample(t);
        const float cents = s.heardPitchCents();
        out.pitch[i] = cents / voice::kPitchCentsPerUnit;
        out.movedPitch |= std::fabs(cents - s.storedPitchCents()) > 0.05f ? bit : 0;
    }
}
} // namespace engine::mix
