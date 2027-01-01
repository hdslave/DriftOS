// The open document (plan §4.3, §11.1): the command bus with its project, autosave and resume — what the UI loop ticks
// every frame and what a shutdown saves (quit, a termination signal), and what a standby writes and checks first.
//
//   <data>/Projects/<name>.sixteen   the user's bundles; on the stick, `PIONEER DJ SAMPLER/Projects`
//   <data>/System/                   resume state, autosave copies (System/autosave/), crashed/
//
// Start-up follows Resume::atStartup: the last project reopens (from its resume copy when the bundle is gone); a newer
// autosave of it is restored and the document marked unsaved — until the GUI can ask "Restore unsaved changes?".
//
// Every save (SAVE, SAVE AS, CREATE NEW) first calls the before-save hook with the bundle it writes, before the
// project's chunks are taken: what lives beside the project (the PLUGIN tracks' plug-in states,
// app/PluginHost::saveFor) is written and its ids recorded, so the chunks of this save name them. When the hook fails,
// so does the save, with its reason, before the project is written. A failed save into a bundle that was not there
// before removes what the hook wrote into it. Then the companions hook names the files a folder of the bundle holds for
// this project (plugins/), which the save rebuilds from them.
//
// Then the worker copies the samples that the tracks play into the bundle (setSamples, domain/ProjectSamples.h), and the
// project written names the copies. Once saved, the open project does too, without an edit.
//
// SAVE and SAVE AS from the PROJECT screen run in the background (saveInBackground): the hook, the dirty chunks and a
// snapshot of the project are taken on the UI thread, and a worker writes the bundle and the resume copy while the UI
// keeps running (the SAVING popup, the POWER key). While music plays, both go easy on the audio thread: frame() first
// takes the snapshot in pieces, one a frame, and the save begins, with the project as it is then, once they are
// complete; the worker rests between short pieces of work (services/store/Pace.h) until the transport stops or someone
// waits for the save. frame() finishes it: the bundle written becomes the document's file
// (SAVE AS, the first SAVE; a failed save leaves the open one), the snapshot's state becomes the clean one (edits made
// meanwhile stay unsaved), and the completion runs on the UI thread. Every other call that touches the files (open,
// another save, create, shutdown, standby, a file operation) first waits for a save in flight.
#pragma once

#include "app/SavePlace.h"
#include "base/Result.h"
#include "base/os/File.h"
#include "base/threads/ThreadMap.h"
#include "domain/PluginFiles.h"
#include "domain/ProjectSamples.h"
#include "edit/CommandBus.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <array>
#include <bitset>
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
struct AutosaveChoice; // app/SettingsValues.h

class Document
{
public:
    struct Config
    {
        std::filesystem::path dataDir;
        bool resume = true;
        bool autosave = true;
        double autosaveIdleMs = services::store::Autosave::kIdleIntervalMs;
        const base::threads::ThreadMap* threads = nullptr;
        std::filesystem::path bootUsbRoot {};
        std::vector<std::filesystem::path> olderData {}; // hal::StoragePaths::older
        std::shared_ptr<const SavePlace> place {}; // SAVE TO; null: bootUsbRoot, else the data folder
    };

    explicit Document(Config config);
    ~Document();

