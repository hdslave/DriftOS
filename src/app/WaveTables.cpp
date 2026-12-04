#include "app/WaveTables.h"

#include "base/Limits.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/voice/wave/WaveTable.h"
#include "model/PlaybackGrid.h"
#include "services/library/TrackSamples.h"
#include "services/library/Workers.h"

#include <algorithm>
#include <cmath>

namespace app
{
namespace wave = engine::voice::wave;

namespace
{
// One build: the buffer is retained for the job's life (released when the job goes, run or dropped).
struct Job
{
    const dsp::SampleBuffer* buffer = nullptr;
    std::int64_t start = 0, length = 0;
    int size = 0;
    std::shared_ptr<const wave::WaveTable> result;

    Job(const dsp::SampleBuffer* b, std::int64_t s, std::int64_t l, int z) : buffer(b), start(s), length(l), size(z)
    {
        dsp::retain(buffer);
    }
    ~Job() { dsp::release(buffer); }
    Job(const Job&) = delete;
    Job& operator= (const Job&) = delete;
};
} // namespace

WaveTables::WaveTables(services::library::Workers& workers, const services::library::TrackSamples& samples,
                       engine::bridge::EngineBridge& bridge)
    : workers_(workers), samples_(samples), bridge_(bridge),
      slots_(static_cast<std::size_t>(base::kScenes * base::kTracks))
{
}

WaveTables::~WaveTables() = default; // alive_ goes: completions still queued find it expired

WaveTables::Table WaveTables::cached(const Key& key)
{
    std::erase_if(cache_, [](const auto& e) { return e.second.expired(); });
    for (const auto& [k, table] : cache_)
        if (k == key)
            return table.lock();
    return {};
}

bool WaveTables::install(int scene, int track, const Table& table, const Key& key)
{
    auto& slot = slots_[static_cast<std::size_t>(scene * base::kTracks + track)];
    auto ref = table ? std::make_unique<wave::WaveTableRef>(wave::WaveTableRef {table})
                     : std::unique_ptr<wave::WaveTableRef> {};
    slot.valid = bridge_.install(engine::bridge::InstallKind::WaveTable, scene, track, std::move(ref));
    slot.sent = key;
    return slot.valid;
}

namespace
{
bool isWave(double v) noexcept { return std::lround(v) == static_cast<long>(model::StretchMode::Wave); }

// The tracks of a scene that a step lock or a recorded lane of TIME STRETCH plays as WAVE (their notes need the table
// as much as a track set to WAVE does).
std::uint16_t lockedToWave(const model::Scene& sc) noexcept
{
    std::uint16_t m = 0;
    for (const auto& pat : sc.patterns)
        for (const auto& l : pat.locks)
            if (l.slot == model::LockSlot::Stretch && l.track < base::kTracks && isWave(l.value))
                m = static_cast<std::uint16_t>(m | 1u << l.track);
    for (int t = 0; t < base::kTracks; ++t)
        for (const auto& lane : sc.tracks[static_cast<std::size_t>(t)].motion)
            if (lane.param == "playback.stretch" &&
                std::any_of(lane.points.begin(), lane.points.end(), [](const auto& p) { return isWave(p.value); }))
                m = static_cast<std::uint16_t>(m | 1u << t);
    return m;
}
} // namespace

void WaveTables::frame(const model::Project& project)
{
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto& sc = project.scenes[static_cast<std::size_t>(s)];
        const std::uint16_t locked = lockedToWave(sc);
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& slot = slots_[static_cast<std::size_t>(s * base::kTracks + t)];
            const auto& track = sc.tracks[static_cast<std::size_t>(t)];
            const bool wave = track.playback.stretch == model::StretchMode::Wave || (locked >> t & 1u) != 0;
            const auto* buffer = wave ? samples_.current(base::SceneIndex(s), base::TrackIndex(t)) : nullptr;
            Key want {};
            if (buffer != nullptr)
            {
                const auto r = model::playback::clampRegion(
                    {std::max<std::int64_t>(0, track.playback.start), 0,
                     track.playback.length > 0 ? track.playback.length : model::playback::kWholeSample},
                    buffer->frames);
                want = {buffer, buffer->contentId, buffer->frames, r.start, r.length,
                        wave::clampKnob(wave::FrameSize, track.playback.wave[wave::FrameSize])};
            }
            if (slot.busy || (slot.valid && slot.sent == want))
                continue;
            if (want.buffer == nullptr) // no WAVE (or no sample): no table
            {
                install(s, t, {}, want);
                continue;
            }
            if (auto shared = cached(want))
            {
                install(s, t, shared, want);
                continue;
            }
            slot.busy = true;
            ++building_;
            auto job = std::make_shared<Job>(buffer, want.start, want.length, want.size);
            workers_.run([job] { job->result = wave::build(job->buffer, job->start, job->length, job->size); },
                         [this, alive = std::weak_ptr<bool>(alive_), job, s, t, want]
                         {
                             if (alive.expired())
                                 return;
                             --building_;
                             slots_[static_cast<std::size_t>(s * base::kTracks + t)].busy = false;
                             if (job->result)
                                 cache_.emplace_back(want, job->result);
                             install(s, t, job->result, want); // the next frame builds again if the track moved on
                         });
        }
    }
}
} // namespace app
