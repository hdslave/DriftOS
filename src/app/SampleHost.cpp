#include "app/SampleHost.h"

#include "app/EngineHost.h"
#include "base/Limits.h"
#include "base/Log.h"
#include "base/StickFolders.h"
#include "domain/SliceEdits.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/voice/PreviewVoice.h"
#include "engine/voice/stretch/StretchMode.h"

#include <algorithm>
#include <utility>

namespace app
{
namespace lib = services::library;
namespace stick = base::stick;

SampleHost::SampleHost(const base::threads::ThreadMap& threads, std::filesystem::path library,
                       std::function<std::filesystem::path()> bundle, std::filesystem::path bootUsbRoot,
                       std::vector<std::filesystem::path> olderLibraries, std::shared_ptr<const SavePlace> place)
    : library_(std::move(library)), bootUsbRoot_(std::move(bootUsbRoot)),
      place_(place ? std::move(place) : std::make_shared<const SavePlace>(bootUsbRoot_)), bundle_(std::move(bundle)),
      threadMap_(threads),
      sliceSettings_(static_cast<std::size_t>(base::kScenes * base::kTracks)),
      slicesSent_(static_cast<std::size_t>(base::kScenes * base::kTracks)),
      slicesValid_(static_cast<std::size_t>(base::kScenes * base::kTracks), false)
{
    // Stock package conversion keeps large interchange structures on the stack. Reserve the usual desktop
    // thread stack for this pool so export can run here without consuming the UI thread's stack.
    auto libraryThreads = threads;
    auto& worker = libraryThreads[base::threads::Role::Worker];
    constexpr std::size_t projectStackBytes = 8U * 1024U * 1024U;
    worker.stackBytes = std::max(worker.stackBytes, projectStackBytes);
    workers_ = std::make_unique<lib::Workers>(libraryThreads);
    pool_ = std::make_unique<lib::SamplePool>(*workers_);
    browser_ = std::make_unique<lib::SampleLibrary>(*workers_);
    followPlace();
    if (! library_.empty())
        if (auto r = browser_->setRoot(library_, ! bootUsbRoot_.empty(), std::move(olderLibraries)); ! r)
            APP_LOG_WARN("samples", "library %s: %s", library_.string().c_str(), r.error().message.c_str());
    if (! bootUsbRoot_.empty())
    {
        std::error_code ec;
        for (const auto folder : {stick::kData, stick::kDataOld})
            if (const auto data = bootUsbRoot_ / folder / library_.filename();
                stickLibrary_.empty() && std::filesystem::equivalent(data, library_, ec) && data != library_)
                stickLibrary_ = data;
        addOwnLocations();
    }
    auto roots = browser_->roots();
    roots.library = library_;
    tracks_ = std::make_unique<lib::TrackSamples>(*pool_, std::move(roots));
    // A project that is not on the stick can meet another stick, whose takes have the same names. One that was never
    // saved is kept where DriftOS was started from.
    tracks_->verify = [this](const std::string& path)
    {
        if (bootUsbRoot_.empty() || ! stick::ofStick(path))
            return false;
        const auto& project = tracks_->roots().bundle;
        if (project.empty())
            return place_->startedInside();
        const auto below = project.lexically_relative(place_->stickRoot());
        return below.empty() || *below.begin() == "..";
    };
    tracks_->onVerified = [this](const model::SampleRef& ref, const std::string& name, bool same)
    {
        if (same)
            differentRefs_.erase({ref.path, ref.id});
        else
        {
            differentRefs_.emplace(ref.path, ref.id);
            different_.insert(name);
        }
    };
    pool_->onReplaced = [t = tracks_.get()](const dsp::SampleBuffer* o, const dsp::SampleBuffer* n)
    { t->replace(o, n); };
    preview_ = std::make_unique<lib::PreviewService>(*pool_, *workers_, base::kEngineRate);
}

// An alias keeps its folder for good, so the references of every earlier version still resolve: $Lib is the data
// directory, $Ext:DriftOSBootSamples the stick's own Samples folder. The stick's are the stick's and the internal
// storage's are its own whichever of the two DriftOS was started from, so a project finds its samples from both. Neither
// stands in for the other: takes are numbered in each, so the same name there is another recording. BROWSE shows those
// that exist.
void SampleHost::addOwnLocations()
{
    const auto usb = place_->stickRoot();
    browser_->addLocation({"$Ext:DriftOSSamples", stick::player(usb, stick::kSamples), "USB SAMPLES", false, false});
    browser_->addLocation({"$Ext:DriftOSRenders", stick::player(usb, stick::kRenders), "USB RENDERS", false, false});
    browser_->addLocation(
        {"$Ext:DriftOSBootSamples", stick::listed(usb, stick::kSamples), "OLDER USB SAMPLES", false, false});
    if (! place_->offered())
        return;
    const auto& inside = place_->inside();
    browser_->addLocation(
        {"$Ext:DriftOSInternalSamples", stick::player(inside, stick::kSamples), "INTERNAL SAMPLES", false, false});
    browser_->addLocation(
        {"$Ext:DriftOSInternalRenders", stick::player(inside, stick::kRenders), "INTERNAL RENDERS", false, false});
    browser_->addLocation({"$Ext:DriftOSInternalOlder", stick::listed(inside, stick::kSamples), "OLDER INTERNAL SAMPLES",
                           false, false}); // Document::samplesOfInsideStart
}

void SampleHost::followPlace()
{
    if (bootUsbRoot_.empty())
    {
        samplesFolder_ = library_.empty() ? library_ : library_ / stick::kSamples;
        rendersFolder_ = library_.empty() ? library_ : library_ / stick::kRenders;
        return;
    }
    const auto root = place_->root();
    if (saveRoot_ == root)
        return; // the folders' names are read from the disk
    saveRoot_ = root;
    samplesFolder_ = root.empty() ? root : stick::player(root, stick::kSamples);
    rendersFolder_ = root.empty() ? root : stick::player(root, stick::kRenders);
}

std::string SampleHost::differentSamples()
{
    if (different_.empty() || pool_->pendingCount() > 0) // the others of the project first
        return {};
    const auto names = std::exchange(different_, {});
    return names.size() == 1 ? "Not the recording this project used: " + *names.begin()
                             : std::to_string(names.size()) + " samples are not the recordings this project used";
}

bool SampleHost::different(const model::SampleRef& ref) const
{
    return differentRefs_.contains({ref.path, ref.id.substr(0, ref.id.find('#'))});
}

std::string SampleHost::cannotSave()
{
    if (place_->offered())
        followPlace();
    return std::string(place_->problem());
}

std::filesystem::path SampleHost::recordingsInside() const
{
    if (! place_->startedInside() || ! place_->insideReady())
        return {};
    return stick::player(place_->inside(), stick::kSamples) / "Recordings";
}

SaveFolder SampleHost::folder(std::filesystem::path path) const { return {*place_, std::move(path)}; }

std::filesystem::path SampleHost::recordingsDirectory() const
{
    const auto& root = bootUsbRoot_.empty() ? library_ : samplesFolder_;
    return root.empty() ? root : root / "Recordings";
}

namespace
{
std::filesystem::path moved(const std::filesystem::path& file, const std::filesystem::path& from,
                            const std::filesystem::path& to)
{
    if (from.empty() || to.empty())
        return file;
    const auto below = file.lexically_relative(from);
    return below.empty() || *below.begin() == ".." ? file : to / below;
}
} // namespace

std::filesystem::path SampleHost::pathOnStick(const std::filesystem::path& file) const
{
    return moved(file, library_, stickLibrary_);
}

std::filesystem::path SampleHost::pathInLibrary(const std::filesystem::path& file) const
{
    return moved(file, stickLibrary_, library_);
}

SampleHost::~SampleHost()
{
    detach();
    edits_.reset(); // join renders before releasing retained sample buffers
    preview_.reset(); // its own buffers, before the pool
    tracks_.reset(); // the slots' references back to the pool, then the pool frees what nobody holds
    pool_.reset();
    workers_.reset();
}

float SampleHost::sourceBpm(base::SceneIndex scene, base::TrackIndex track) const noexcept
{
    const auto* buffer = tracks_->current(scene, track);
    if (buffer == nullptr || buffer->sampleRate <= 0.0)
        return 0.0f;
    const auto tag = tracks_->tempo(scene, track);
    if (tag.bpm <= 0.0 && tag.bars <= 0.0)
        return 0.0f;
    const double seconds = static_cast<double>(buffer->frames) / buffer->sampleRate;
    const auto source = engine::voice::stretch::sampleTempo(tag.bpm, tag.bars, seconds, 0.0);
    return source.estimated ? 0.0f : static_cast<float>(source.bpm);
}

void SampleHost::attach(EngineHost& engine)
{
    engine_ = &engine;
    tracks_->onInstalled = [this](base::SceneIndex s, base::TrackIndex t, const dsp::SampleBuffer* buffer)
    {
        const bool sameTrack = s.value() == liveScene_ && t.value() == liveTrack_ && ! liveReplacement_.empty();
        const bool keepVoice = sameTrack && buffer != nullptr && tracks_->path(s, t) == liveReplacement_;
        if (engine_ != nullptr)
        {
            if (! engine_->bridge().installSample(s.value(), t.value(), buffer, keepVoice, sourceBpm(s, t)))
                APP_LOG_WARN("samples", "scene %d track %d: the engine's queue is full, the sample waits for a re-sync",
                             s.value() + 1, t.value() + 1);
            else if (sameTrack)
                liveReplacement_.clear();
        }
        installSlices(s.value(), t.value()); // the table follows the new frame count
    };
    preview_->onPlay = [this](const dsp::SampleBuffer* b) {
        return engine_ != nullptr && engine_->bridge().installPreview(b);
    };
    preview_->onAudition = [this](const dsp::SampleBuffer* b, std::int64_t from, std::int64_t to, bool loop, bool restart) {
        return engine_ != nullptr && engine_->bridge().installAudition({b, from, to, loop, restart});
    };
    engine.sync().setSampleHook(
        [this](const model::Project& p, int scene, int track)
        {
            auto roots = tracks_->roots();
            roots.bundle = bundle_ ? bundle_() : std::filesystem::path {};
            tracks_->setRoots(std::move(roots));
            tracks_->sync(p, base::SceneIndex(scene), base::TrackIndex(track), base::kEngineRate,
                          [](base::SceneIndex s, base::TrackIndex t, base::Result<lib::SampleHandle> r,
                             const lib::LoadInfo&)
                          {
                              if (! r)
                                  APP_LOG_WARN("samples", "scene %d track %d: %s", s.value() + 1, t.value() + 1,
                                               r.error().message.c_str());
                          });
            const auto at = static_cast<std::size_t>((scene & (base::kScenes - 1)) * base::kTracks +
                                                     (track & (base::kTracks - 1)));
            sliceSettings_[at] = p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                                     .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))]
                                     .slices;
            installSlices(scene, track);
        });
    exchangeHook_ = engine.sync().addExchangeHook([this](int scene, int a, int b) { exchange(scene, a, b); });
}