    // Opens what the resume state says (or starts a new project). Returns what happened, for the log.
    std::vector<std::string> start(double nowMs);
    std::filesystem::path pluginSessionDir() const { return systemDir() / "plugin-session"; } // PluginHost's store
    // UTILITY's AUTOSAVE (UI thread): off stops the timed copies. Leaving still keeps the unsaved changes in one.
    void setAutosave(const AutosaveChoice& choice) noexcept;
    // UI thread, once per frame: observers, autosave, the resume watch.
    void frame(double nowMs, bool playing);
    // Saves the changed chunks to the bundle (a new project: Projects/<name>.sixteen, a free name).
    base::Result<void> save();
    // save() (`bundle` empty) or saveAs(`bundle`) with the writing on a worker; `done` runs on the UI thread, at once
    // when the save cannot start (read-only, the before-save hook failed), else from a later frame(). While music plays
    // the save starts, and can fail to, in a later frame.
    using SaveDone = std::function<void(base::Result<void>)>;
    struct UsbVolume
    {
        std::filesystem::path directory;
        std::optional<base::os::OpenDirectory::Identity> identity;
        // What the player agreed to write over there, as seenAt() gave it: "" = nothing. Not set: whatever there is.
        std::optional<std::string> over {};
    };
    // What is at `path`, to know it again: another stick can have a project or a file of the same name, and an older
    // kernel does not tell two sticks in one port apart. A project by its content, a file by its size and time. "": nothing.
    static std::string seenAt(const std::filesystem::path& path);
    void saveInBackground(const std::filesystem::path& bundle, SaveDone done,
                          std::optional<UsbVolume> volume = {});
    bool saving() const noexcept { return request_.has_value() || job_ != nullptr; }
    // A temporary recording may be referenced by a save (including SAVE AS) or recovery copy.
    std::uint64_t snapshotSerial() const noexcept { return saveSerial_ + static_cast<std::uint64_t>(autosave_.writes()); }
    bool snapshotPending() const noexcept { return saving() || autosave_.busy(); }
    // Finishes a save in flight here (its completion runs).
    // `leaving`: the player turns the unit off or exits. The project is saved, but no further samples are copied into it:
    // the next SAVE does that. (Not those that replace one of its own: domain/PluginFiles.h.)
    void waitForSave(bool leaving = false);
    std::uint64_t savesEnded() const noexcept { return savesEnded_; } // well or not
    base::Result<void> open(const std::filesystem::path& bundle);
    // A folder that is removed, with everything in it, by its last owner.
    struct RemoveFolder
    {
        void operator()(const std::filesystem::path* folder) const;
    };
    using TemporaryFolder = std::unique_ptr<const std::filesystem::path, RemoveFolder>;
    // Read on a worker, then apply on the UI thread. A bundle outside `ownFolders` (projectFolders()) is on a USB
    // volume that can go away. The existing project stays open until both steps succeed.
    struct PreparedOpen
    {
        std::filesystem::path bundle;
        services::store::OpenedProject opened;
        std::optional<UsbVolume> volume;
        std::string manifest;
        TemporaryFolder temporary {}; // holds `bundle`, a stock import that could not be saved: it opens as unsaved
    };
    struct Disks
    {
        std::filesystem::path inside, stick; // SavePlace's
    };
    Disks disks() const { return {place_->inside(), place_->stickRoot()}; }
    static base::Result<PreparedOpen> readProject(const std::filesystem::path& bundle,
                                                 const std::vector<std::filesystem::path>& ownFolders,
                                                 const Disks& disks);
    // DriftOS 0.0.7 called the Samples folder of the place it was started from the stick's, also on the internal
    // storage. A project gets the internal storage's own name for those of its samples that are there: the same audio,
    // by its content id. On the stick, only when the stick does not have it: a file of that name can be another one.
    static void samplesOfInsideStart(model::Project& project, const std::filesystem::path& bundle, const Disks& disks);
    base::Result<void> applyOpen(PreparedOpen prepared);
    // CREATE NEW (PRJ-002): an untitled default project, which its first save names. The next start does not reopen the
    // project before.
    void newProject();
    // Writes every chunk to `bundle` and makes it the document's file (SAVE AS; SAVE of a never-saved project).
    base::Result<void> saveAs(const std::filesystem::path& bundle);
    // The document's bundle was renamed on disk: the document, the autosave and the resume state follow it.
    void moved(const std::filesystem::path& bundle);
    // Leaving: unsaved changes go to the autosave copy, the resume state keeps the selection, the watch ends.
    void shutdown();
    // The before-save hook (empty: none); `bundle` is the file the save writes (for SAVE AS, not yet bundle()). A
    // failure fails the save before the project is written (it would name what is not there), with the hook's reason.
    // A SAVE made while music plays asks it twice: at first without a file, only for the edits it makes to the project,
    // which is copied in pieces from then on.
    using BeforeSave = std::function<base::Result<void>(const std::filesystem::path& bundle)>;
    void setBeforeSave(BeforeSave hook) { beforeSave_ = std::move(hook); }
    // Before a standby (the POWER key, AUTO STANDBY; app/StandbyHandoff.h): the same writes, made here and each one
    // checked. A failure keeps the project open and unsaved, and the next call writes again (the whole copy). A file
    // operation still running is a failure, but not for `powerOff`: the unit goes off whatever it does.
    base::Result<void> prepareStandby(bool powerOff = false);
    // Writes the unsaved changes to the recovery copy now, on a worker, without waiting for the autosave interval.
    // `done` runs on the UI thread: at once when there is nothing to write, else from a later frame(). An older copy that
    // is still being written is not waited for here: this one follows it, and a file edit that began meanwhile. Ends the
    // resume watch: being cut off after this is no early exit.
    void writeRecovery(std::function<void(const base::Result<void>&)> done);
    // File moves and Trash check recovery copies before changing paths or saved references.
    // `stop`: set to true, it ends the operation early.
    void setFileEditInProgress(bool active, std::shared_ptr<std::atomic<bool>> stop = {});
    void finishSoon(); // POWER: a file operation is given up, and a save copies no further samples (waitForSave)
    bool fileEditInProgress() const noexcept { return fileEditInProgress_; }
    // A file move already rewrote project.cbor and reported its replacements in the review.
    void sampleLinksUpdated(const std::filesystem::path& bundle, const std::string& before, const std::string& after);
    // The companions hook (empty: none): what lives in a folder of the bundle beside the chunks (app/PluginHost:
    // plugins/, the states the project names). Runs with the snapshot and its open bundle on the save worker.
    using Companions = std::function<services::store::Folder(const model::Project&, const std::filesystem::path&)>;
    void setCompanions(Companions hook) { companions_ = std::move(hook); }

