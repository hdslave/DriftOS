// Per-(scene, track) sample slots over the pool (TrackSamples.h).
#include "services/library/TrackSamples.h"

#include "services/library/Decoder.h"

#include <cmath>
#include <utility>

namespace services::library
{
namespace fs = std::filesystem;
using base::Result;
using base::SceneIndex;
using base::TrackIndex;

namespace
{
bool sameRate(double a, double b) noexcept { return std::fabs(a - b) < 1e-6; }
} // namespace

std::string contentOf(std::string_view sampleId)
{
    return sampleId.starts_with("sha256:") ? std::string(sampleId.substr(0, sampleId.find('#'))) : std::string {};
}

TrackSamples::TrackSamples(SamplePool& pool, SampleRoots roots) : pool_(pool), roots_(std::move(roots))
{
    for (std::size_t i = 0; i < slotOf_.size(); ++i)
        slotOf_[i] = laneOf_[i] = i;
}

void TrackSamples::exchange(SceneIndex s, TrackIndex a, TrackIndex b) noexcept
{
    if (! s.valid() || ! a.valid() || ! b.valid() || a == b)
        return;
    const auto la = static_cast<std::size_t>(index(s, a)), lb = static_cast<std::size_t>(index(s, b));
    std::swap(slotOf_[la], slotOf_[lb]);
    laneOf_[slotOf_[la]] = la;
    laneOf_[slotOf_[lb]] = lb;
}

TrackSamples::~TrackSamples()
{
    *alive_ = false;
    for (auto& sl : slots_)
        if (sl.request != 0)
            pool_.cancel(std::exchange(sl.request, 0));
}

void TrackSamples::load(SceneIndex s, TrackIndex t, std::string_view modelPath, double engineRate, Done done)
{
    const auto file = resolveSamplePath(modelPath, roots_);
    start(s, t, std::string(modelPath), file ? *file : fs::path(), engineRate, false, std::move(done));
}

void TrackSamples::loadFile(SceneIndex s, TrackIndex t, const fs::path& file, double engineRate, Done done)
{
    start(s, t, modelPathOf(file, roots_), file, engineRate, true, std::move(done));
}

void TrackSamples::sync(const model::Project& project, SceneIndex s, TrackIndex t, double engineRate, Done done)
{
    if (! s.valid() || ! t.valid())
        return;
    const auto& track =
        project.scenes[static_cast<std::size_t>(s.value())].tracks[static_cast<std::size_t>(t.value())];
    if (track.isFrozen())
    {
        const auto& audio = track.plugin.frozen->audio;
        const auto file = audio.file ? fs::path(*audio.file) : fs::path{};
        const Slot& sl = slot(s, t);
        if (sl.request ? sl.pending == audio.id && sl.pendingFile == file : sl.path == audio.id && sl.file == file)
            return;
        start(s, t, audio.id, file, engineRate, false, std::move(done));
        return;
    }
    const std::string& id = track.playback.sample;
    if (id.empty() || track.type != model::TrackType::Sample) // only SAMPLE tracks play a sample
    {
        const Slot& sl = slot(s, t);
        if (keepsFileLoad(sl, {}))
            return;
        if (sl.buffer || sl.request != 0 || ! sl.path.empty())
            clear(s, t);
        return;
    }
    const model::SampleRef* ref = project.sample(id);
    const std::string& wanted = ref != nullptr ? ref->path : id;
    const Slot& sl = slot(s, t);
    if (keepsFileLoad(sl, wanted))
        return;
    auto file = ref != nullptr ? resolveSamplePath(ref->path, roots_).value_or(fs::path {}) : fs::path {};
    const auto content = ref != nullptr ? contentOf(ref->id) : std::string {};
    // Another project, or an undo, can have another recording at the same place.
    const auto& held = sl.request != 0 ? sl.pendingContent : sl.content;
    const bool other = ! content.empty() && ! held.empty() && held != content;
    if (! other &&
        (sl.request != 0 ? (sl.pending == wanted && sl.pendingFile == file && sameRate(sl.pendingRate, engineRate))
                         : (sl.path == wanted && sl.file == file && sameRate(sl.rate, engineRate))))
        return;
    const bool compare = other || (! content.empty() && verify && verify(*ref));
    start(s, t, wanted, std::move(file), engineRate, false, std::move(done), content, compare);
}

// The project's own recording can be back: the file is not the one that was loaded.
bool TrackSamples::replaced(const Slot& sl) const
{
    const auto was = pool_.stamp(sl.file, sl.rate, sl.buffer.get()), now = FileStamp::of(sl.file);
    return now && ! (was && was->same(*now));
}

int TrackSamples::retryFailed(const model::Project& project, double engineRate, Done done)
{
    int n = 0;
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
        {
            Slot& sl = slot(s, t);
            if (sl.request != 0 || ! (sl.different ? replaced(sl) : ! sl.error.empty() && ! sl.buffer))
                continue;
            sl.path.clear(); // not "the path it already holds": sync starts the load again
            sync(project, s, t, engineRate, done);
            ++n;
        }
    return n;
}

void TrackSamples::retryBundleLoads(const model::Project& project, double engineRate)
{
    ++bundleEpoch_;
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
        {
            Slot& sl = slot(s, t);
            if (sl.request != 0 || sl.error.empty() || ! sl.path.starts_with("$Bundle/"))
                continue;
            sl.path.clear();
            sync(project, s, t, engineRate);
        }
}

void TrackSamples::syncAll(const model::Project& project, double engineRate, Done done)
{
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
            sync(project, s, t, engineRate, done);
}

void TrackSamples::start(SceneIndex s, TrackIndex t, std::string modelPath, fs::path file, double engineRate,
                         bool needContentId, Done done, std::string content, bool compare)
{
    if (! s.valid() || ! t.valid())
        return;
    Slot& sl = slot(s, t);
    // What the model names while a loadFile decodes: what the slot held, or was loading for the model, before it.
    std::string replaces = needContentId ? (sl.request == 0 ? sl.path : (sl.fileLoad ? sl.replaces : sl.pending))
                                         : std::string {};
    if (sl.request != 0)
    {
        ++sl.generation; // the superseded load's done (Cancelled, delivered inside cancel()) is ignored
        pool_.cancel(std::exchange(sl.request, 0));
    }
    const std::uint64_t generation = ++sl.generation;
    sl.pending = std::move(modelPath);
    sl.pendingContent = std::move(content);
    sl.pendingFile = file;
    sl.replaces = std::move(replaces);
    sl.fileLoad = needContentId; // only loadFile hashes the file
    sl.pendingRate = engineRate;
    std::weak_ptr<bool> alive = alive_;
    const std::size_t at = slotOf_[static_cast<std::size_t>(index(s, t))];
    // An unresolvable path goes through the pool too (an empty path is never a file): the error then arrives on the
    // message thread like every other result.
    sl.request = pool_.request(
        {std::move(file), engineRate, needContentId || compare, true},
        [this, alive, at, generation, epoch = bundleEpoch_, needContentId, compare,
         done = std::move(done)](Result<SampleHandle> r, const LoadInfo& info)
        {
            if (alive.expired())
                return;
            // The slot's lane now (an exchange may have moved it since the load started).
            const auto lane = static_cast<int>(laneOf_[at]);
            const SceneIndex scene {lane / base::kTracks};
            const TrackIndex track {lane % base::kTracks};
            Slot& x = slots_[at];
            if (x.generation != generation)
                return; // superseded, cancelled or cleared
            x.request = 0;
            if (! r && epoch != bundleEpoch_ && x.pending.starts_with("$Bundle/"))
            {
                auto retryFile = resolveSamplePath(x.pending, roots_).value_or(fs::path {});
                start(scene, track, std::move(x.pending), std::move(retryFile), x.pendingRate, needContentId, done,
                      std::move(x.pendingContent), compare);
                return;
            }
            x.path = std::move(x.pending);
            x.file = std::move(x.pendingFile);
            x.rate = x.pendingRate;
            if (! r)
            {
                base::Error e = r.error();
                if (info.file.empty())
                    e = {SamplePool::kNotFound, x.path};
                fail(scene, track, e, info, done);
                return;
            }
            x.error.clear();
            x.different = compare && ! info.contentId.empty() && info.contentId != x.pendingContent;
            x.content = needContentId ? info.contentId : std::move(x.pendingContent);
            if (x.different && onDifferent)
                onDifferent(x.file.stem().string());
            install(scene, track, r.value());
            if (done)
                done(scene, track, std::move(r), info);
        });
}

void TrackSamples::fail(SceneIndex s, TrackIndex t, const base::Error& e, const LoadInfo& info, const Done& done)
{
    slot(s, t).error = e.message;
    install(s, t, {});
    if (done)
        done(s, t, e, info);
}

void TrackSamples::install(SceneIndex s, TrackIndex t, SampleHandle buffer)
{
    Slot& sl = slot(s, t);
    const auto tempo = buffer ? pool_.tempo(sl.file, sl.rate) : SidecarTempo {};
    if (sl.buffer == buffer && sl.tempo == tempo)
        return;
    sl.buffer = std::move(buffer);
    sl.tempo = tempo;
    if (onInstalled)
        onInstalled(s, t, sl.buffer.get());
}

void TrackSamples::cancel(SceneIndex s, TrackIndex t)
{
    if (! s.valid() || ! t.valid())
        return;
    Slot& sl = slot(s, t);
    if (sl.request == 0)
        return;
    ++sl.generation;
    sl.pending.clear();
    sl.pendingFile.clear();
    pool_.cancel(std::exchange(sl.request, 0));
}

void TrackSamples::clear(SceneIndex s, TrackIndex t)
{
    if (! s.valid() || ! t.valid())
        return;
    cancel(s, t);
    Slot& sl = slot(s, t);
    ++sl.generation;
    sl.path.clear();
    sl.file.clear();
    sl.error.clear();
    sl.content.clear();
    sl.rate = 0;
    install(s, t, {});
}

void TrackSamples::clearAll()
{
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
            clear(s, t);
}

void TrackSamples::moved(const fs::path& source, const fs::path& target)
{
    pool_.moved(source, target);
    const auto path = modelPathOf(target, roots_);
    for (auto& sl : slots_)
        if (sl.buffer && sl.file == source)
        {
            if (sl.fileLoad && sl.replaces == sl.path)
                sl.replaces = path;
            sl.path = path;
            sl.file = target;
        }
}

void TrackSamples::saved(SampleRoots roots, const model::Project& project, const SavedPaths& paths)
{
    setRoots(std::move(roots));
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
        {
            Slot& sl = slot(s, t);
            const auto& track =
                project.scenes[static_cast<std::size_t>(s.value())].tracks[static_cast<std::size_t>(t.value())];
            const auto& id = track.playback.sample;
            const bool plays = track.type == model::TrackType::Sample && ! track.isFrozen();
            if (plays && sl.request != 0 && sl.fileLoad) // what the model names meanwhile, whether the slot has it or not
                if (const auto now = paths.find({id, sl.replaces}); now != paths.end())
                    sl.replaces = now->second;
            if (! sl.buffer || sl.different)
                continue;
            const auto to = plays && holds(s, t, id) ? paths.find({id, sl.path}) : paths.end();
            if (to == paths.end() && ! sl.path.starts_with("$Bundle/"))
                continue;
            const auto path = to != paths.end() ? to->second : sl.path;
            const auto file = resolveSamplePath(path, roots_);
            if (! file)
                continue;
            pool_.copied(sl.file, *file);
            sl.path = path;
            sl.file = *file;
        }
}

void TrackSamples::replace(const dsp::SampleBuffer* oldBuffer, const dsp::SampleBuffer* newBuffer)
{
    if (oldBuffer == nullptr || oldBuffer == newBuffer)
        return;
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
            if (slot(s, t).buffer.get() == oldBuffer)
            {
                slot(s, t).content.clear();
                install(s, t, SampleHandle::retain(newBuffer));
            }
}

float TrackSamples::progress(SceneIndex s, TrackIndex t) const
{
    const Slot& sl = slot(s, t);
    return sl.request != 0 ? pool_.progress(sl.request) : 1.0f;
}

model::SampleRef TrackSamples::refFor(const fs::path& file, const LoadInfo& info, const model::Project* project) const
{
    model::SampleRef ref;
    ref.id = info.contentId;
    ref.path = modelPathOf(file, roots_);
    if (project != nullptr && ! ref.id.empty())
    {
        int copy = 1;
        while (const auto* existing = project->sample(ref.id))
        {
            const auto* before = placeBefore ? placeBefore(*existing) : nullptr;
            if (before != nullptr && *before == ref.path)
                ref.path = existing->path;
            if (existing->path == ref.path)
                break;
            ref.id = info.contentId + "#" + std::to_string(++copy);
        }
    }
    ref.name = file.stem().string();
    return ref;
}
} // namespace services::library