void SampleHost::exchange(int scene, int a, int b)
{
    if (scene < 0 || scene >= base::kScenes || a < 0 || a >= base::kTracks || b < 0 || b >= base::kTracks || a == b)
        return;
    tracks_->exchange(base::SceneIndex(scene), base::TrackIndex(a), base::TrackIndex(b));
    const auto ia = static_cast<std::size_t>(scene * base::kTracks + a);
    const auto ib = static_cast<std::size_t>(scene * base::kTracks + b);
    std::swap(sliceSettings_[ia], sliceSettings_[ib]);
    std::swap(slicesSent_[ia], slicesSent_[ib]);
    const bool valid = slicesValid_[ia]; // vector<bool>: no std::swap of its references
    slicesValid_[ia] = slicesValid_[ib];
    slicesValid_[ib] = valid;
}

void SampleHost::installSlices(int scene, int track)
{
    if (engine_ == nullptr)
        return;
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto at = static_cast<std::size_t>(scene * base::kTracks + track);
    const auto* buffer = tracks_->current(base::SceneIndex(scene), base::TrackIndex(track));
    const auto table = domain::slice::buildTable(sliceSettings_[at], buffer != nullptr ? buffer->frames : 0);
    if (slicesValid_[at] && slicesSent_[at] == table)
        return;
    if (! engine_->bridge().install(engine::bridge::InstallKind::SliceMap, scene, track,
                                    std::make_unique<model::slice::SliceTable>(table)))
    {
        slicesValid_[at] = false; // the next sync posts it again
        return;
    }
    slicesSent_[at] = table;
    slicesValid_[at] = true;
}