    // COPY SAMPLES INTO PROJECT (empty: they stay where they are), both on the UI thread. `sources`, as a save begins:
    // what its samples are copied from, for the project that is to be at `bundle`. `saved`, once the bundle is the
    // document's file and the project names the copies: model path → its path in the project.
    struct Samples
    {
        std::function<domain::projectSamples::Sources(const model::Project&, const std::filesystem::path& bundle)> sources {};
        std::function<void(const model::Project&, const services::library::SavedPaths&)> saved {};
    };
    void setSamples(Samples hooks) { samples_ = std::move(hooks); }
    // The same for the files that plug-ins play (app/PluginHost). `all`: COPY SAMPLES INTO PROJECT is on.
    struct PluginFiles
    {
        std::function<domain::pluginFiles::Sources(bool all)> sources {};
        // The project at bundle() has them now, as far as `collected` says.
        std::function<void(const domain::pluginFiles::Sources&, const domain::pluginFiles::Collected&)> saved {};
        std::function<std::shared_ptr<void>()> away {}; // store::AtomicWriter::whileAway. On the thread that saves
    };
    void setPluginFiles(PluginFiles hooks) { pluginFiles_ = std::move(hooks); }

    edit::CommandBus& bus() noexcept { return bus_; }
    const std::filesystem::path& bundle() const noexcept { return bundle_; }
    // Where the open project's source files are: bundle(), or an unsaved import's temporary one.
    const std::filesystem::path& sourceBundle() const noexcept { return imported_ ? importedBundle_ : bundle_; }
    // The same to read from for a while: on a USB stick, that stick stays the one that is read, whatever is put in its
    // place. An error when it is out or another one is in.
    struct Held
    {
        std::filesystem::path bundle;
        std::shared_ptr<const base::os::OpenDirectory> stick;
    };
    base::Result<Held> holdSourceBundle() const;
    // The open project's stick is out. Another one can be in its place, with a project of that name too.
    bool projectAway() const { return usbVolume_ && ! openUsbProject(); }
    bool isCurrentBundle(const std::filesystem::path& bundle) const;
    // The autosave copy a restore of unsaved changes came from, until the next SAVE: a recording frozen since the
    // last one may be there alone (a rename since moves where copies are written, not that copy). Otherwise where this
    // document's copy is written (it may not exist).
    std::filesystem::path autosaveCopy() const { return restoredFrom_.empty() ? autosave_.file() : restoredFrom_; }
    const std::string& name() const noexcept { return name_; }
    bool readOnly() const noexcept { return protection_.readOnly; }
    // Empty on a clean open. Damaged projects remain editable, with SAVE AS to a new file only.
    std::string recoveryWarning() const;
    // What of the open project's file is not in the project, for the user: "scene 3 (damaged)", "2 parameters of a newer
    // version". Empty: nothing.
    std::vector<std::string> unreadParts() const;
    // Why start() did not open the last project as it was, for the user ("" = it did, or there was none).
    const std::string& startNotice() const noexcept { return startNotice_; }
    // start() found that a save was cut off in a way that can have damaged the disk: for the user (kCheckDisk).
    bool diskNeedsCheck() const noexcept { return diskNeedsCheck_; }
    static constexpr const char* kCheckDisk =
        "The power went or a drive was pulled out during a save. Check that drive for errors on a computer. Until then, "
        "leave what ends in .orphan-1 on it: it may share data with a project.";
    // How many values the last save replaced by their defaults (0 when it failed): values this build does not name (a
    // newer version's) that the file held in the chunks the save rewrote. SAVE says so.
    int replacedByLastSave() const noexcept { return replacedByLastSave_; }
    // The last save put a project whose stick is out on the internal storage: the samples, recordings and plug-in states
    // that only that stick holds are not in it. SAVE says so.
    bool leftByLastSave() const noexcept { return leftByLastSave_; }
    // The samples that the last save did not put into the project. SAVE says so.
    const std::vector<std::string>& missingInLastSave() const noexcept { return missingInLastSave_; } // names: not found
    int withoutRoomInLastSave() const noexcept { return withoutRoomInLastSave_; }                    // how many
    // Names of the files that a plug-in plays, but that could not replace the project's older copies.
    const std::vector<std::string>& olderInLastSave() const noexcept { return olderInLastSave_; }
    bool untitled() const noexcept { return bundle_.empty() && ! imported_; } // new: it has no name yet
    std::string describe() const;

