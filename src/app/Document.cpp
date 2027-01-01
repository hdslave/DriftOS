#include "app/Document.h"

#include "app/SettingsValues.h"
#include "base/Log.h"
#include "base/StickFolders.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "base/threads/Spawn.h"
#include "model/Project.h"
#include "services/interop/sp16/EarlierRetrigs.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <numeric>
#include <system_error>
#include <utility>

namespace app
{
namespace fs = std::filesystem;
namespace store = services::store;

namespace
{
// A save into a bundle that was not there before it, failed: what the before-save hook wrote into it (the plug-in
// states) goes too, so no folder is left that looks like a project.
bool fresh(const fs::path& bundle)
{
    std::error_code ec;
    return ! fs::exists(bundle, ec) && ! ec;
}
void dropFresh(bool wasFresh, const fs::path& bundle)
{
    std::error_code ec;
    if (wasFresh && ! fs::exists(bundle / "manifest.cbor", ec) && ! ec) // never a project
        fs::remove_all(bundle, ec);
}
// Of a project that was never saved and that OPEN does not list.
constexpr const char* kInSystem = " It was never saved. Its copy is in the System/crashed folder of DriftOS's data.";
// A standby's failed write: `what` for the screen, the cause for the log.
base::Result<void> standbyFailure(const char* what, const base::Error& e)
{
    return base::Result<void>::failure(what, e.detail.empty() ? e.message : e.message + ": " + e.detail);
}

base::Result<base::os::OpenDirectory> openUsbVolume(const Document::UsbVolume& volume)
{
    auto directory = base::os::OpenDirectory::open(volume.directory.string());
    if (! directory || ! volume.identity || directory->identity() != *volume.identity)
        return base::Result<base::os::OpenDirectory>::failure(
            "The selected USB location is unavailable",
            volume.directory.string());
    return directory;
}

fs::path onUsb(const base::os::OpenDirectory& directory, const Document::UsbVolume& volume, const fs::path& bundle)
{
    const auto relative = bundle.lexically_relative(volume.directory);
    if (relative.empty() || *relative.begin() == "..")
        return {};
    return fs::path(directory.path()) / relative;
}

// A stock project that an earlier version imported, from the stock file that its bundle has.
void correctOlderImport(store::OpenedProject& opened, const fs::path& bundle)
{
    if (const int speeds = services::interop::sp16::correctRetrigSpeeds(opened, bundle); speeds > 0)
        APP_LOG_INFO("doc", "%d RETRIGGER speeds of an older import corrected", speeds);
}

// Whether a save of `dirty` writes chunk `i` of store::OpenedProject::unknownValues (0: project.cbor, 1 + s: scene s).
bool rewrites(const store::Dirty& dirty, std::size_t i)
{
    return i == 0 ? dirty.project : dirty.scenes.test(i - 1);
}
} // namespace

Document::Document(Config config)
    : config_(std::move(config)), resume_({systemDir(), systemDir() / "autosave"}),
      autosave_(bus_, {.folder = systemDir() / "autosave",
                       .idleIntervalMs = config_.autosaveIdleMs,
                       .threads = config_.threads,
                       .recordUntitled = [this] { return resume_.recordUntitled(); }})
{
    place_ = config_.place ? config_.place : std::make_shared<const SavePlace>(config_.bootUsbRoot);
    if (const auto& stick = config_.bootUsbRoot; ! stick.empty())
        stickProjects_ = {base::stick::player(stick, base::stick::kProjects),
                          base::stick::listed(stick, base::stick::kProjects)};
    if (place_->offered())
        insideProjects_ = base::stick::player(place_->inside(), base::stick::kProjects);
    bus_.history().setAppLimits();
    autosave_.setEnabled(config_.autosave);
    autosave_.onWritten = [this](const base::Result<void>& r)
    {
        if (r)
            APP_LOG_DEBUG("doc", "autosaved");
        if (auto done = std::exchange(recoveryDone_, nullptr))
            done(r);
    };
}

// A save between prepareSave() (UI thread) and finishSave() (UI thread); run() writes, on a worker or the caller.
struct Document::SaveJob
{
    std::shared_ptr<const model::Project> snapshot;
    fs::path bundle; // the document's file once written (SAVE AS, the first SAVE): a failed save leaves it as it was
    fs::path writeBundle; // on USB, reached through the held directory, even if the mount point is detached
    std::optional<UsbVolume> volume;
    std::optional<base::os::OpenDirectory> directory;
    std::optional<base::os::OpenDirectory> sourceDirectory;
    std::string manifest;
    std::uint32_t stamp = 0; // Autosave::stampOf the bundle written
    fs::path openBundle;
    Companions companions;
    std::optional<domain::projectSamples::Sources> samples; // the hook's
    domain::projectSamples::Collected collected;
    std::optional<domain::pluginFiles::Sources> plugged; // the hook's
    domain::pluginFiles::Collected pluggedIn;
    store::SaveOptions options;
    edit::DirtyChunks chunks {}; // taken from the bus: marked again when the save fails
    int replaced = 0;            // the open file's values this build does not name, in the chunks the save writes
    std::bitset<base::kScenes> written {}; // the scenes written from the snapshot (SaveOptions::written)
    std::uint64_t state = 0;     // the bus's state in the snapshot: the clean one once written
    store::Selection selection {};
    bool fresh = false, as = false, installed = false, replacedOpenUsb = false;
    bool withoutOpen = false; // saved inside while the open project's stick is out: what only that stick holds is left out
    SaveDone done;
    base::Result<void> result;
    // Someone waits for a SAVE: it works in the pieces of an autosave, a fifth of the time instead of a tenth.
    store::Pace pace {{.restNs = 1'200'000}};
    std::atomic<bool> finished {false}, leaving {false};
    base::os::Thread thread;

