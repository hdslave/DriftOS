// The samples in the application (plan §8, LIB-012/013): the library's workers, sample pool and per-track slots, wired
// between the model and the engine. domain::EngineSync's sample hook asks for a (scene, track) whenever the model's
// choice may have changed (a project open, a track's sample, a scene copy); TrackSamples loads it on a worker and, on
// the message thread, the new buffer goes to EngineBridge::installSample (the engine takes its own reference; the old
// buffer plays until then). Roots: $Lib = the data root (its Samples/, Recordings/, RenderedAudio/) with the earlier ones, $Bundle = the open project's bundle (asked for per sync).
//
// The engine's slice maps follow too (SLC-003/004/010): a track's slice table is built from its slice settings
// (cached at each sync) and the frame count of the buffer it plays, and installed when either changes.
// A track exchange (TRACK SETTING's swap) moves the two tracks' slots, their loads in flight and their slice tables
// with them: the engine moved its own references in the same block, so nothing is loaded or installed again.
//
// Lifetime: create before the EngineHost and destroy after it (the pool must outlive the engine's references);
// detach() before the engine goes. Message thread only.
#pragma once

#include "app/SaveFolder.h"
#include "app/SavePlace.h"
#include "domain/ProjectSamples.h"
#include "model/SliceTable.h"
#include "model/Track.h"
#include "services/library/LongSamples.h"
#include "services/library/PreviewService.h"
#include "services/library/SampleLibrary.h"
#include "services/library/SamplePool.h"
#include "services/library/SampleStreamer.h"
#include "services/library/StreamScheduler.h"
#include "services/library/TrackSamples.h"
#include "services/library/Workers.h"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace app
{
class EngineHost;

class SampleHost
{
public:
    SampleHost(const base::threads::ThreadMap& threads, std::filesystem::path library,
               std::function<std::filesystem::path()> bundle, std::filesystem::path bootUsbRoot = {},
               std::vector<std::filesystem::path> olderLibraries = {}, std::shared_ptr<const SavePlace> place = {});
    ~SampleHost();
    // Asks whether the open project's stick is out (Document::projectAway): what is at its samples' places then, in the
    // project or beside it, can be another stick's. Asked once a frame at most.
    std::function<bool()> projectAway;
    // Where new files go (SAVE TO, app/SavePlace.h). Empty while the stick they go to is out.
    const std::filesystem::path& samplesDirectory() const noexcept { return samplesFolder_; }
    std::filesystem::path recordingsDirectory() const;
    const std::filesystem::path& rendersDirectory() const noexcept { return rendersFolder_; } // RENDER AUDIO
    // Why nothing can be saved there now (empty: it can). Asked before a write: it looks for the stick, and the folders
    // above are right after it.
    std::string cannotSave();
    // For a take whose stick went out while it was recorded: the Recordings folder of the internal storage, when DriftOS
    // was started there. Empty: started from the stick, or it cannot be written.
    std::filesystem::path recordingsInside() const;
    // `path`, one of the folders above or below them, for a file that is written now.
    SaveFolder folder(std::filesystem::path path) const;
    // The folders above, after SAVE TO or the sticks changed.
    void followPlace();
    // On the unit the data root is the boot stick's data/driftos (an older menu's: driftos-data/driftos) under another
    // name, for as long as this app runs. A path that something else keeps (a plug-in's file) is the stick's own; here
    // it is the library's again. Any other path stays as it is.
    std::filesystem::path pathOnStick(const std::filesystem::path& file) const;
    std::filesystem::path pathInLibrary(const std::filesystem::path& file) const;
    SampleHost(const SampleHost&) = delete;
    SampleHost& operator= (const SampleHost&) = delete;

    // Installs loaded buffers into this engine and becomes its sync's sample hook.
    void attach(EngineHost& engine);
    // The installed loop's BPM or bar-derived tempo. Zero leaves the engine's length estimate in charge.
    float sourceBpm(base::SceneIndex scene, base::TrackIndex track) const noexcept;
    void detach(); // before the engine goes: nothing reaches it any more
    // Once per UI frame: completed loads are delivered (and installed), unreferenced buffers beyond the cache freed.
    void frame();
    // Once per UI frame, after frame(): the samples that play from the drive (services/library/LongSamples.h) keep the
    // places in memory where notes of the project can start, those of the playing scene and the one that comes next
    // first. `generation`: the command bus's.
    void followStarts(const model::Project&, std::uint64_t generation, int scene, int nextScene);
    // The platform's volumes as BROWSE locations and sample roots (app/SampleVolumes: the internal disk, sticks).
    // When the list changed, the project's tracks whose sample was missing are loaded again. True when it changed.
    bool setVolumes(std::vector<services::library::Location> volumes, const model::Project* project);

    // COPY SAMPLES INTO PROJECT (domain/ProjectSamples.h): what a save of `project` copies from, and, once the project
    // names the copies (Collected::paths; also after a SAVE AS without any), what the tracks hold follows it.
    // For the project that is to be at `bundle` ({}: on any disk). `copy` false: its samples stay where they are.
    domain::projectSamples::Sources sources(const model::Project& project, const std::filesystem::path& bundle,
                                            bool copy = true) const;
    void saved(const model::Project& project, const services::library::SavedPaths& paths);

    // What to tell the player when the stick has other recordings by the names of the project's samples; once, when they
    // are loaded. Empty: nothing.
    std::string differentSamples();

    services::library::TrackSamples& tracks() noexcept { return *tracks_; }
    services::library::SamplePool& pool() noexcept { return *pool_; }
    const base::threads::ThreadMap& threads() const noexcept { return threadMap_; }
    // A long offline render must leave the decode and preview workers available.
    services::library::Workers& edits();
    services::library::Workers& workers() noexcept { return *workers_; }
    const services::library::SampleStreamer& streamer() const noexcept { return *streamer_; }
    services::library::StreamScheduler& scheduler() noexcept { return *scheduler_; }
    // BROWSE: the library tree ($Lib = the data root) and the preview feed (installed into the attached engine's
    // preview voice).
    services::library::SampleLibrary& library() noexcept { return *browser_; }
    services::library::PreviewService& preview() noexcept { return *preview_; }
    void keepLiveVoiceFor(int scene, int track, std::string path)
    {
        liveScene_ = scene;
        liveTrack_ = track;
        liveReplacement_ = std::move(path);
    }

private:
    void installSlices(int scene, int track);
    void addOwnLocations();
    // Whether the file that a project at `project` names can be another recording than the one it used, by the same name.
    // Each stick can have a "Kick.wav", takes are numbered in the same folders on each, and a project on a stick goes to
    // other units. Only what is on the project's own disk goes with it.
    bool onOtherDisk(const std::string& sample, const std::filesystem::path& project) const;
    // Whether the file at the sample's place need not be the project's recording.
    bool canDiffer(const model::SampleRef&) const;
    void ownFolders();
    enum class Places
    {
        Track, // the track's own region and what the steps lock it to
        Slices
    };
    void addStarts(const model::Project&, int scene, Places);
    void exchange(int scene, int a, int b); // EngineSync's exchange hook: the two tracks' slots and slice tables move

    std::filesystem::path library_;
    std::filesystem::path bootUsbRoot_;
    std::shared_ptr<const SavePlace> place_; // never null
    std::optional<std::filesystem::path> saveRoot_;       // the place's root that the two below are in
    std::filesystem::path samplesFolder_, rendersFolder_; // SAVE TO's, else the library's
    std::filesystem::path stickLibrary_; // the data root by its place on the boot stick; empty: it is not there
    std::function<std::filesystem::path()> bundle_;
    base::threads::ThreadMap threadMap_;
    std::unique_ptr<services::library::Workers> workers_, edits_;
    std::unique_ptr<services::library::StreamScheduler> scheduler_;
    std::unique_ptr<services::library::SampleStreamer> streamer_;
    std::unique_ptr<services::library::LongSamples> longSamples_;
    std::unique_ptr<services::library::SamplePool> pool_;
    std::unique_ptr<services::library::TrackSamples> tracks_;
    std::unique_ptr<services::library::SampleLibrary> browser_;
    std::unique_ptr<services::library::PreviewService> preview_;
    EngineHost* engine_ = nullptr;
    int exchangeHook_ = 0;
    int liveScene_ = -1, liveTrack_ = -1;
    std::string liveReplacement_;
    std::set<std::string> different_; // names, until differentSamples()
    // Whether the stick of the project there is out. Asked anew each frame.
    mutable std::optional<std::pair<std::filesystem::path, bool>> away_;
    // Per scene × track (scene · kTracks + track): the slice settings of the last sync and the table last installed.
    std::vector<model::SliceSettings> sliceSettings_;
    std::vector<model::slice::SliceTable> slicesSent_;
    std::vector<bool> slicesValid_;
    // What the starts were last collected for; `lanes_` counts the changes of the tracks' samples and slice tables.
    struct Followed
    {
        std::uint64_t generation = 0, lanes = 0;
        int scene = -1, nextScene = -1;
        friend bool operator== (const Followed&, const Followed&) = default;
    } followed_ {};
    std::uint64_t lanes_ = 1;
    std::vector<services::library::SampleStreamer::Start> starts_;
};
} // namespace app
