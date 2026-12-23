#include "domain/WaveSource.h"

#include "base/Limits.h"
#include "dsp/SampleBuffer.h"
#include "engine/voice/wave/WaveTable.h"
#include "model/PlaybackGrid.h"
#include "model/Scene.h"

#include <algorithm>
#include <cmath>

namespace domain::wave
{
namespace
{
bool isWave(double v) noexcept { return std::lround(v) == static_cast<long>(model::StretchMode::Wave); }
} // namespace

std::uint16_t tracksOf(const model::Scene& scene) noexcept
{
    std::uint16_t m = 0;
    for (const auto& pat : scene.patterns)
        for (const auto& l : pat.locks)
            if (l.slot == model::LockSlot::Stretch && l.track < base::kTracks && isWave(l.value))
                m = static_cast<std::uint16_t>(m | 1u << l.track);
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        if (track.playback.stretch == model::StretchMode::Wave)
            m = static_cast<std::uint16_t>(m | 1u << t);
        for (const auto& lane : track.motion)
            if (lane.param == "playback.stretch" &&
                std::any_of(lane.points.begin(), lane.points.end(), [](const auto& p) { return isWave(p.value); }))
                m = static_cast<std::uint16_t>(m | 1u << t);
    }
    return m;
}

Source sourceOf(const model::Playback& playback, const dsp::SampleBuffer* buffer) noexcept
{
    if (buffer == nullptr)
        return {};
    const auto r = model::playback::clampRegion(
        {std::max<std::int64_t>(0, playback.start), 0,
         playback.length > 0 ? playback.length : model::playback::kWholeSample},
        buffer->frames);
    namespace ew = engine::voice::wave;
    return {buffer, buffer->contentId, buffer->frames, r.start, r.length,
            ew::clampKnob(ew::FrameSize, playback.wave[ew::FrameSize])};
}
} // namespace domain::wave