    const std::filesystem::path& dataDir() const noexcept { return config_.dataDir; }
    const std::filesystem::path& bootUsbRoot() const noexcept { return config_.bootUsbRoot; }
    const std::vector<std::filesystem::path>& olderData() const noexcept { return config_.olderData; }
    // Where new projects go. Empty: to a stick that is not in (SavePlace::problem()). On a stick that can come out
    // while DriftOS runs a new project is a USB project: placeVolume().
    std::filesystem::path projectsDir() const;
    std::optional<UsbVolume> placeVolume() const;
    const SavePlace& place() const noexcept { return *place_; }
    // The folders of this session's own disk and of the internal storage, with those that earlier versions used: read
    // and saved to in place, never moved.
    std::vector<std::filesystem::path> projectFolders() const;
    static bool isIn(const std::filesystem::path& bundle, const std::vector<std::filesystem::path>& folders);
    // The data folder's own, on every kind of set-up.
    std::filesystem::path dataProjectsDir() const { return config_.dataDir / "Projects"; }
    std::filesystem::path systemDir() const { return config_.dataDir / "System"; }

private:
    struct SaveJob;
    void blank(); // an untitled default project
    void target(std::filesystem::path bundle, std::optional<UsbVolume> volume = {}, std::string manifest = {});
    std::optional<UsbVolume> externalVolume(const std::filesystem::path& bundle, bool available) const;
    base::Result<base::os::OpenDirectory> openUsbProject() const;
    // The UI-thread half of a save: the hook, the chunks, the snapshot (into job_). `as`: SAVE AS to `bundle`.
    base::Result<void> prepareSave(const std::filesystem::path& bundle, bool as,
                                   std::optional<UsbVolume> volume = {});
    base::Result<void> finishSave(bool notify);
    std::string keepSetAside(const std::filesystem::path& copy) const;
    void endAutosave(); // before the exit's own writes
    struct SaveRequest // of saveInBackground, until its snapshot is complete
    {
        std::filesystem::path bundle;
        SaveDone done;
        std::optional<UsbVolume> volume;
    };
    void startSave();                // the request: its UI-thread half, then the worker
    void completeSave(bool notify, bool leaving = false); // whatever is asked for or in flight, here
    void restored(std::filesystem::path copy); // the autosave copy unsaved changes came from ("" = none)
    // The project is an import never saved: `bundle`, in `folder`, has its name and its source files. The first save
    // takes them along, and the autosave copy holds them for the next start.
    void imported(TemporaryFolder folder, std::filesystem::path bundle);

    Config config_;
    std::shared_ptr<const SavePlace> place_; // never null
    std::vector<std::filesystem::path> stickProjects_; // the boot stick's, as it lists them; empty: no boot stick
    std::filesystem::path insideProjects_;             // the internal storage's; empty: SAVE TO is not offered
    edit::CommandBus bus_;
    services::store::Resume resume_;
    // An import not saved yet, until it is or another project is open. It outlives the autosave, which reads it.
    TemporaryFolder imported_;
    std::filesystem::path importedBundle_;
    services::store::Autosave autosave_;
    std::filesystem::path bundle_;
    std::optional<UsbVolume> usbVolume_;
    std::string usbManifest_;
    std::string name_ = "Untitled";
    services::store::Selection selection_ {};
    services::store::Autosave::Protection protection_ {};
    std::bitset<base::kScenes> unread_ {}; // scene chunks the bundle holds that the project was not read from whole
    std::optional<std::set<std::filesystem::path>> unreadFiles_ {}; // all they can name (store::OpenedProject)
    std::filesystem::path restoredFrom_;   // the autosave copy the unsaved changes were restored from
    // The file's values this build does not name, per chunk (store::OpenedProject::unknownValues): a save that rewrites
    // a chunk replaces its values by the defaults the model holds.
    std::array<int, 1 + base::kScenes> unknownValues_ {};
    int replacedByLastSave_ = 0;
    bool leftByLastSave_ = false;
    std::vector<std::string> missingInLastSave_;
    int withoutRoomInLastSave_ = 0;
    std::vector<std::string> olderInLastSave_;
    bool fileEditInProgress_ = false;
    std::shared_ptr<std::atomic<bool>> stopEdit_;
    std::string startNotice_;
    bool diskNeedsCheck_ = false;
    std::function<void(const base::Result<void>&)> recoveryDone_; // of writeRecovery, while its copy is written
    std::function<void(const base::Result<void>&)> recoveryNext_; // while an older copy is
    BeforeSave beforeSave_;
    Companions companions_;
    Samples samples_;
    PluginFiles pluginFiles_;
    double startedMs_ = 0;
    bool settled_ = false;
    bool playing_ = false; // at the last frame
    std::uint64_t saveSerial_ = 0, savesEnded_ = 0;
    std::optional<SaveRequest> request_;
    std::unique_ptr<SaveJob> job_;
};
} // namespace app
