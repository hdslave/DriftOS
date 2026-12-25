#include "app/WaveTables.h"

#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/voice/wave/WaveTable.h"
#include "services/library/TrackSamples.h"
#include "services/library/Workers.h"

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

WaveTables::Table WaveTables::find(const Key& key)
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

void WaveTables::frame(const edit::CommandBus& bus)
{
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto i = static_cast<std::size_t>(s);
        const auto& sc = bus.project().scenes[i];
        if (gates_[i].due({bus.sceneRevisions()[i].scene}))
            waveTracks_[i] = domain::wave::tracksOf(sc);
        const std::uint16_t tracks = waveTracks_[i];
        if (tracks == 0 && settled_[i])
            continue;
        settled_[i] = tracks == 0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& slot = slots_[static_cast<std::size_t>(s * base::kTracks + t)];
            const bool wave = (tracks >> t & 1u) != 0;
            const auto* buffer = wave ? samples_.current(base::SceneIndex(s), base::TrackIndex(t)) : nullptr;
            const Key want = buffer != nullptr // most tracks play no WAVE
                                 ? domain::wave::sourceOf(sc.tracks[static_cast<std::size_t>(t)].playback, buffer)
                                 : Key {};
            if (slot.busy || (slot.valid && slot.sent == want))
            {
                settled_[i] = settled_[i] && ! slot.busy;
                continue;
            }
            settled_[i] = false; // looked at again: an install can fail while the queue is full
            if (want.buffer == nullptr) // no WAVE (or no sample): no table
            {
                install(s, t, {}, want);
                continue;
            }
            if (auto shared = find(want))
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