void SampleHost::detach()
{
    std::fill(slicesValid_.begin(), slicesValid_.end(), false); // another engine starts without tables
    if (engine_ != nullptr)
    {
        engine_->sync().setSampleHook({});
        engine_->sync().removeExchangeHook(std::exchange(exchangeHook_, 0));
    }
    if (tracks_)
        tracks_->onInstalled = {};
    if (preview_)
    {
        preview_->stop();
        preview_->onPlay = {};
        preview_->onAudition = {};
    }
    engine_ = nullptr;
}

bool SampleHost::setVolumes(std::vector<lib::Location> volumes, const model::Project* project)
{
    if (! browser_->setRemovable(std::move(volumes)))
        return false;
    if (place_->startedInside()) // another stick can name its folders in other letters
        addOwnLocations();
    auto roots = browser_->roots();
    roots.library = library_;
    roots.bundle = tracks_->roots().bundle;
    tracks_->setRoots(std::move(roots));
    std::string names;
    for (const auto& l : browser_->locations())
        names += (names.empty() ? "" : ", ") + l.alias + " = " + l.root.string();
    APP_LOG_INFO("samples", "locations: %s", names.c_str());
    if (project != nullptr)
        tracks_->retryFailed(*project, base::kEngineRate);
    return true;
}

lib::Workers& SampleHost::edits()
{
    if (! edits_)
        edits_ = std::make_unique<lib::Workers>(threadMap_, 1);
    return *edits_;
}

void SampleHost::frame()
{
    if (edits_)
        edits_->pump();
    workers_->pump();
    preview_->tick();
    pool_->collect();
}
} // namespace app
