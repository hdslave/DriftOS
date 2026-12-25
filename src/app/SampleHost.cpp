#include "app/SampleHost.h"

#include "app/EngineHost.h"
#include "app/SampleVolumes.h"
#include "base/Limits.h"
#include "base/Log.h"
#include "base/StickFolders.h"
#include "domain/SliceEdits.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/voice/PreviewVoice.h"
#include "engine/voice/stretch/StretchMode.h"
#include "model/PlaybackGrid.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace app
{
namespace lib = services::library;
namespace stick = base::stick;

SampleHost::SampleHost(const base::threads::ThreadMap& threads, std::filesystem::path library,
                       std::function<std::filesystem::path()> bundle, std::filesystem::path bootUsbRoot,
                       std::vector<std::filesystem::path> olderLibraries)
    : library_(std::move(library)), bootUsbRoot_(std::move(bootUsbRoot)), bundle_(std::move(bundle)), threadMap_(threads),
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
    streamer_ = std::make_unique<lib::SampleStreamer>(threads);
    lib::LongSamples::Config longSamples;
    if (! library_.empty())
        longSamples.cache = library_ / "System" / "LongSamples";
    longSamples_ = std::make_unique<lib::LongSamples>(*streamer_, std::move(longSamples));
    ownFolders();
    lib::SamplePool::Config samples;
    samples.longSamples = longSamples_.get();
    pool_ = std::make_unique<lib::SamplePool>(*workers_, samples);
    browser_ = std::make_unique<lib::SampleLibrary>(*workers_);
    if (! bootUsbRoot_.empty())
    {
        samplesFolder_ = stick::player(bootUsbRoot_, stick::kSamples);
        rendersFolder_ = stick::player(bootUsbRoot_, stick::kRenders);
    }
    else if (! library_.empty())
    {
        samplesFolder_ = library_ / stick::kSamples;
        rendersFolder_ = library_ / stick::kRenders;
    }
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
        // An alias keeps its folder for good, so the references of every earlier version still resolve: $Lib is the
        // data directory, $Ext:DriftOSBootSamples the stick's own Samples folder. BROWSE shows those that exist.
        browser_->addLocation({"$Ext:DriftOSSamples", samplesDirectory(), "USB SAMPLES", false, false});
        browser_->addLocation({"$Ext:DriftOSRenders", rendersDirectory(), "USB RENDERS", false, false});
        browser_->addLocation(
            {"$Ext:DriftOSBootSamples", stick::listed(bootUsbRoot_, stick::kSamples), "OLDER USB SAMPLES", false, false});
    }
    auto roots = browser_->roots();
    roots.library = library_;
    tracks_ = std::make_unique<lib::TrackSamples>(*pool_, std::move(roots));
    pool_->onReplaced = [t = tracks_.get()](const dsp::SampleBuffer* o, const dsp::SampleBuffer* n)
    { t->replace(o, n); };
    preview_ = std::make_unique<lib::PreviewService>(*pool_, *workers_, base::kEngineRate);
}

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
    workers_.reset(); // a load may still be running
    longSamples_.reset();
    streamer_.reset();
}

// The drives that stay while DriftOS runs: the data folder's, the boot stick and the internal disk. A sample on any other
// one plays from a copy, so that the stick can be taken out.
void SampleHost::ownFolders()
{
    std::vector<std::filesystem::path> folders {library_, bootUsbRoot_};
    if (browser_)
        if (const auto* internal = browser_->findLocation(kInternalAlias))
            folders.push_back(internal->root);
    longSamples_->setOwnFolders(folders);
}

void SampleHost::addStarts(const model::Project& p, int scene, Places places)
{
    const auto& s = p.scenes[static_cast<std::size_t>(scene)];
    for (int track = 0; track < base::kTracks; ++track)
    {
        const auto* buffer = tracks_->current(base::SceneIndex(scene), base::TrackIndex(track));
        if (buffer == nullptr || ! buffer->streamed())
            continue;
        const auto& play = s.tracks[static_cast<std::size_t>(track)].playback;
        const auto speed = static_cast<float>(std::exp2(std::max(0, play.pitchCents) / 1200.0));
        const auto add = [&](std::int64_t start, std::int64_t end, bool reverse) {
            starts_.push_back({buffer, reverse ? end - 1 : start, reverse, speed});
        };
        if (places == Places::Slices)
        {
            const auto& table = slicesSent_[static_cast<std::size_t>(scene * base::kTracks + track)];
            for (int i = 0; i < table.count(); ++i)
                add(table.region(i).start, table.region(i).end, play.reverse != ((table.reversed >> i & 1) != 0));
            continue;
        }
        const auto region = model::playback::clampRegion({play.start, play.loopStart, play.length}, buffer->frames);
        add(region.start, region.end(), play.reverse);
        if (play.loop)
            add(region.loopStart, region.end(), false);
        const auto mine = [track](const model::StepLock& l) { return l.track == track; };
        bool reversed = play.reverse;
        for (const auto& pattern : s.patterns)
            reversed = reversed || std::any_of(pattern.locks.begin(), pattern.locks.end(), [&](const auto& l) {
                           return mine(l) && l.slot == model::LockSlot::Reverse;
                       });
        if (reversed != play.reverse)
            add(region.start, region.end(), true);
        for (const auto& pattern : s.patterns)
            for (const auto& l : pattern.locks)
            {
                if (! mine(l))
                    continue;
                const auto at = static_cast<std::int64_t>(l.value);
                if (l.slot == model::LockSlot::Start || l.slot == model::LockSlot::LoopStart)
                    add(at, at + region.length, false);
                if (reversed && l.slot == model::LockSlot::Start)
                    add(at, at + region.length, true);
                if (reversed && l.slot == model::LockSlot::Length)
                    add(region.start, region.start + at, true);
            }
    }
}

void SampleHost::followStarts(const model::Project& p, std::uint64_t generation, int scene, int nextScene)
{
    const Followed now {generation, lanes_, scene, nextScene};
    if (now == followed_)
        return;
    followed_ = now;
    starts_.clear();
    const auto known = [](int s) { return s >= 0 && s < base::kScenes; };
    const auto whole = [&](int s) {
        addStarts(p, s, Places::Track);
        addStarts(p, s, Places::Slices);
    };
    if (known(scene))
        whole(scene);
    if (known(nextScene) && nextScene != scene)
        whole(nextScene);
    for (int s = 0; s < base::kScenes; ++s)
        if (s != scene && s != nextScene)
            addStarts(p, s, Places::Track);
    streamer_->setStarts(starts_);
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
        ++lanes_;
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
    ++lanes_;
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
    ++lanes_;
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
    auto roots = browser_->roots();
    roots.library = library_;
    roots.bundle = tracks_->roots().bundle;
    tracks_->setRoots(std::move(roots));
    ownFolders();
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