    void run(store::Resume& resume)
    {
        result = checkVolume();
        if (result && companions)
            options.folders.push_back(companions(*snapshot, openBundle));
        if (result && companions)
            result = checkVolume();
        if (samples || plugged)
            options.samples = [this](const fs::path& staging, const fs::path& kept)
            {
                if (samples)
                    collected = domain::projectSamples::collect(*snapshot, *samples, staging, kept, &leaving);
                if (plugged && ! options.folders.empty())
                    pluggedIn = domain::pluginFiles::collect(*snapshot, options.folders.back(), *plugged, staging, kept, &leaving);
                return collected.samples.empty() ? nullptr : &collected.samples;
            };
        if (result)
            result = store::saveBundle(*snapshot, writeBundle, options, &installed);
        if (installed)
            stamp = store::Autosave::stampOf(writeBundle);
        if (installed && volume)
        {
            manifest = store::bundleManifestId(writeBundle);
            if (result && manifest.empty())
                result = base::Result<void>::failure("Could not verify the project saved to USB", bundle.string());
        }
        if (result)
            result = checkVolume();
        if (! result && ! manifest.empty() && sourceDirectory)
        {
            // SAVE TO can reach the open bundle through a different held directory on the same stick.
            std::error_code ec;
            replacedOpenUsb = ! as || fs::equivalent(openBundle, writeBundle, ec);
        }
        if (result)
            (void) resume.markLoaded(bundle, selection, writeBundle, manifest);
        finished.store(true, std::memory_order_release);
    }

    base::Result<void> checkVolume() const
    {
        if (volume)
            if (auto mounted = openUsbVolume(*volume); ! mounted)
                return mounted.error();
        return {};
    }
};

std::string Document::seenAt(const fs::path& path)
{
    std::error_code ec;
    const auto status = fs::status(path, ec);
    if (! fs::exists(status))
        return {};
    if (fs::is_directory(status))
        if (auto id = store::bundleManifestId(path); ! id.empty())
            return id;
    const auto time = std::chrono::duration_cast<std::chrono::microseconds>(fs::last_write_time(path, ec).time_since_epoch());
    const auto bytes = fs::is_regular_file(status) ? fs::file_size(path, ec) : 0;
    return std::to_string(bytes) + " bytes, " + std::to_string(time.count());
}

void Document::RemoveFolder::operator()(const fs::path* folder) const
{
    std::error_code ec;
    fs::remove_all(*folder, ec);
    delete folder;
}

Document::~Document()
{
    completeSave(false); // the UI that asked is gone
}

void Document::restored(fs::path copy)
{
    restoredFrom_ = std::move(copy);
    autosave_.keepRecordingsFrom(restoredFrom_); // its own copies too, should the session end before a SAVE
}

void Document::target(fs::path bundle, std::optional<UsbVolume> volume, std::string manifest)
{
    bundle_ = std::move(bundle);
    usbVolume_ = std::move(volume);
    usbManifest_ = std::move(manifest);
    name_ = bundle_.empty() ? std::string("Untitled") : bundle_.stem().string();
    autosave_.setTarget(name_, bundle_);
    autosave_.setProtection(protection_);
    imported_.reset(); // the autosave no longer reads it
}

void Document::imported(TemporaryFolder folder, fs::path bundle)
{
    name_ = bundle.stem().string();
    imported_ = std::move(folder);
    importedBundle_ = std::move(bundle);
    autosave_.setImport(name_, importedBundle_);
}

std::vector<fs::path> Document::projectFolders() const
{
    auto folders = stickProjects_;
    if (! folders.empty())
        for (const auto& data : config_.olderData)
            folders.push_back(data / base::stick::kProjects);
    if (! place_->startedInside() && ! insideProjects_.empty())
        folders.push_back(insideProjects_);
    folders.push_back(dataProjectsDir());
    return folders;
}

fs::path Document::projectsDir() const
{
    const auto root = place_->root();
    if (root == place_->session()) // also without a start menu: both are empty
        return projectFolders().front();
    return root.empty() ? root : base::stick::player(root, base::stick::kProjects);
}

std::optional<Document::UsbVolume> Document::placeVolume() const
{
    const auto stick = place_->now().stick;
    if (! stick)
        return std::nullopt;
    UsbVolume volume {stick->mountPoint, std::nullopt};
    if (auto directory = base::os::OpenDirectory::open(stick->mountPoint))
        volume.identity = directory->identity();
    return volume;
}

bool Document::isIn(const fs::path& bundle, const std::vector<fs::path>& folders)
{
    const auto folder = bundle.parent_path().lexically_normal();
    return std::ranges::any_of(folders, [&](const fs::path& f) { return f.lexically_normal() == folder; });
}

std::optional<Document::UsbVolume> Document::externalVolume(const fs::path& bundle, bool available) const
{
    if (bundle.empty() || isIn(bundle, projectFolders()))
        return std::nullopt;
    const auto folder = bundle.parent_path();
    UsbVolume volume {folder, std::nullopt};
    if (available)
        if (auto directory = base::os::OpenDirectory::open(folder.string()))
            volume.identity = directory->identity();
    return volume;
}

base::Result<base::os::OpenDirectory> Document::openUsbProject() const
{
    auto directory = base::os::OpenDirectory::open(usbVolume_->directory.string());
    if (directory && ! usbManifest_.empty())
    {
        const auto path = onUsb(directory.value(), *usbVolume_, bundle_);
        if (! path.empty() && store::bundleManifestId(path) == usbManifest_)
            return directory;
    }
    return base::Result<base::os::OpenDirectory>::failure(
        "The open USB project is unavailable or has changed. Reconnect the stick that holds the open project.",
        bundle_.string());
}

base::Result<Document::Held> Document::holdSourceBundle() const
{
    if (! usbVolume_)
        return Held {sourceBundle(), {}};
    auto directory = openUsbProject();
    if (! directory)
        return directory.error();
    auto stick = std::make_shared<const base::os::OpenDirectory>(std::move(directory).value());
    return Held {onUsb(*stick, *usbVolume_, bundle_), stick};
}

bool Document::isCurrentBundle(const fs::path& bundle) const
{
    if (bundle_.empty())
        return false;
    std::error_code ec;
    return fs::equivalent(bundle, bundle_, ec) && (! usbVolume_ || openUsbProject());
}

std::string Document::recoveryWarning() const
{
    const auto& damaged = protection_.damagedChunks;
    if (damaged.none())
        return {};
    std::string parts = damaged[0] ? "project settings" : "";
    const auto scenes = damaged.count() - damaged[0];
    bool firstScene = true;
    for (std::size_t i = 1; i < damaged.size(); ++i)
        if (damaged[i])
        {
            if (! parts.empty())
                parts += ", ";
            if (firstScene)
                parts += scenes > 1 ? "scenes " : "scene ";
            firstScene = false;
            parts += std::to_string(i);
        }
    return "Damaged " + parts + ". Some data may be missing. " +
           (readOnly() ? "A newer version is required to save." : "Use SAVE AS with a new name.");
}

std::vector<std::string> Document::unreadParts() const
{
    std::vector<std::string> out;
    for (std::size_t i = 0; i < protection_.damagedChunks.size(); ++i)
        if (protection_.damagedChunks[i])
            out.push_back((i == 0 ? std::string("project settings") : "scene " + std::to_string(i)) + " (damaged)");
    if (const int n = std::accumulate(unknownValues_.begin(), unknownValues_.end(), 0); n > 0)
        out.push_back(std::to_string(n) + (n == 1 ? " parameter" : " parameters") + " of a newer version");
    return out;
}

// A project that was never saved and is not reopened goes where OPEN lists it. Returns what to tell the user.
// Renamed, not copied: that needs no room and cannot stop halfway. So the folder is the data folder's own: started from
// the boot menu, projectsDir() is another mount.
std::string Document::keepSetAside(const fs::path& copy) const
{
    const auto folder = dataProjectsDir();
    std::error_code ec;
    fs::create_directories(folder, ec);
    std::string name = "Recovered";
    for (int n = 2; fs::exists(folder / (name + ".sixteen"), ec); ++n)
        name = "Recovered " + std::to_string(n);
    const auto bundle = folder / (name + ".sixteen");
    fs::rename(copy, bundle, ec);
    if (ec)
        return kInSystem;
    fs::remove(bundle / store::Autosave::kHeaderFile, ec);
    fs::rename(pluginSessionDir(), bundle / "plugins", ec); // its plug-ins' states, where a SAVE puts them
    if (! ec)
        (void) base::os::syncRenamed((bundle / "plugins").string());
    (void) base::os::syncRenamed(bundle.string());
    (void) base::os::syncDirectory(folder.string());
    return " It was never saved, so it is in the project list as \"" + name + "\".";
}

std::vector<std::string> Document::start(double nowMs)
{
    std::vector<std::string> log;
    startedMs_ = nowMs;
    std::error_code ec;
    if (config_.bootUsbRoot.empty()) // on the stick the first save makes it
        fs::create_directories(projectsDir(), ec);
    auto folders = projectFolders();
    if (auto place = projectsDir(); ! place.empty() && std::ranges::find(folders, place) == folders.end())
        folders.push_back(std::move(place)); // the stick, for a DriftOS started inside
    for (const auto& folder : folders)
        if (folder != insideProjects_ || place_->insideReady())
            diskNeedsCheck_ |= store::AtomicWriter::recoverLeftovers(folder).needsDiskCheck; // a save the last session did not finish
    for (const auto& copies : {systemDir() / "autosave", systemDir() / "autosave" / "untitled"})
        diskNeedsCheck_ |= store::AtomicWriter::recoverLeftovers(copies).needsDiskCheck; // cut off while it replaced a copy
    if (diskNeedsCheck_)
        log.push_back(kCheckDisk);
    const auto d = resume_.atStartup(config_.resume, projectFolders());
    startNotice_ = d.message;
    if (! d.setAside.empty())
        startNotice_ += keepSetAside(d.setAside);
    else if (d.crashed && fs::is_regular_file(d.identity / "manifest.cbor", ec))
        startNotice_ += " You can open it from the project list, as it was last saved.";
    if (! startNotice_.empty())
        log.push_back(startNotice_);
    if (d.kind != store::StartupDecision::Kind::Resume)
    {
        blank();
        settled_ = true;
        log.push_back("new project");
        return log;
    }
    if (auto r = resume_.beginLoad(); ! r)
        log.push_back(r.error().message);
    const auto openingNs = base::os::monotonicNs();
    auto opened = store::openBundle(d.source);
    const auto openedNs = base::os::monotonicNs();
    resume_.endLoad(opened.ok());
    if (! opened)
    {
        const auto kept = resume_.setAside();
        blank();
        settled_ = true;
        startNotice_ = "The last project did not open: " + opened.error().message + ".";
        if (! kept.empty())
            startNotice_ += kInSystem;
        log.push_back(startNotice_ + " New project");
        return log;
    }
    protection_ = {opened->damagedChunks, opened->readOnly};
    unread_ = opened.value().unreadScenes;
    unknownValues_ = opened.value().unknownValues; // the file's (an autosave copy below marks the chunks it changes)
    unreadFiles_ = std::move(opened.value().unreadFiles);
    auto volume = externalVolume(d.identity, d.source == d.identity);
    auto manifest = volume ? store::bundleManifestId(d.source) : std::string {};
    target(d.identity, std::move(volume), std::move(manifest)); // before loading $Bundle samples
    if (! d.identity.empty())
        autosave_.refreshBase(d.source); // the resume copy's state while the project's stick is out
    const auto& home = d.identity.empty() ? place_->session() : d.identity;
    samplesOfInsideStart(*opened->project, home, disks());
    correctOlderImport(opened.value(), d.source);
    bus_.replaceProject(std::move(opened.value().project));
    APP_LOG_INFO("doc", "read in %lld ms, handed to the engine in %lld ms",
                 static_cast<long long>((openedNs - openingNs) / 1'000'000),
                 static_cast<long long>((base::os::monotonicNs() - openedNs) / 1'000'000));
    selection_ = d.selection;
    log.push_back("resumed " + (d.identity.empty() ? name_ : d.identity.string()));
    if (d.identity.empty())
        bus_.markModified(edit::DirtyChunks::all());
    for (const auto& w : opened.value().report.warnings)
        log.push_back(w);
    // An untitled project resumes directly from its autosave.
    fs::path restoredCopy = d.identity.empty() ? d.source : fs::path {};
    if (d.newerAutosave)
        if (auto copy = store::openBundle(*d.newerAutosave); copy.ok())
        {
            // A good autosave does not remove the protection on a damaged original.
            restoredCopy = *d.newerAutosave;
            samplesOfInsideStart(*copy->project, home, disks());
            correctOlderImport(copy.value(), d.source); // the copy has no source files
            protection_.damagedChunks |= copy->damagedChunks;
            protection_.readOnly |= copy->readOnly;
            // To save: the chunks the copy changes. A scene it holds as the bundle does is carried as it is, so one the
            // bundle's chunk could not give whole keeps what that chunk names (unread_), and so is the project chunk
            // (older builds open the project read-write while it is theirs). A scene the copy could not give whole is
            // the bundle's.
            auto changed = edit::DirtyChunks::all();
            auto& scenes = copy.value().project->scenes;
            for (std::size_t s = 0; s < changed.scenes.size(); ++s)
                if (copy.value().unreadScenes.test(s))
                {
                    scenes[s] = bus_.project().scenes[s];
                    copy.value().project->origin.stockRetrigs |= bus_.project().origin.stockRetrigs & (1 << s);
                    log.push_back("the autosave copy's scene " + std::to_string(s + 1) +
                                  " could not be read: the saved one is kept");
                }
            if (! d.identity.empty())
            {
                const auto& saved = bus_.project();
                for (std::size_t s = 0; s < changed.scenes.size(); ++s)
                    changed.scenes.set(s, scenes[s] != saved.scenes[s]);
                // The rest, as the project chunk holds it. The copy's scenes wait on the heap: all 16 are 4 MB, too
                // much for this frame, which every start reserves.
                auto own = std::make_unique<decltype(model::Project::scenes)>(std::move(scenes));
                scenes = saved.scenes;
                changed.project = *copy.value().project != saved;
                scenes = std::move(*own);
            }
            bus_.replaceProject(std::move(copy.value().project));
            bus_.markModified(changed);
            restored(*d.newerAutosave);
            log.push_back("restored the unsaved changes of the last session (autosave)");
        }
    bus_.restoreDirtyChunks({opened->migrated.project, opened->migrated.scenes});
    if (d.newerAutosave && restoredCopy.empty())
    {
        startNotice_ = "The unsaved changes of the last session could not be read.";
        log.push_back(startNotice_);
    }
    if (! restoredCopy.empty())
    {
        if (const auto header = store::Autosave::readHeader(restoredCopy))
        {
            protection_.damagedChunks |= header->protection.damagedChunks;
            protection_.readOnly |= header->protection.readOnly;
            if (d.identity.empty() && ! header->title.empty())
            {
                // Its source files, out of the copy: on a full disk the next one may be written without them.
                const auto folder = fs::path(base::os::tempDirectory()) /
                                    ("driftos-import-" + std::to_string(base::os::processId()));
                const auto bundle = folder / (header->title + ".sixteen");
                TemporaryFolder owner(new fs::path(folder));
                fs::create_directories(bundle, ec);
                fs::copy(restoredCopy / "source", bundle / "source",
                         fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
                if (ec)
                    log.push_back("the import's original could not be restored: " + ec.message());
                imported(std::move(owner), bundle);
            }
        }
        autosave_.setProtection(protection_);
    }
    return log;
}

void Document::setAutosave(const AutosaveChoice& choice) noexcept
{
    autosave_.setEnabled(choice.on);
    autosave_.setIdleInterval(choice.idleMs);
}

void Document::frame(double nowMs, bool playing)
{
    playing_ = playing;
    if (job_)
    {
        job_->pace.hurry(! playing || job_->leaving.load(std::memory_order_relaxed));
        if (job_->finished.load(std::memory_order_acquire))
            (void) finishSave(true);
    }
    if (recoveryDone_ || recoveryNext_)
        autosave_.hurry(! playing);
    bus_.flush();
    if (request_ && (! playing || (autosave_.standAside() && autosave_.snapshot().step())))
        startSave();
    // No copy while a save is written: it would carry the open file's name, which a SAVE AS leaves (only the new
    // name's copy is discarded when it finishes). The edits wait for the next tick after it.
    if (! fileEditInProgress_ && ! saving())
        autosave_.tick(nowMs, playing);
    if (recoveryNext_ && ! autosave_.writing() && ! fileEditInProgress_ && ! saving())
        writeRecovery(std::exchange(recoveryNext_, nullptr));
    if (! settled_ && ! saving() && nowMs - startedMs_ >= store::Resume::kSettleMs)
    {
        resume_.settle();
        settled_ = true;
    }
}

void Document::newProject()
{
    blank();
    resume_.forget();
}

void Document::blank()
{
    waitForSave();
    protection_ = {};
    unread_ = {};
    unreadFiles_.reset();
    restored({});
    unknownValues_ = {};
    selection_ = {};
    target({});
    bus_.replaceProject(nullptr);
}

base::Result<void> Document::open(const fs::path& bundle)
{
    waitForSave();
    auto prepared = readProject(bundle, projectFolders(), disks());
    return prepared ? applyOpen(std::move(prepared).value()) : prepared.error();
}

void Document::samplesOfInsideStart(model::Project& project, const fs::path& bundle, const Disks& disks)
{
    namespace stick = base::stick;
    if (disks.inside.empty())
        return;
    const auto below = bundle.lexically_relative(disks.stick);
    const bool onStick = ! below.empty() && *below.begin() != "..";
    services::library::SampleRoots roots;
    roots.externals["DriftOSInternalOlder"] = stick::listed(disks.inside, stick::kSamples);
    if (onStick)
        roots.externals["DriftOSBootSamples"] = stick::listed(disks.stick, stick::kSamples);
    const auto holds = [&](const std::string& path, const model::SampleRef& ref) {
        const auto file = services::library::resolveSamplePath(path, roots);
        std::error_code ec;
        if (! file || ! fs::is_regular_file(*file, ec))
            return false;
        const auto id = services::library::contentIdOfFile(*file);
        return id && id.value() == ref.id.substr(0, ref.id.find('#'));
    };
    for (auto& ref : project.samples)
        if (ref.path.starts_with(stick::kUsbOlder))
            if (auto here = std::string(stick::kInsideOlder) + ref.path.substr(stick::kUsbOlder.size());
                holds(here, ref) && ! (onStick && holds(ref.path, ref)))
                ref.path = std::move(here);
}

base::Result<Document::PreparedOpen> Document::readProject(const fs::path& bundle,
                                                           const std::vector<fs::path>& ownFolders,
                                                           const Disks& disks)
{
    std::optional<UsbVolume> volume;
    std::optional<base::os::OpenDirectory> directory;
    auto path = bundle;
    if (! bundle.empty() && ! isIn(bundle, ownFolders))
    {
        const auto folder = bundle.parent_path();
        auto parent = base::os::OpenDirectory::open(folder.string());
        if (! parent)
            return parent.error();
        volume = UsbVolume {folder, parent->identity()};
        path = onUsb(parent.value(), *volume, bundle);
        directory = std::move(parent).value(); // retain the mount while its files are read
    }
    auto opened = store::openBundle(path);
    if (! opened)
        return opened.error();
    samplesOfInsideStart(*opened->project, bundle, disks);
    correctOlderImport(opened.value(), path);
    auto manifest = volume ? store::bundleManifestId(path) : std::string {};
    return PreparedOpen {bundle, std::move(opened).value(), std::move(volume), std::move(manifest)};
}

base::Result<void> Document::applyOpen(PreparedOpen prepared)
{
    if (prepared.volume && ! openUsbVolume(*prepared.volume))
        return base::Result<void>::failure("The selected USB location is unavailable", prepared.bundle.string());
    waitForSave(); // it is of the project still open
    auto& opened = prepared.opened;
    protection_ = {opened.damagedChunks, opened.readOnly};
    unread_ = opened.unreadScenes;
    unreadFiles_ = std::move(opened.unreadFiles);
    restored({});
    unknownValues_ = opened.unknownValues;
    if (prepared.temporary) // opens as never saved
    {
        target({});
        imported(std::move(prepared.temporary), std::move(prepared.bundle));
    }
    else
        target(std::move(prepared.bundle), std::move(prepared.volume), std::move(prepared.manifest));
    bus_.replaceProject(std::move(opened.project));
    bus_.restoreDirtyChunks({opened.migrated.project, opened.migrated.scenes});
    selection_ = {};
    if (imported_)
        bus_.markModified(edit::DirtyChunks::all());
    else
        (void) resume_.markLoaded(bundle_, selection_, {}, usbManifest_);
    return {};
}

base::Result<void> Document::prepareSave(const fs::path& bundle, bool as, std::optional<UsbVolume> volume)
{
    waitForSave();
    replacedByLastSave_ = 0;
    leftByLastSave_ = false;
    missingInLastSave_.clear();
    withoutRoomInLastSave_ = 0;
    olderInLastSave_.clear();
    if (fileEditInProgress_)
        return base::Result<void>::failure("A file operation is still in progress");
    if (readOnly())
        return base::Result<void>::failure("This project is read-only because it was saved by a newer version");
    auto job = std::make_unique<SaveJob>();
    job->as = as;
    job->bundle = as ? bundle : bundle_;
    if (job->bundle.empty()) // never saved: Projects/<name>.sixteen, a free name
    {
        const auto folder = projectsDir();
        if (folder.empty())
        {
            const auto why = place_->problem(); // empty: it has just come back
            return base::Result<void>::failure(why.empty() ? "Try again" : std::string(why));
        }
        job->bundle = folder / (name_ + ".sixteen");
        const auto taken = [](const fs::path& there) { // also by a save that was cut off on this stick
            store::AtomicWriter::recover(there);
            return fs::exists(there);
        };
        for (int n = 2; taken(job->bundle); ++n)
            job->bundle = folder / (name_ + " " + std::to_string(n) + ".sixteen");
        if ((volume = placeVolume()))
        {
            volume->over = "";
            job->as = as = true;
        }
    }
    const bool inside = ! insideProjects_.empty() && job->bundle.parent_path() == insideProjects_;
    if (inside && ! place_->insideReady())
        return base::Result<void>::failure(SavePlace::kInsideGone);
    job->volume = as ? std::move(volume) : usbVolume_;
    job->writeBundle = job->bundle;
    job->openBundle = sourceBundle();
    if (usbVolume_)
    {
        auto directory = openUsbProject();
        if (! directory && ! (as && inside)) // INTERNAL is what is offered when that stick is out; else it has to come back
            return directory.error();
        job->withoutOpen = ! directory;
        job->openBundle = directory ? onUsb(directory.value(), *usbVolume_, bundle_) : fs::path {};
        if (! as)
        {
            job->volume->identity = directory->identity();
            job->writeBundle = job->openBundle;
        }
        if (directory)
            job->sourceDirectory = std::move(directory).value();
    }
    if (as && job->volume)
    {
        auto directory = openUsbVolume(*job->volume);
        if (! directory)
            return directory.error();
        job->writeBundle = onUsb(directory.value(), *job->volume, job->bundle);
        if (job->writeBundle.empty())
            return base::Result<void>::failure("The project is outside the selected USB folder");
        job->directory = std::move(directory).value();
    }
    if (as) // what a save that was cut off left there, before anything is taken for new
        store::AtomicWriter::recover(job->writeBundle);
    if (as && job->volume)
        if (const auto over = std::exchange(job->volume->over, std::nullopt); over && seenAt(job->writeBundle) != *over)
            return base::Result<void>::failure(over->empty() ? "There is a project with this name already"
                                                             : "The project on the USB stick changed. Save again.");
    job->fresh = fresh(job->writeBundle);
    if (protection_.damagedChunks.any() && (! as || ! job->fresh))
        return base::Result<void>::failure("Use SAVE AS with a new name to keep the original project.");
    if (beforeSave_)
        if (auto r = beforeSave_(job->writeBundle); ! r) // while bundle() is still the open file
        {
            dropFresh(job->fresh, job->writeBundle);
            // The project would name what is not there: nothing written, still to save. The hook's words, without the
            // code: it wrote to DriftOS's own folder, which need not be on the disk the save goes to.
            return base::Result<void>::failure(r.error().message, r.error().detail);
        }
    bus_.flush();
    job->chunks = bus_.takeDirtyChunks();
    if (! as) // SAVE AS: every chunk, a new file
        job->options.dirty = {job->chunks.project, job->chunks.scenes};
    if (imported_ || (as && bundle_.lexically_normal() != bundle.lexically_normal()))
        job->options.copyAssetsFrom = job->openBundle; // keep the open file's samples and source files
    // The chunks not written are carried over as they are, with any value this build does not name.
    for (std::size_t i = 0; i < unknownValues_.size(); ++i)
        if (rewrites(job->options.dirty, i))
            job->replaced += unknownValues_[i];
    // A chunk carried as it is may name files the project does not: the save keeps those the bundle held at OPEN.
    if (! as && unread_.any())
    {
        job->options.unreadScenes = unread_;
        job->options.unreadFiles = unreadFiles_;
    }
    job->options.written = &job->written;
    // The states the project names, each from where it is now (the session store, else the open bundle).
    job->companions = companions_;
    if (samples_.sources)
        job->samples = samples_.sources(bus_.project(), job->bundle);
    if (pluginFiles_.sources)
        job->plugged = pluginFiles_.sources(! job->samples || job->samples->copy);
    job->options.away = pluginFiles_.away;
    // A restored recording may exist only in the autosave. Finish its write before handing the paths to the worker.
    autosave_.waitForWrite();
    job->options.recordingsFrom = {autosave_.file(), restoredFrom_};
    job->state = bus_.beginCheckpoint();
    job->snapshot = autosave_.snapshot().take(); // what frame() has not copied yet is copied here
    job->selection = selection_;
    ++saveSerial_; // even a reported sync failure can leave a published bundle
    job_ = std::move(job);
    return {};
}

base::Result<void> Document::finishSave(bool notify)
{
    auto job = std::move(job_);
    ++savesEnded_;
    if (job->thread.joinable())
    {
        job->pace.hurry();
        job->thread.join();
        APP_LOG_DEBUG("doc", "save: %u rests, longest piece of work %u us", static_cast<unsigned>(job->pace.rests()),
                      static_cast<unsigned>(job->pace.longestUs()));
    }
    if (job->result)
    {
        protection_ = {};
        if (job->as || bundle_.empty())
            target(job->bundle, std::move(job->volume), std::move(job->manifest));
        else if (job->volume)
        {
            usbVolume_ = std::move(job->volume);
            usbManifest_ = std::move(job->manifest);
        }
        if (const auto& copied = job->collected; ! copied.samples.empty())
        {
            bus_.adoptSamplePaths(job->snapshot->samples, copied.samples);
            if (! job->options.dirty.project) // written all the same, to name them
                job->replaced += std::exchange(unknownValues_[0], 0);
        }
        if (samples_.saved)
            samples_.saved(bus_.project(), job->collected.paths);
        if (pluginFiles_.saved && job->plugged)
            pluginFiles_.saved(*job->plugged, job->pluggedIn);
        missingInLastSave_ = std::move(job->collected.missing);
        for (auto& name : job->pluggedIn.missing)
            missingInLastSave_.push_back(std::move(name));
        withoutRoomInLastSave_ = job->collected.noRoom + job->pluggedIn.noRoom;
        olderInLastSave_ = std::move(job->pluggedIn.older);
        unread_ &= ~job->written; // written from the project now (SAVE AS: every scene)
        if (unread_.none())
            unreadFiles_.reset();
        restored({});
        bus_.checkpointAt(job->state);
        autosave_.onSaved(bus_.dirty() ? bus_.dirtyChunks() : edit::DirtyChunks {}, job->stamp); // edits made meanwhile
        replacedByLastSave_ = job->replaced;
        leftByLastSave_ = job->withoutOpen;
        for (std::size_t i = 0; i < unknownValues_.size(); ++i) // the written chunks hold the defaults now
            if (rewrites(job->options.dirty, i))
                unknownValues_[i] = 0;
        if (! olderInLastSave_.empty())
            bus_.markModified({}); // what plays is not what the project has
    }
    else
    {
        replacedByLastSave_ = 0;
        bus_.restoreDirtyChunks(job->chunks);
        // The bundle may already have replaced the open USB project before sync or mount verification failed.
        if (job->replacedOpenUsb)
            usbManifest_ = std::move(job->manifest);
        dropFresh(job->fresh && ! job->installed, job->writeBundle);
        if (job->installed && ! job->as && (! usbVolume_ || openUsbProject()))
            autosave_.refreshBase(bundle_); // the recovery copy is newer than what is there now
    }
    if (notify && job->done)
        job->done(job->result);
    return job->result;
}

void Document::waitForSave(bool leaving) { completeSave(true, leaving); }

void Document::completeSave(bool notify, bool leaving)
{
    while (saving()) // again for a save that a completion asked for
    {
        if (request_)
        {
            if (! notify)
                request_->done = {};
            startSave();
        }
        if (job_ && leaving)
            job_->leaving.store(true, std::memory_order_relaxed);
        if (job_)
            (void) finishSave(notify);
    }
}

base::Result<void> Document::save()
{
    if (auto r = prepareSave({}, false); ! r)
        return r;
    job_->run(resume_);
    return finishSave(false);
}

base::Result<void> Document::saveAs(const fs::path& bundle)
{
    if (auto r = prepareSave(bundle, true); ! r)
        return r;
    job_->run(resume_);
    return finishSave(false);
}

void Document::saveInBackground(const fs::path& bundle, SaveDone done, std::optional<UsbVolume> volume)
{
    waitForSave();
    request_ = SaveRequest {bundle, std::move(done), std::move(volume)};
    if (! playing_ || fileEditInProgress_ || readOnly()) // (those two refuse it)
        startSave();
    else if (beforeSave_) // what it changes, before that is copied; the save asks it again and reports a failure
        (void) beforeSave_({});
}

void Document::startSave()
{
    auto request = std::move(*request_);
    request_.reset();
    if (auto r = prepareSave(request.bundle, ! request.bundle.empty(), std::move(request.volume)); ! r)
    {
        APP_LOG_WARN("doc", "save not started: %s (%s)", r.error().message.c_str(), r.error().detail.c_str());
        autosave_.snapshot().release();
        if (request.done)
            request.done(r);
        return;
    }
    job_->done = std::move(request.done);
    job_->pace.hurry(! playing_);
    auto body = [raw = job_.get(), &resume = resume_]
    {
        const store::Pace::Scope paced(raw->pace);
        raw->run(resume);
    };
    auto started = config_.threads != nullptr
                       ? base::threads::spawn(*config_.threads, base::threads::Role::Worker, body, "save")
                       : base::os::Thread::start({.name = "save"}, body);
    if (started)
        job_->thread = std::move(started.value());
    else
        job_->run(resume_); // no thread: written here, finished by the next frame()
}

void Document::moved(const fs::path& bundle)
{
    waitForSave();
    target(bundle, usbVolume_, usbManifest_);
    if (bus_.dirty())
        autosave_.setUnsaved(bus_.dirtyChunks()); // no copy under this name yet
    (void) resume_.markLoaded(bundle_, selection_, {}, usbManifest_);
}

void Document::endAutosave()
{
    autosave_.waitForWrite(); // its record of the project to reopen must not come after the exit's
    bus_.flush();
    if (! bus_.dirty())
        autosave_.tick(0, false); // all undone since: no copy of it stays
}

void Document::shutdown()
{
    completeSave(false, true); // no screen to tell
    endAutosave();
    if (bus_.dirty())
    {
        if (auto r = autosave_.writeBlocking(); ! r)
            APP_LOG_ERROR("doc", "autosave at shutdown: %s", r.error().message.c_str());
        else
            APP_LOG_INFO("doc", "unsaved changes kept in %s", autosave_.file().string().c_str());
    }
    if (auto r = resume_.updateSelection(selection_); ! r)
        APP_LOG_WARN("doc", "resume state at shutdown: %s", r.error().message.c_str());
    resume_.settle(); // a clean exit is not an early one
}

void Document::writeRecovery(std::function<void(const base::Result<void>&)> done)
{
    if (! settled_)
    {
        resume_.settle(); // whoever asks works with the project: it did not stop the program as it opened
        settled_ = true;
    }
    if (autosave_.writing()) // an older copy, slow on purpose while music plays: what changed since goes into the next
    {
        if (recoveryNext_)
            done = [first = std::move(recoveryNext_), second = std::move(done)](const base::Result<void>& r) {
                first(r);
                second(r);
            };
        recoveryNext_ = std::move(done);
        return;
    }
    autosave_.waitForWrite(); // none runs: a snapshot that was being taken for one goes
    if (beforeSave_)
        if (auto states = beforeSave_(bundle_); ! states) // the rest is still worth its copy
            done = [done = std::move(done), states](const base::Result<void>&) { done(states); };
    bus_.flush();
    recoveryDone_ = std::move(done);
    if (! autosave_.writeNow())
        if (auto nothing = std::exchange(recoveryDone_, nullptr))
            nothing({});
}

void Document::finishSoon()
{
    if (stopEdit_)
        stopEdit_->store(true, std::memory_order_relaxed);
    if (job_)
        job_->leaving.store(true, std::memory_order_relaxed);
}

void Document::setFileEditInProgress(bool active, std::shared_ptr<std::atomic<bool>> stop)
{
    if (active)
    {
        waitForSave(); // the file operation must not meet a save's writes
        autosave_.waitForWrite();
    }
    else if (! usbVolume_ || openUsbProject()) // not another stick's project of the same name
        autosave_.refreshBase(bundle_);
    fileEditInProgress_ = active;
    stopEdit_ = std::move(stop);
}

void Document::sampleLinksUpdated(const fs::path& bundle, const std::string& before, const std::string& after)
{
    if (bundle_.empty() || bundle_ != bundle || before.empty() || after.empty())
        return;
    if (usbVolume_)
    {
        if (usbManifest_ != before)
            return;
        usbManifest_ = after;
        if (openUsbProject())
            autosave_.refreshBase(bundle_);
        (void) resume_.markLoaded(bundle_, selection_, {}, usbManifest_);
    }
    unknownValues_[0] = 0; // scene chunks were carried over unchanged
}

base::Result<void> Document::prepareStandby(bool powerOff)
{
    if (fileEditInProgress_ && ! powerOff)
        return base::Result<void>::failure("A file operation is still in progress");
    waitForSave(true); // a failed save stays unsaved: written below
    endAutosave();
    if (bus_.dirty())
        if (auto r = autosave_.writeBlocking(); ! r)
            return standbyFailure("Could not write the unsaved changes", r.error());
    if (auto r = resume_.saveForStandby(bundle_, selection_, bus_.dirty()); ! r)
        return standbyFailure("Could not write the resume state", r.error());
    return {};
}

std::string Document::describe() const
{
    const auto seconds = std::lround(autosave_.idleInterval() / 1000.0);
    return name_ + (bundle_.empty() ? std::string(" (never saved)") : " at " + bundle_.string()) +
           (bus_.dirty() ? ", unsaved changes" : ", saved") + (readOnly() ? ", read-only" : "") + ", undo " +
           std::to_string(bus_.history().undoDepth()) + ", autosave " +
           (autosave_.enabled() ? "after " + std::to_string(seconds) + " s" : "off") + "\n";
}
} // namespace app
