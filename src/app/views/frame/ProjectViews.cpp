// PROJECT / OPEN / DELETE (PRJ-001…061): the screens' ProjectSource over app::Document (the open document: open,
// save, save as, create) and domain::projects (the projects folder: list, rename, duplicate, delete into the trash).
// SAVE AS PACKAGE writes <name>.tpkg in the stock projects folder on the chosen volume or beside desktop projects
// (domain/Packages). For DriftOS it writes <name>.driftos beside the bundles of the place the player chooses, with the
// plug-ins (domain/DriftPackage), and OPEN offers to install those that are not there.
// OPEN lists the packages too and imports one as a new project (the samples of a .tpkg into
// Samples/[Imported]/<name>/), and the stock .prj / .tpkg files of the unit's
// stock disk (INTERNAL), the removable volumes (a stick from the stock firmware) and the projects folder: OPEN imports
// a .prj as a new project, its samples used where they are. A freesp16 v1 bundle (V1 badge) opens by importing its
// stock source again. When the copy of either cannot be saved (a full or read-only disk), the project opens unsaved,
// with a notice; a package or another app's project is refused. SAVE TO USB saves the bundle into the
// stock software's projects folder too (the open file from then on), and OPEN lists the bundles there and in the
// folders of earlier versions with the stick's badge. SAVE, SAVE AS and SAVE AS PACKAGE write in the
// background. OPEN reads and imports on a worker before replacing the current document. OPEN and CREATE NEW are
// refused while a take is armed, recording or finishing (AppContext::projectChangeBlocked), and IMPORT SCENE while
// its scene has such a take or an unsaved one (sceneImportBlocked).
// Without a document (tests, a tool) the "project" view is not registered and the screens show their unavailable
// state.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/PluginReleases.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SampleVolumes.h"
#include "app/UiRouter.h"
#include "app/views/frame/Exports.h"
#include "app/views/frame/FrameParts.h"
#include "domain/DriftPackage.h"
#include "domain/LibraryFiles.h"
#include "domain/Packages.h"
#include "domain/Performer.h"
#include "domain/ProjectSamples.h"
#include "domain/Projects.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "hal/Platform.h"
#include "gui/screens/project/ProjectSource.h"
#include "model/Project.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Pace.h"
#include "services/universal/Universal.h"

#include "base/Limits.h"
#include "base/Log.h"
#include "base/StickFolders.h"
#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <set>
#include <system_error>

namespace app::frame
{
namespace
{
std::string stockSaveMessage(const domain::packages::Saved& saved)
{
    std::string text = saved.omittedBars ? "Stock plays bars 1–4 only. Saved " : "Saved ";
    text += saved.file.filename().string();
    if (saved.missing > 0)
        text += " (" + std::to_string(saved.missing) + " missing sample" + (saved.missing > 1 ? "s" : "") +
                " left out)";
    if (saved.lost > 0)
        text += ". Stock leaves out " + std::to_string(saved.lost) + (saved.lost > 1 ? " settings" : " setting");
    if (saved.foreignLost > 0)
        text += ". EMBER16 cannot hold " + std::to_string(saved.foreignLost) + (saved.foreignLost > 1 ? " changes" : " change");
    if (saved.inlineOnly)
        text += ". Saving in stock may remove DriftOS extras.";
    return text;
}

// What an import left out or could not match, for the screen. The bundle keeps the whole report.
void addNotices(std::string& text, const services::interop::sp16::MigrationReport& report)
{
    for (const auto& notice : report.notices())
        text += (text.empty() ? "" : " ") + notice;
}

namespace fs = std::filesystem;
namespace drift = domain::driftPackage;
namespace pj = domain::projects;
namespace sp = services::interop::sp16;
using gui::screens::PackagePlugins;
using gui::screens::PackageRequest;
using gui::screens::PackageResult;
using gui::screens::PackageTarget;
using gui::screens::ProjectEntry;
using gui::screens::ProjectSort;
using gui::screens::SaveTarget;

// A bundle's size includes its local assets. A link inside it does not count towards the total.
std::optional<std::uintmax_t> projectSize(const fs::path& path)
{
    std::error_code ec;
    if (! fs::is_directory(path, ec))
    {
        const auto bytes = fs::file_size(path, ec);
        return ec ? std::nullopt : std::optional(bytes);
    }
    std::uintmax_t bytes = 0;
    for (fs::recursive_directory_iterator it(path, ec), end; ! ec && it != end; it.increment(ec))
    {
        if (fs::is_regular_file(it->symlink_status(ec)))
        {
            const auto size = it->file_size(ec);
            if (ec)
                return std::nullopt;
            bytes += size;
        }
        if (ec)
            return std::nullopt;
    }
    return ec ? std::nullopt : std::optional(bytes);
}

// SAVE's message when the file held parameters a newer version wrote, in what the save rewrote: they are their
// defaults now (app::Document::replacedByLastSave). Empty: nothing to say.
std::string replacedMessage(int n)
{
    if (n <= 0)
        return {};
    return n == 1 ? "1 parameter this version does not know was replaced by its default."
                  : std::to_string(n) + " parameters this version does not know were replaced by their defaults.";
}

// SAVE's message for samples that are not in the project: `missing` were not found, `older` could not replace the copies
// that it has, and `left` do not fit on `disk`.
std::string samplesMessage(const std::vector<std::string>& missing, const std::vector<std::string>& older, int left,
                           std::string_view disk)
{
    std::string text;
    const auto name = [&text](const char* what, const std::vector<std::string>& files) {
        constexpr std::size_t kNamed = 3; // the message's room
        for (std::size_t i = 0; i < std::min(files.size(), kNamed); ++i)
            text += (i == 0 ? what : ", ") + files[i];
        if (files.size() > kNamed)
            text += " and " + std::to_string(files.size() - kNamed) + " more";
        if (! files.empty())
            text += ". ";
    };
    name("Not found, so not in the project: ", missing);
    name("Not copied, so the project keeps its older version of ", older);
    if (left == 1)
        text += "1 sample does not fit on " + std::string(disk) + ". The project plays it from where it is.";
    else if (left > 1)
        text += std::to_string(left) + " samples do not fit on " + std::string(disk) +
                ". The project plays them from where they are.";
    return text;
}

class DocumentProjects final : public gui::screens::ProjectSource, public std::enable_shared_from_this<DocumentProjects>
{
public:
    DocumentProjects(Document& doc, SampleHost* samples, AppContext& context)
        : doc_(doc), samples_(samples), context_(context)
    {
    }

    std::vector<ProjectEntry> list(ProjectSort sort) override
    {
        recoverSticks();
        tidyImported();
        return scanProjects(doc_.projectFolders(), doc_.place().inside(), doc_.place().session(), stockVolumes(), sort);
    }

    void requestList(ProjectSort sort, bool scenes, Listed done) override
    {
        if (! samples_)
            return ProjectSource::requestList(sort, scenes, std::move(done));
        if (! samples_->workers().threads())
        {
            if (context_.host)
                context_.host->showToast("No project worker available");
            return done({});
        }

        if (! scenes)
            recoverSticks(); // here: on the worker it could meet a save
        tidyImported();
        // Snapshot the locations here. The worker owns its paths and never touches the document,
        // the platform's volume list, or a screen that may have closed by the time it finishes.
        auto rows = std::make_shared<std::optional<std::vector<ProjectEntry>>>();
        samples_->workers().run([rows, sort, scenes, folders = scenes ? sceneFolders() : doc_.projectFolders(),
                                 inside = doc_.place().inside(), session = doc_.place().session(),
                                 volumes = stockVolumes()] {
            try
            {
                rows->emplace(scenes ? scanScenes(folders, volumes)
                                     : scanProjects(folders, inside, session, volumes, sort));
            }
            catch (...)
            {
                APP_LOG_WARN("project", "Could not read the project list");
            }
        }, [weak = weak_from_this(), rows, done = std::move(done)] {
            if (auto self = weak.lock())
            {
                if (! *rows && self->context_.host)
                    self->context_.host->showToast("Could not read the project list. Check storage and refresh.");
                done(*rows ? std::move(rows->value()) : std::vector<ProjectEntry> {});
            }
        });
    }

    // The session's own folders (including the bound data folder) are scanned before onUsb skips duplicate paths.
    // Only a USB start gives those folders a stick label. SAVE TO can point at a different disk.
    static std::vector<ProjectEntry> scanProjects(const std::vector<fs::path>& folders, const fs::path& inside,
                                                  const fs::path& session, const std::vector<hal::Volume>& volumes,
                                                  ProjectSort sort)
    {
        std::string bootStickLabel;
        if (! session.empty() && session != inside)
        {
            const auto stick = std::ranges::find_if(volumes, [&](const auto& v) {
                return v.removable && fs::path(v.mountPoint).lexically_normal() == session;
            });
            bootStickLabel = stick == volumes.end() ? "USB" : volumeDisplayLabel(*stick);
        }
        std::vector<ProjectEntry> out;
        std::set<fs::path> listed;
        for (const auto& local : folders)
        {
            if (! listed.insert(local.lexically_normal()).second)
                continue;
            const bool internal = ! inside.empty() && local.parent_path().parent_path() == inside;
            const auto label = internal ? std::string_view {} : std::string_view(bootStickLabel);
            for (auto& info : pj::list(local))
            {
                ProjectEntry e;
                e.name = info.name;
                e.sequence = info.modifiedSeconds;
                e.scenes = info.scenesWithContent;
                e.path = info.path.string();
                e.bootStickLabel = label;
                if (info.v1)
                {
                    e.v1 = true;
                    e.location = "V1";
                }
                else if (internal)
                    e.location = "INTERNAL";
                else if (local != folders.front())
                    e.location = local == folders.back() ? "LIBRARY" : "OLDER";
                out.push_back(std::move(e));
            }
            for (auto& pkg : packages(local))
            {
                pkg.bootStickLabel = label;
                out.push_back(std::move(pkg)); // OPEN imports a package as a new project
            }
        }
        // Document listed the boot stick's old Projects folder as spelled on disk. On FAT, foldersOn's
        // default spelling can open that same folder a second time (for example, PROJECTS).
        if (! bootStickLabel.empty())
            listed.insert((session / pj::kUsbProjectsFolder).lexically_normal());
        for (auto& usb : onUsb(volumes, listed))
            out.push_back(std::move(usb)); // native USB bundles open and save in place
        for (auto& stock : stockOnVolumes(volumes)) // the stock disk's and sticks' projects and packages (PRJ-060)
            out.push_back(std::move(stock));
        // freesp16's and LiveSP16's projects (UNIVERSAL PROJECT LOADING)
        for (auto& other : otherApps(volumes, folders.back()))
            out.push_back(std::move(other));
        // The boot stick's projects folder is also in the stock package scan.
        listed.clear();
        std::erase_if(out, [&](const ProjectEntry& entry) {
            return ! listed.insert(fs::path(entry.path).lexically_normal()).second;
        });
        for (auto& entry : out)
            entry.bytes = projectSize(entry.path);
        gui::screens::sortProjects(out, sort);
        return out;
    }
    const std::string& currentName() const override { return doc_.name(); }
    std::string currentPath() const override { return doc_.bundle().string(); }
    bool dirty() const override { return doc_.bus().dirty(); }
    void collectEdits() override
    {
        if (context_.plugins)
            context_.plugins->save(true);
    }
    bool hasFile() const override { return ! doc_.bundle().empty(); }
    bool untitled() const override { return doc_.untitled(); }
    bool offersInternal() const override { return doc_.place().offered(); }
    bool savesToInternal() const override { return doc_.place().toInternal(); }
    bool exists(std::string_view name) override
    {
        std::error_code ec;
        return fs::exists(pj::bundleFor(doc_.projectsDir(), name), ec);
    }
    bool wouldReplace(SaveTarget target, std::string_view name) override
    {
        replaceOn_.reset();
        const auto place = placeOf(target);
        if (! place)
            return false;
        const auto bundle = pj::bundleFor(place->folder, name);
        recover(bundle);
        std::error_code ec;
        if (! fs::exists(bundle, ec) || doc_.isCurrentBundle(bundle))
            return false;
        replaceOn_ = Asked {bundle, place->usb, Document::seenAt(bundle)};
        return true;
    }
    std::vector<std::string> usbTargets(std::string& why) override
    {
        usbChoices_ = usbVolumes();
        usbChoice_.reset();
        std::vector<std::string> out;
        for (const auto& t : usbChoices_)
            out.push_back(t.badge);
        if (out.empty())
            why = "No USB stick: insert one to save to it";
        return out;
    }
    void chooseUsbTarget(int index) override
    {
        usbChoice_ = index >= 0 && static_cast<std::size_t>(index) < usbChoices_.size()
                         ? std::optional<UsbStick>(usbChoices_[static_cast<std::size_t>(index)])
                         : std::nullopt;
    }
    std::string saveProblem() override
    {
        const auto& place = doc_.place();
        return place.insideReady() ? std::string(place.problem()) : std::string {};
    }
    std::string validateName(std::string_view utf8) const override
    {
        const auto why = pj::validateName(utf8);
        return why ? std::string(*why) : std::string();
    }

    std::string blocked() const override
    {
        if (doc_.fileEditInProgress())
            return "A file operation is still in progress";
        return context_.projectChangeBlocked ? context_.projectChangeBlocked() : std::string();
    }
    std::string importBlocked(int scene) const override
    {
        if (auto why = fileBusy(); ! why.empty())
            return why;
        return context_.sceneImportBlocked ? context_.sceneImportBlocked(scene < 0 ? currentScene() : scene)
                                           : std::string();
    }
    bool unsavedTakes() const override { return context_.unsavedTakes && context_.unsavedTakes(); }

    std::string createNew() override
    {
        if (auto why = blocked(); ! why.empty())
            return why;
        doc_.newProject();
        ++revision_;
        return {};
    }

    void cancel() override
    {
        if (preparing_)
            return; // the new document has already replaced the old one
        openCancelled_ = true;
        if (stopReading_)
            stopReading_->store(true, std::memory_order_relaxed);
        if (context_.performer)
            context_.performer->endProjectOpen(false);
    }

    void cancelPackage() override
    {
        if (stopPackage_)
            stopPackage_->store(true, std::memory_order_relaxed);
    }

    // The sample workers also build WAVE tables. Poll after their completions and plug-in reconciles,
    // then wait for a later audio block to consume all the installs. Never join a worker on this path.
    void frame(double nowMs)
    {
        if (! preparing_)
        {
            if (samples_ != nullptr && context_.host != nullptr)
                if (auto text = samples_->differentSamples(); ! text.empty())
                    context_.host->showToast(std::move(text));
            return;
        }
        auto& job = *preparing_;
        if (doc_.bus().generation() != job.generation)
            return finishOpen(true, false);
        if (stopReading_ && stopReading_->load(std::memory_order_relaxed)) // POWER: it is open, and nobody will play it
            return finishOpen(false, true);

        auto& bridge = context_.engine->bridge();
        const auto pending = samples_->pool().pendingCount();
        if (! job.started)
        {
            job.started = nowMs;
            job.lastProgress = nowMs;
        }
        // Let a shrinking sample queue extend a slow USB load. A running audio callback
        // or a redraw alone cannot extend the wait, and there is still an overall deadline.
        if (pending < job.pending || (package_ && context_.plugins && ! context_.plugins->scanned())) // the first scan
            job.lastProgress = nowMs;
        job.pending = pending;
        const bool ready = samples_->workers().idle() &&
                           (! context_.plugins ||
                            (context_.plugins->projectReady() && (! package_ || context_.plugins->scanned())));
        if (! ready)
            job.afterBlock.reset();
        else if (! job.afterBlock)
            job.afterBlock = bridge.engineBlock();
        else if (bridge.drainedBlock() > *job.afterBlock && bridge.engineBlock() >= *job.afterBlock + 2)
        {
            const bool dropped = job.dropped != bridge.dropped();
            if (dropped)
                APP_LOG_WARN("project", "audio setup lost %llu bridge messages",
                             static_cast<unsigned long long>(bridge.dropped() - job.dropped));
            return finishOpen(false, dropped);
        }

        constexpr double kStallMs = 30000.0, kMaximumMs = 120000.0;
        if (nowMs - job.lastProgress >= kStallMs || nowMs - *job.started >= kMaximumMs)
        {
            APP_LOG_WARN("project", "audio setup timeout after %.0f ms, %zu pending samples, waiting for %s",
                         nowMs - *job.started, pending, ready ? "audio blocks" : "workers or plug-ins");
            finishOpen(false, true);
        }
    }

    void open(const ProjectEntry& entry, std::function<void(float)> progress,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        if (auto why = blocked(); ! why.empty())
            return done(false, why, {});
        if (doc_.saving())
            return done(false, "Wait for SAVE to finish", {});

        if (auto why = unavailable(entry, false); ! why.empty())
            return done(false, std::move(why), {});
        if (samples_ && ! samples_->workers().threads())
            return done(false, "No project worker available", {});
        const bool needsVolumes = entry.v1 || (entry.foreign &&
            (pj::extensionIs(entry.path, ".prj") || pj::extensionIs(entry.path, sp::kPackageExtension)));
        std::string noPlace; // why there is none for the copy that an import makes
        Place place;
        if (entry.foreign || entry.v1)
        {
            auto there = placeOf(SaveTarget::SaveAs);
            if (there)
                place = std::move(there).value();
            else
                noPlace = there.error().message;
        }
        else
            place.folder = doc_.projectsDir();
        stopReading_ = std::make_shared<std::atomic<bool>>(false);
        const bool playing = context_.engine != nullptr && context_.engine->playing();
        auto load = [entry, playing, stop = stopReading_, folders = doc_.projectFolders(), disks = doc_.disks(), place, noPlace,
                     disk = sampleDisk(), unsavedFolder = importFolder(), projectsDisk = projectsDisk(),
                     volumes = needsVolumes ? stockVolumes() : std::vector<hal::Volume> {},
                     roots = sampleRoots()]() mutable
            -> base::Result<LoadedProject> {
            Unsaved unsaved {std::move(unsavedFolder), projectsDisk};
            unsaved.why = std::move(noPlace);
            unsaved.stop = stop.get();
            unsaved.playing = playing;
            if (place.usb)
                if (const auto there = openStick(*place.usb); ! there)
                    return there.error();
            auto path = projectToRead(entry, folders, place.folder, volumes, roots, disk, unsaved);
            if (! path)
                return path.error();
            // The temporary folder counts as a projects folder: it is not a USB volume.
            folders.push_back(unsaved.folder);
            auto prepared = Document::readProject(path.value(), folders, disks);
            if (! prepared)
            {
                if (unsaved.package) // what was just unpacked is no project
                    removeUnpacked(*unsaved.package);
                return prepared.error();
            }
            if (place.usb)
                if (const auto still = openStick(*place.usb); ! still)
                {
                    if (unsaved.package)
                        removeUnpacked(*unsaved.package);
                    return still.error();
                }
            prepared->temporary = std::move(unsaved.owner);
            roots.bundle = path.value();
            auto missing = domain::libraryFiles::missingSamples(*prepared->opened.project, roots);
            return LoadedProject {std::move(prepared).value(), std::move(missing), std::move(unsaved.notice),
                                  std::move(unsaved.package)};
        };
        if (progress)
            progress(0.0f);
        // OPEN confirms discarding only the edits present at the start. Recording or another callback can
        // still change the current project while the worker is reading.
        auto finish = [entry, generation = doc_.bus().generation(), state = doc_.bus().history().state(),
                       progress = std::move(progress), done = std::move(done)](
                          DocumentProjects& self, base::Result<LoadedProject> loaded) mutable {
            ++self.revision_;
            const auto fail = [&](std::string why) {
                if (self.samples_)
                    self.doc_.setFileEditInProgress(false);
                if (self.context_.performer)
                    self.context_.performer->endProjectOpen(false);
                if (loaded)
                    self.forget(loaded->package);
                done(false, std::move(why), {});
            };
            if (! loaded)
            {
                const auto& error = loaded.error();
                APP_LOG_WARN("project", "could not open %s: %s (%s)", entry.name.c_str(), error.message.c_str(),
                             error.detail.c_str());
                // An import that met a disk error: the project and the reason, not the file it was writing.
                const bool imported = entry.foreign || entry.v1;
                return fail(imported && error.code != 0
                                ? "Could not import " + entry.name + ": " +
                                      base::os::systemReason(error.code, self.projectsDisk())
                                : error.message);
            }
            if (self.context_.projectChangeBlocked)
                if (auto why = self.context_.projectChangeBlocked(); ! why.empty())
                    return fail(std::move(why));
            if (auto why = self.unavailable(entry, false); ! why.empty())
                return fail(std::move(why));
            const auto& bus = self.doc_.bus();
            if (bus.generation() != generation || bus.history().state() != state)
                return fail("The current project changed while loading. Open the project again.");
            auto* engine = self.context_.engine;
            const auto dropped = engine ? engine->bridge().dropped() : 0;
            if (engine && engine->playing())
                engine->bridge().transport(engine::TransportCmd::HardStop);
            if (auto r = self.doc_.applyOpen(std::move(loaded->prepared)); ! r)
                return fail(r.error().message);

            self.told_ = {bus.generation(), {}, 0};
            self.package_ = std::move(loaded->package);
            if (self.package_ && self.context_.plugins != nullptr)
                self.context_.plugins->requestScan(); // for packagePlugins(), if there was none yet
            self.preparing_.emplace(Preparing {bus.generation(), dropped, {}, {}, std::move(progress),
                                                std::move(done), std::move(loaded->missing),
                                                std::move(loaded->notice)});
            if (! self.samples_ || ! engine || engine->bridge().engineBlock() == 0)
                return self.finishOpen(false, false); // offline, no running audio callback
            if (self.preparing_->progress)
                self.preparing_->progress(0.5f);
        };
        if (samples_ == nullptr)
            return finish(*this, load());

        doc_.setFileEditInProgress(true, stopReading_);
        openCancelled_ = false;
        if (context_.performer)
            context_.performer->beginProjectOpen();
        auto loaded = std::make_shared<std::optional<base::Result<LoadedProject>>>();
        samples_->workers().run([load = std::move(load), loaded]() mutable {
            try
            {
                loaded->emplace(load());
            }
            catch (...)
            {
                loaded->emplace(base::Result<LoadedProject>::failure("Could not open the project. Check storage."));
            }
        }, [weak = weak_from_this(), loaded, finish = std::move(finish)]() mutable {
            if (auto self = weak.lock())
            {
                // An import can still be finishing a write. Keep the edit lock until the worker returns,
                // but never install its project or navigate away after the user cancelled.
                if (self->openCancelled_)
                {
                    self->doc_.setFileEditInProgress(false);
                    if (const auto& opened = loaded->value())
                        self->forget(opened->package);
                }
                else
                    finish(*self, std::move(loaded->value()));
            }
        });
    }

    void checkSaveSamples(SampleCheck done) override
    {
        told_.missing.clear();
        if (auto why = fileBusy(); ! why.empty())
            return done(std::move(why), {});
        const auto& project = doc_.bus().project();
        if (! samples_ || project.samples.empty())
            return done({}, {});
        auto ids = domain::projectSamples::played(project);
        if (ids.empty())
            return done({}, {});
        auto held = doc_.holdSourceBundle();
        // SAVE AS to INTERNAL is still possible with the original stick out. Only loaded audio
        // can stand in for files that were in that bundle.
        auto check = [refs = project.samples, ids = std::move(ids), sources = samples_->sources(project, {}),
                      source = held ? std::move(held).value() : Document::Held {}]()
                      -> base::Result<std::vector<std::string>> {
            return domain::projectSamples::notFound(refs, ids, sources, source.bundle);
        };
        runFileJob<std::vector<std::string>>("Could not check the project's samples", std::move(check),
            [done = std::move(done), generation = doc_.bus().generation(), state = doc_.bus().history().state()](
                DocumentProjects& self, base::Result<std::vector<std::string>> result) {
                if (! result)
                    return done(result.error().message, {});
                if (self.doc_.bus().generation() != generation || self.doc_.bus().history().state() != state)
                    return done("The project changed. Save again.", {});
                // The dialog names these now. Still report a file lost between this check and the write.
                if (self.told_.project != generation)
                    self.told_ = {generation, {}, 0};
                self.told_.missing = result.value();
                done({}, std::move(result).value());
            });
    }

    // In the background (Document::saveInBackground): the SAVING popup stays up and the UI keeps running until the
    // bundle is written; `done` runs from a later frame.
    void save(SaveTarget target, const std::string& name, std::function<void(float)> progress,
              std::function<void(bool, std::string)> done) override
    {
        const auto asked = std::exchange(replaceOn_, std::nullopt);
        fs::path bundle; // empty: the current file
        std::optional<Document::UsbVolume> volume;
        if (target != SaveTarget::Save || ! hasFile())
        {
            if (auto why = validateName(name); ! why.empty())
                return done(false, why);
            auto place = placeOf(target); // on a stick, the bundle there becomes the open file
            if (! place)
                return done(false, place.error().message);
            volume = place->volume();
            bundle = pj::bundleFor(place->folder, name); // an existing one: the screen asked to replace
            const bool replace = isAsked(asked, bundle, place->usb);
            if (volume)
                volume->over = replace ? asked->seen : Document::seenAt(bundle);
            if (! replace)
            {
                if (asked && asked->file == bundle && asked->stick) // another stick is in its place
                    if (const auto still = openStick(*asked->stick); ! still)
                        return done(false, still.error().message);
                std::error_code ec;
                if (! doc_.isCurrentBundle(bundle) && (fs::exists(bundle, ec) || ec))
                    return done(false, "There is a project with this name already");
            }
        }
        if (progress)
            progress(0.0f);
        doc_.saveInBackground(bundle,
                              [this, what = bundle.empty() ? doc_.name() : name,
                               disk = diskOf(bundle.empty() ? doc_.bundle() : bundle), progress = std::move(progress),
                               done = std::move(done)](base::Result<void> r)
                              {
                                  if (progress)
                                      progress(1.0f);
                                  ++revision_;
                                  if (r)
                                      return done(true, savedMessage(disk));
                                  const auto& error = r.error();
                                  APP_LOG_WARN("project", "could not save %s: %s (%s)", what.c_str(),
                                               error.message.c_str(), error.detail.c_str());
                                  done(false, error.code == 0 ? error.message
                                                              : "Could not save " + what + ": " +
                                                                    base::os::systemReason(error.code, disk));
                              },
                              std::move(volume));
    }

    // Report omissions the confirmation did not cover. The next manual save checks all files afresh.
    std::string savedMessage(std::string_view disk)
    {
        if (told_.project != doc_.bus().generation())
            told_ = {doc_.bus().generation(), {}, 0};
        auto missing = doc_.missingInLastSave();
        std::erase_if(missing, [this](const auto& name) { return std::ranges::count(told_.missing, name) != 0; });
        told_.missing.clear();
        const int before = std::exchange(told_.left, doc_.withoutRoomInLastSave());
        const auto samples = samplesMessage(missing, doc_.olderInLastSave(), told_.left > before ? told_.left : 0, disk);
        auto text = doc_.leftByLastSave() ? std::string("Saved without the files that only the missing USB stick has.")
                                          : replacedMessage(doc_.replacedByLastSave());
        if (! text.empty() && ! samples.empty())
            text += " ";
        return text + samples;
    }

    bool wouldReplacePackage(PackageTarget target, std::string_view name) override
    {
        replaceOn_.reset();
        const auto destination = stockPlace(target);
        if (! destination)
            return false;
        const auto& folder = destination->folder;
        const auto file = folder / (std::string(name) + std::string(sp::kPackageExtension));
        std::error_code ec;
        if (folder.empty() || ! fs::exists(file, ec))
            return false;
        replaceOn_ = Asked {file, destination->mount, Document::seenAt(file)};
        return true;
    }

    void savePackage(const std::string& name, std::function<void(bool, std::string)> done,
                     PackageTarget target) override
    {
        if (auto why = fileBusy(); ! why.empty())
            return done(false, std::move(why));
        if (auto why = validateName(name); ! why.empty())
            return done(false, why);
        const auto asked = std::exchange(replaceOn_, std::nullopt);
        const auto destination = stockPlace(target);
        if (! destination)
            return done(false, destination.error().message);
        const auto& mount = destination->mount;
        const auto file = destination->folder / (name + std::string(sp::kPackageExtension));
        const bool replace = (target == PackageTarget::ReplaceProjects || target == PackageTarget::ReplaceUsb ||
                              target == PackageTarget::ReplaceInternal) && isAsked(asked, file, mount);
        const auto over = replace ? asked->seen : std::string {};
        if (samples_ != nullptr)
            doc_.setFileEditInProgress(true);
        auto* engine = context_.engine;
        const bool playing = engine != nullptr && engine->playing();
        auto pack = [name, over, mount, playing, folder = destination->folder, bundle = doc_.sourceBundle(),
                     roots = sampleRoots()](
                        const model::Project& project) -> base::Result<domain::packages::Saved> {
            services::store::Pace pace;
            pace.hurry(! playing);
            const services::store::Pace::Scope paced(pace);
            auto output = folder;
            std::optional<base::os::OpenDirectory> directory;
            std::optional<base::os::FolderLock> lock;
            if (mount)
            {
                auto mounted = openStockMount(*mount);
                if (! mounted)
                    return mounted.error();
                output = packageFolder(mounted->path());
                directory = std::move(mounted).value(); // the write stays on this mount if the path changes
                if (const auto made = base::os::makeDirectories(output.string()); ! made)
                    return base::Result<domain::packages::Saved>::failure("Could not make the stock projects folder on the selected disk",
                                                                          made.error().detail);
                // Serialize writers that share the same staging name. Check after taking the lock.
                auto acquired = base::os::FolderLock::acquire(output.string());
                if (! acquired)
                    return acquired.error();
                lock.emplace(std::move(acquired).value());
            }
            services::store::StagedFile::removeLeftovers(output, sp::kPackageExtension);
            if (const auto still = stillThere(output / (name + std::string(sp::kPackageExtension)), over, "package"); ! still)
                return still.error();
            auto saved = domain::packages::savePackage(
                project, name, output,
                [&roots](const model::SampleRef& ref) { return services::library::resolveSamplePath(ref.path, roots); },
                bundle);
            if (saved && mount)
            {
                // The package data has been synced. Persist the rename before reporting that it is safe to leave.
                for (const auto& made : {output, output.parent_path(), output.parent_path().parent_path()})
                    if (auto synced = base::os::syncDirectory(made.string()); ! synced)
                        return synced.error();
                if (const auto mounted = openStockMount(*mount); ! mounted)
                    return mounted.error();
            }
            return saved;
        };
        const auto disk = destination->internal ? kInternal : mount ? kUsbStick : projectsDisk();
        auto report = [done = std::move(done), what = "Could not save " + name, disk](
                          DocumentProjects& self, const base::Result<domain::packages::Saved>& result) {
            if (! result)
                return done(false, refusal(what, result.error(), disk));
            self.exported(done, stockSaveMessage(result.value()));
        };
        if (samples_ == nullptr)
            return report(*this, pack(doc_.bus().project()));
        auto snapshot = std::make_shared<const model::Project>(doc_.bus().project());
        auto result = std::make_shared<std::optional<base::Result<domain::packages::Saved>>>();
        samples_->workers().run([pack = std::move(pack), snapshot, result] { result->emplace(pack(*snapshot)); },
                                [weak = weak_from_this(), result, report = std::move(report)] {
                                    if (const auto self = weak.lock())
                                    {
                                        self->doc_.setFileEditInProgress(false);
                                        if (**result)
                                            ++self->revision_;
                                        report(*self, **result);
                                    }
                                });
    }

    bool wouldReplaceDriftPackage(SaveTarget target, std::string_view name) override
    {
        replaceOn_.reset();
        const auto place = placeOf(target);
        if (! place)
            return false;
        const auto file = place->folder / (std::string(name) + std::string(drift::kExtension));
        std::error_code ec;
        if (! fs::exists(file, ec))
            return false;
        replaceOn_ = Asked {file, place->usb, Document::seenAt(file)};
        return true;
    }

    void saveDriftPackage(const PackageRequest& request, std::function<void(PackageResult)> done) override
    {
        const auto asked = std::exchange(replaceOn_, std::nullopt);
        if (auto why = fileBusy(); ! why.empty())
            return done({false, std::move(why)});
        if (auto why = validateName(request.name); ! why.empty())
            return done({false, std::move(why)});
        if (doc_.readOnly()) // it would lose what this version does not know
            return done({false, "This project was saved by a newer version of DriftOS. Make the package there."});
        auto place = placeOf(request.place);
        if (! place)
            return done({false, place.error().message});
        const auto name = request.name + std::string(drift::kExtension);
        const bool replace = request.replace && isAsked(asked, place->folder / name, place->usb);

        drift::Source source;
        source.absent = doc_.unreadParts();
        if (auto why = addPlugins(source); ! why.empty()) // it can write the plug-ins' settings into the project
            return done({false, std::move(why)});
        auto held = doc_.holdSourceBundle();
        if (! held)
            return done({false, held.error().message});
        auto project = std::make_shared<const model::Project>(doc_.bus().project());
        source.bundle = held->bundle;
        if (samples_ != nullptr)
            source.samples = samples_->sources(*project, {});
        if (context_.plugins != nullptr)
            source.pluginFiles = context_.plugins->fileSources(true);
        source.recordings = {doc_.autosaveCopy()};
        source.version = APP_VERSION;
        source.anyway = request.anyway;
        const bool playing = context_.engine != nullptr && context_.engine->playing();
        auto settings = context_.plugins != nullptr ? context_.plugins->companionsOnWorker() : PluginHost::Companions {};
        stopPackage_ = std::make_shared<std::atomic<bool>>(false);
        runFileJob<drift::Saved>("Could not save the package",
            [name, playing, project, stop = stopPackage_, place = std::move(place).value(), source = std::move(source), stick = held->stick,
             settings = std::move(settings), over = replace ? asked->seen : std::string {}]() -> base::Result<drift::Saved> {
                services::store::Pace pace;
                pace.hurry(! playing);
                const services::store::Pace::Scope paced(pace);
                auto folder = place.folder;
                std::optional<base::os::OpenDirectory> directory;
                if (place.usb)
                {
                    auto mounted = openStick(*place.usb);
                    if (! mounted)
                        return mounted.error();
                    folder = packageFolder(mounted->path());
                    directory = std::move(mounted).value(); // the write stays on this mount if the path changes
                }
                if (const auto made = base::os::makeDirectories(folder.string()); ! made)
                    return made.error();
                const auto lock = base::os::FolderLock::acquire(folder.string());
                if (! lock)
                    return lock.error();
                if (const auto still = stillThere(folder / name, over, "package"); ! still)
                    return still.error();
                auto from = source;
                if (settings)
                    from.folders.push_back(settings(*project, from.bundle));
                auto saved = drift::save(*project, folder / name, from, stop.get());
                if (saved && place.usb)
                    if (const auto mounted = openStick(*place.usb); ! mounted)
                        return mounted.error();
                return saved;
            },
            [name, asked, done = std::move(done)](DocumentProjects& self, base::Result<drift::Saved> saved) {
                if (! saved)
                {
                    APP_LOG_WARN("project", "could not save %s: %s (%s)", name.c_str(), saved.error().message.c_str(),
                                 saved.error().detail.c_str());
                    return done({false, saved.error().message});
                }
                if (saved->file.empty())
                {
                    self.replaceOn_ = asked; // the answer about the file still holds
                    return done({false, {}, std::move(saved->missing)});
                }
                ++self.revision_;
                const auto left = saved->missing.size();
                self.exported([done](bool ok, std::string text) { done({ok, std::move(text)}); },
                              "Saved " + name + (left == 0 ? "" : " without what is missing"));
            }, stopPackage_);
    }

    PackagePlugins packagePlugins() override
    {
        PackagePlugins out;
        const auto* scanner = context_.plugins != nullptr ? context_.plugins->scanner() : nullptr;
        if (! package_ || scanner == nullptr)
            return out;
        for (const auto& p : package_->plugins)
        {
            const auto label = p.version.empty() ? p.name : p.name + " " + p.version;
            if (const auto* here = scanner->plugin(p.id))
            {
                if (here->info.version != p.version)
                    out.other.push_back(here->info.name + " " + here->info.version + " (saved with " + p.version + ")");
                continue;
            }
            out.offered.push_back(label);
            if (! p.sole || std::ranges::find(kPluginReleases, p.sha256) == std::end(kPluginReleases))
                out.unknown.push_back(label);
        }
        for (const auto& used : drift::used(doc_.bus().project()))
            if (scanner->plugin(used.id) == nullptr &&
                std::ranges::none_of(package_->plugins, [&](const auto& p) { return p.id == used.id; }))
                out.absent.push_back(used.name);
        return out;
    }

    void installPlugins(std::function<void(bool, std::string)> done) override
    {
        const auto* scanner = context_.plugins != nullptr ? context_.plugins->scanner() : nullptr;
        if (context_.plugins != nullptr)
            context_.plugins->followInstallFolder(); // a stick can have gone a moment ago
        if (! package_ || scanner == nullptr || context_.plugins->installFolder().empty())
            return done(false, "There is no Plugins folder");
        if (auto why = fileBusy(); ! why.empty())
            return done(false, std::move(why));
        std::vector<drift::Packed> plugins;
        for (const auto& p : package_->plugins) // a file can have several
            if (scanner->plugin(p.id) == nullptr &&
                std::ranges::none_of(plugins, [&](const auto& other) { return other.file == p.file; }))
                plugins.push_back(p);
        struct Installed
        {
            std::vector<std::string> names, errors;
        };
        const fs::path folder = context_.plugins->installFolder();
        std::optional<UsbStick> usb; // that the folder is on
        if (context_.platform != nullptr)
            for (auto& stick : usbSticks(context_.platform->storage().volumes()))
                if (services::library::sampleUnderRoot(folder.string(), stick.root.string()))
                    usb = std::move(stick);
        stopPackage_ = std::make_shared<std::atomic<bool>>(false);
        runFileJob<Installed>("Could not install the plug-ins",
            [plugins = std::move(plugins), stop = stopPackage_, package = package_->file, seen = package_->seen,
             playing = context_.engine != nullptr && context_.engine->playing(),
             folder, usb, abi = context_.plugins->abi()]() -> base::Result<Installed> {
                services::store::Pace pace {{.restNs = 1'200'000}};
                pace.hurry(! playing);
                const services::store::Pace::Scope paced(pace);
                if (Document::seenAt(package) != seen)
                    return base::Result<Installed>::failure("The package is no longer there. Open it again.");
                auto to = folder;
                std::optional<base::os::OpenDirectory> directory;
                if (usb)
                {
                    auto mounted = openStick(*usb);
                    if (! mounted)
                        return mounted.error();
                    to = fs::path(mounted->path()) / folder.lexically_relative(usb->root);
                    directory = std::move(mounted).value(); // nothing is written to its empty place once it is out
                }
                Installed out;
                for (const auto& p : plugins)
                {
                    const auto r = drift::install(package, p, to, abi, stop.get());
                    if (usb)
                        if (const auto still = openStick(*usb); ! still)
                        {
                            out.errors.push_back(still.error().message);
                            break;
                        }
                    if (r)
                        out.names.push_back(p.name);
                    else if (stop->load(std::memory_order_relaxed))
                        break;
                    else
                    {
                        APP_LOG_WARN("project", "%s is not installed: %s (%s)", p.name.c_str(), r.error().message.c_str(),
                                     r.error().detail.c_str());
                        out.errors.push_back(r.error().message);
                    }
                }
                return out;
            },
            [done = std::move(done)](DocumentProjects& self, base::Result<Installed> result) {
                if (! result)
                    return done(false, result.error().message);
                if (! result->names.empty() || ! result->errors.empty()) // an error can come after the last file
                    self.context_.plugins->rescan(); // the tracks that wait for them get them
                std::string text;
                for (const auto& name : result->names)
                    text += (text.empty() ? "Installed " : ", ") + name;
                for (const auto& error : result->errors)
                    text += (text.empty() ? "" : text.ends_with('.') ? " " : ". ") + error;
                done(result->errors.empty(), std::move(text));
            }, stopPackage_);
    }

    std::string sceneExportName(int scene) const override
    {
        const auto& p = doc_.bus().project();
        const int s = scene < 0 || scene >= base::kScenes ? currentScene() : scene;
        const auto& name = p.scenes[static_cast<std::size_t>(s)].name;
        return name.empty() ? "SCENE " + std::to_string(s + 1) : name;
    }
    bool wouldReplaceScene(std::string_view name) override
    {
        replaceOn_.reset();
        const auto usb = savingStick(doc_.place());
        const auto scenes = scenesFolder();
        const auto file = scenes / (std::string(name) + std::string(sp::kScenePackExtension));
        std::error_code ec;
        if (! usb || scenes.empty() || ! fs::exists(file, ec))
            return false;
        replaceOn_ = Asked {file, usb.value(), Document::seenAt(file)};
        return true;
    }
    void exportScene(const std::string& name, std::function<void(bool, std::string)> done, int scene,
                     bool replace) override
    {
        if (scene < 0)
            scene = currentScene();
        if (auto why = fileBusy(); ! why.empty())
            return done(false, std::move(why));
        auto saving = savingStick(doc_.place());
        if (! saving)
            return done(false, saving.error().message);
        auto scenes = scenesFolder();
        if (scenes.empty())
            return done(false, SavePlace::kNoInternal);
        const auto asked = std::exchange(replaceOn_, std::nullopt); // else the question was about another file
        replace = replace && isAsked(asked, scenes / (name + std::string(sp::kScenePackExtension)), saving.value());
        auto snapshot = std::make_shared<const model::Project>(doc_.bus().project());
        const bool playing = context_.engine != nullptr && context_.engine->playing();
        const auto disk = saving.value() ? kUsbStick : doc_.place().toInternal() ? kInternal : ownDisk();
        auto pack = [snapshot, scene, name, playing, over = replace ? asked->seen : std::string {}, roots = sampleRoots(),
                     usb = std::move(saving).value(),
                     folder = std::move(scenes)]() -> base::Result<domain::packages::Saved> {
            services::store::Pace pace;
            pace.hurry(! playing);
            const services::store::Pace::Scope paced(pace);
            auto output = folder;
            std::optional<base::os::OpenDirectory> held; // the write stays on this stick if another one takes its place
            if (usb)
            {
                auto mounted = openStick(*usb);
                if (! mounted)
                    return mounted.error();
                output = base::stick::player(mounted->path(), base::stick::kScenes);
                held.emplace(std::move(mounted).value());
            }
            static_cast<void>(base::os::makeDirectories(output.string()));
            services::store::StagedFile::removeLeftovers(output, sp::kScenePackExtension);
            if (const auto still = stillThere(output / (name + std::string(sp::kScenePackExtension)), over, "scene"); ! still)
                return still.error();
            auto saved = domain::packages::exportScene(
                *snapshot, scene, name, output,
                [&roots](const model::SampleRef& ref) { return services::library::resolveSamplePath(ref.path, roots); });
            if (saved && usb)
            {
                for (const auto& made : {output.parent_path(), output.parent_path().parent_path()}) // may be new
                    if (auto synced = base::os::syncDirectory(made.string()); ! synced)
                        return synced.error();
                if (const auto still = openStick(*usb); ! still)
                    return still.error();
            }
            return saved;
        };
        runFileJob<domain::packages::Saved>("Could not export the scene", std::move(pack),
            [done = std::move(done), what = "Could not export " + name,
             disk](DocumentProjects& self, base::Result<domain::packages::Saved> report) {
                if (! report)
                    return done(false, refusal(what, report.error(), disk));
                self.exported(done, stockSaveMessage(report.value()));
            });
    }
    std::vector<ProjectEntry> scenePacks() override
    {
        tidyImported();
        return scanScenes(sceneFolders(), stockVolumes());
    }
    static std::vector<ProjectEntry> scanScenes(const std::vector<fs::path>& folders,
                                                const std::vector<hal::Volume>& volumes)
    {
        std::vector<ProjectEntry> out;
        for (const auto& local : folders)
            for (auto& entry : filesIn(local, sp::kScenePackExtension))
            {
                entry.location = "LOCAL";
                out.push_back(std::move(entry));
            }
        std::set<fs::path> listed(folders.begin(), folders.end());
        for (const auto& volume : volumes)
        {
            auto mount = base::os::OpenDirectory::open(volume.mountPoint);
            if (volume.removable && ! mount)
                continue;
            for (const auto& root : sp::stockDiskRoots(volume.mountPoint))
            {
                const auto folder = base::stick::listed(root, base::stick::kScenes);
                std::error_code ec;
                if (! listed.insert(folder).second || fs::is_symlink(folder, ec))
                    continue;
                for (auto& entry : filesIn(folder, sp::kScenePackExtension))
                {
                    entry.external = volume.removable;
                    if (volume.removable)
                    {
                        const auto id = mount->identity();
                        entry.volumeId = {id.device, id.inode, id.mount};
                        entry.mount = volume.mountPoint;
                    }
                    entry.location = volumeDisplayLabel(volume);
                    out.push_back(std::move(entry));
                }
            }
        }
        for (auto& e : out)
        {
            e.bytes = projectSize(e.path);
            e.scenes = 1;
        }
        gui::screens::sortProjects(out, ProjectSort::Sequence);
        return out;
    }
    // Worker thread: the package's scene, its samples unpacked below `root`.
    template <class Disks>
    static base::Result<sp::ImportedScene> readScene(const ProjectEntry& entry, const fs::path& root, const Disks& disks)
    {
        using R = base::Result<sp::ImportedScene>;
        if (entry.mount.empty())
            return sp::importScenePackageFile(entry.path, root, disks);
        auto mount = base::os::OpenDirectory::open(entry.mount);
        if (! mount)
            return mount.error();
        const auto id = mount->identity();
        if (std::array {id.device, id.inode, id.mount} != entry.volumeId)
            return R::failure("The USB stick changed. Refresh the scene list.");
        const auto path = fs::path(entry.path).lexically_relative(entry.mount);
        if (path.empty() || *path.begin() == "..")
            return R::failure("The scene is outside the selected USB stick");
        return sp::importScenePackageFile(fs::path(mount->path()) / path, root, disks);
    }
    void importScene(const ProjectEntry& entry, std::function<void(bool, std::string)> done, int scene) override
    {
        if (scene < 0)
            scene = currentScene();
        if (scene >= base::kScenes)
            return done(false, "Invalid scene");
        if (auto why = importBlocked(scene); ! why.empty())
            return done(false, std::move(why));
        if (const auto why = doc_.place().problem(); ! why.empty())
            return done(false, std::string(why));
        const SaveFolder to(doc_.place(), sampleDisk()); // its samples go there
        const auto& bus = doc_.bus();
        const auto generation = bus.generation();
        const auto history = bus.history().state();
        runFileJob<sp::ImportedScene>("Could not import the scene",
            [entry, root = sampleDisk(), to, volumes = stockVolumes()]() -> base::Result<sp::ImportedScene> {
                if (const auto there = to.check(); ! there)
                    return there.error();
                auto scenePack = readScene(entry, root, stockDisksOf(entry.path, volumes));
                if (scenePack)
                    if (const auto still = to.check(); ! still)
                        return still.error();
                return scenePack;
            },
            [done = std::move(done), scene, name = entry.name, generation, history](
                DocumentProjects& self, base::Result<sp::ImportedScene> imported) {
                if (! imported)
                    return done(false, imported.error().message);
                const auto& current = self.doc_.bus();
                if (current.generation() != generation || current.history().state() != history)
                    return done(false, "The project changed while importing. Import the scene again.");
                if (auto why = self.importBlocked(scene); ! why.empty())
                    return done(false, std::move(why));
                if (self.context_.plugins != nullptr)
                    if (auto saved = self.context_.plugins->saveForEdit({.scene = scene}); ! saved)
                        return done(false, saved.error().message);
                bool pressureConflict = false;
                const bool changed = domain::packages::importScene(self.doc_.bus(), scene, *imported->project,
                                                                   &pressureConflict);
                if (pressureConflict)
                    return done(true, changed ? "Scene imported. Its aftertouch mappings conflict and are off."
                                              : "Scene already imported with its conflicting aftertouch mappings off.");
                if (! changed)
                    return done(true, "SCENE " + std::to_string(scene + 1) + " already holds " + name);
                auto text = "Imported " + imported->folder + " into SCENE " + std::to_string(scene + 1);
                if (const int missing = imported->report.counts.samplesMissing; missing > 0)
                    text += " (" + std::to_string(missing) + (missing == 1 ? " missing sample)" : " missing samples)");
                if (! imported->report.notices().empty())
                    text += ". Some of its EMBER16 settings are not used here.";
                done(true, std::move(text));
            });
    }

    // Validate on the message thread. Only the captured paths and identities go to the worker.
    using Removal = std::function<base::Result<void>()>;
    std::string prepareRemoval(const ProjectEntry& entry, Removal& job) const
    {
        if (auto why = fileBusy(); ! why.empty())
            return why;
        if (auto why = unavailable(entry, true); ! why.empty())
            return why;
        const fs::path path = pathOf(entry);
        if (path == doc_.bundle() || doc_.isCurrentBundle(path))
            return "The open project cannot be deleted";
        if (! pj::extensionIs(path, pj::kExtension))
            return "This project is read-only";
        const auto& inside = doc_.place().inside();
        const auto disk = entry.external ? fs::path(entry.mount)
                          : ! doc_.place().startedInside() && Document::isIn(path, {base::stick::player(inside, base::stick::kProjects)})
                              ? base::stick::listed(inside, base::stick::kPlayer)
                              : fs::path {};
        job = [entry, path, disk, trash = doc_.systemDir() / "trash",
               seen = entry.external ? entry.seen : Document::seenAt(path)]() -> base::Result<void> {
            const auto move = [&](const fs::path& root, const fs::path& file) -> base::Result<void> {
                std::error_code ec;
                if (seen.empty() || ! fs::is_directory(fs::symlink_status(file, ec)) || Document::seenAt(file) != seen)
                    return base::Result<void>::failure("The project changed. Refresh the project list.");
                return root.empty() ? pj::remove(file, trash) : domain::libraryFiles::trashProject(root, file);
            };
            if (! entry.external)
                return move(disk, path);
            auto held = base::os::OpenDirectory::open(entry.mount);
            if (! held)
                return held.error();
            const auto id = held->identity();
            if (std::array {id.device, id.inode, id.mount} != entry.volumeId)
                return base::Result<void>::failure(kChanged);
            // The original drive stays pinned across the rename, including the Trash destination.
            const fs::path root(held->path());
            return move(root, root / path.lexically_relative(disk));
        };
        return {};
    }
    bool remove(const ProjectEntry& entry, std::string& error) override
    {
        Removal job;
        if (auto why = prepareRemoval(entry, job); ! why.empty())
            return fail(error, std::move(why));
        const auto result = job();
        ++revision_;
        return result ? true : fail(error, result.error().message);
    }
    void requestRemove(const ProjectEntry& entry, std::function<void(bool, std::string)> done) override
    {
        Removal job;
        if (auto why = prepareRemoval(entry, job); ! why.empty())
            return done(false, std::move(why));
        runFileJob<void>("Could not move the project to the Trash", std::move(job),
            [done = std::move(done)](DocumentProjects& self, base::Result<void> result) {
                ++self.revision_;
                done(result.ok(), result ? std::string() : result.error().message);
            });
    }
    bool rename(const ProjectEntry& entry, const std::string& name, std::string& error) override
    {
        if (auto why = fileBusy(); ! why.empty())
            return fail(error, std::move(why));
        if (auto why = unavailable(entry, true); ! why.empty())
            return fail(error, std::move(why));
        const fs::path path = pathOf(entry);
        const bool current = doc_.isCurrentBundle(path);
        if (! current && path == doc_.bundle())
            return fail(error, "The open project volume has changed");
        const auto r = pj::rename(path, name);
        if (! r)
            return fail(error, r.error().message);
        if (current)
            doc_.moved(r.value());
        ++revision_;
        return true;
    }
    bool duplicate(const ProjectEntry& entry, std::string& error) override
    {
        if (auto why = fileBusy(); ! why.empty())
            return fail(error, std::move(why));
        if (auto why = unavailable(entry, true); ! why.empty())
            return fail(error, std::move(why));
        const auto r = pj::duplicate(pathOf(entry));
        ++revision_;
        return r ? true : fail(error, r.error().message);
    }
    void requestDuplicate(const ProjectEntry& entry, std::function<void(bool, std::string)> done) override
    {
        if (auto why = fileBusy(); ! why.empty())
            return done(false, std::move(why));
        if (auto why = unavailable(entry, true); ! why.empty())
            return done(false, std::move(why));
        runFileJob<fs::path>("Could not duplicate the project",
            [entry, path = pathOf(entry)]() -> base::Result<fs::path> {
                if (! entry.external)
                    return pj::duplicate(path);
                auto root = base::os::OpenDirectory::open(entry.mount);
                if (! root)
                    return root.error();
                const auto id = root->identity();
                if (std::array {id.device, id.inode, id.mount} != entry.volumeId)
                    return base::Result<fs::path>::failure(kChanged);
                return pj::duplicate(fs::path(root->path()) / path.lexically_relative(entry.mount));
            }, [done = std::move(done)](DocumentProjects& self, base::Result<fs::path> copied) {
                ++self.revision_;
                done(copied.ok(), copied ? "Created " + copied->stem().string() : copied.error().message);
            });
    }
    std::uint32_t revision() const override { return revision_; }

private:
    // Only the player's REPLACE writes over a file, and only over the one the question was about. `over`: that one, as
    // Document::seenAt() gave it; empty: none.
    static base::Result<void> stillThere(const fs::path& file, const std::string& over, const std::string& what)
    {
        std::error_code ec;
        const bool there = fs::exists(file, ec);
        if (ec)
            return base::Result<void>::failure("Cannot check for a " + what + " with this name", ec.message());
        if (there && over.empty())
            return base::Result<void>::failure("There is a " + what + " with this name already");
        if (! over.empty() && Document::seenAt(file) != over)
            return base::Result<void>::failure("The " + what + " to replace changed. Try again.");
        return {};
    }
    static constexpr const char* kChanged = "The USB stick changed. Refresh the project list.";
    // A save that was cut off is put right at the start, on the disks that are in then. A stick can come in later: before
    // its projects are listed, and before a name on it counts as free. Not while a save or a file operation writes.
    void recover(const fs::path& bundle) const
    {
        if (fileBusy().empty())
            services::store::AtomicWriter::recover(bundle);
    }
    void recoverSticks() const
    {
        if (! fileBusy().empty())
            return;
        bool check = false;
        for (const auto& usb : usbVolumes())
            if (! usb.readOnly)
                for (const auto& folder : foldersOn(usb))
                    check |= services::store::AtomicWriter::recoverLeftovers(folder).needsDiskCheck;
        if (check)
            askForDiskCheck();
    }
    void tidyImported() const
    {
        if (const auto disk = sampleDisk(); fileBusy().empty() && ! disk.empty() && sp::tidyImported(disk))
            askForDiskCheck();
    }
    void askForDiskCheck() const
    {
        if (! context_.host)
            return;
        gui::MessageRequest notice;
        notice.icon = gui::glyph::Kind::Caution;
        notice.title = "CHECK THE DRIVE";
        notice.lines = {Document::kCheckDisk};
        notice.buttons = {{"OK", gui::ButtonStyle::Primary}};
        context_.host->showMessage(std::move(notice));
    }
    // Where SAVE TO USB and SAVE AS PACKAGE put a project on a stick: the one place the stock software opens a package
    // from, found whatever its case. Loose packages at the root of the stick would need moving there by hand.
    static fs::path packageFolder(const fs::path& mount)
    {
        return base::stick::player(mount, base::stick::kProjects);
    }
    // The packages in the projects folder (manual A p.74: they are listed with the projects), and the stock .prj files
    // copied there.
    static std::vector<ProjectEntry> packages(const fs::path& folder)
    {
        auto out = filesIn(folder, sp::kPackageExtension);
        for (auto& package : filesIn(folder, drift::kExtension))
            out.push_back(std::move(package));
        for (auto& prj : filesIn(folder, ".prj"))
            out.push_back(std::move(prj));
        return out;
    }
    // Imports put their audio in the Samples folder of the selected library disk.
    fs::path sampleDisk() const
    {
        if (! doc_.bootUsbRoot().empty())
            return doc_.projectsDir().parent_path();
        const auto roots = sampleRoots();
        return roots.library.empty() ? doc_.dataDir() : roots.library;
    }
    // Where scene packages go.
    fs::path scenesFolder() const
    {
        if (doc_.bootUsbRoot().empty())
            return doc_.dataDir() / base::stick::kScenes;
        const auto root = doc_.place().root();
        return root.empty() ? root : base::stick::player(root, base::stick::kScenes);
    }
    // The scene packages of DriftOS's own disk and of the internal storage, with the folders earlier versions used. A
    // stick's own come with its volume.
    std::vector<fs::path> sceneFolders() const
    {
        std::vector<fs::path> folders;
        if (! doc_.bootUsbRoot().empty())
            folders.push_back(base::stick::player(doc_.bootUsbRoot(), base::stick::kScenes));
        if (doc_.place().offered() && ! doc_.place().startedInside())
            folders.push_back(base::stick::player(doc_.place().inside(), base::stick::kScenes));
        folders.push_back(doc_.dataDir() / base::stick::kScenes);
        for (const auto& data : doc_.olderData())
            folders.push_back(data / base::stick::kScenes);
        return folders;
    }
    // What messages call the disk with the projects folder, and the one `bundle` is saved to: more than one stick can
    // be in, and a project opened from INTERNAL must not seem to blame INTERNAL.
    static constexpr std::string_view kBootStick = "the DriftOS stick";
    static constexpr std::string_view kInternal = "the internal storage";
    static constexpr std::string_view kUsbStick = "the USB stick";
    std::string_view ownDisk() const
    {
        return doc_.bootUsbRoot().empty() ? "the disk" : doc_.place().startedInside() ? kInternal : kBootStick;
    }
    std::string_view projectsDisk() const { return diskOf(pj::bundleFor(doc_.projectsDir(), "")); }
    std::string_view diskOf(const fs::path& bundle) const
    {
        const auto& inside = doc_.place().inside();
        if (! inside.empty() && bundle.parent_path().parent_path().parent_path() == inside)
            return kInternal;
        return Document::isIn(bundle, doc_.projectFolders()) ? ownDisk() : kUsbStick;
    }
    // Why a file could not be written: the disk and its reason when a disk refused it, else what went wrong.
    static std::string refusal(const std::string& what, const base::Error& error, std::string_view disk)
    {
        return error.code == 0 ? error.message : what + ": " + base::os::systemReason(error.code, disk);
    }
    // Where a project saved to `target` goes.
    struct Place
    {
        fs::path folder;
        std::optional<UsbStick> usb {}; // when it is a stick that can come out while DriftOS runs
        std::optional<Document::UsbVolume> volume() const
        {
            return usb ? std::optional(Document::UsbVolume {usb->root, usb->identity}) : std::nullopt;
        }
    };
    base::Result<Place> placeOf(SaveTarget target) const
    {
        using R = base::Result<Place>;
        const auto& place = doc_.place();
        std::optional<UsbStick> usb;
        if (target == SaveTarget::Internal)
            return place.insideReady() ? R(Place {base::stick::player(place.inside(), base::stick::kProjects)})
                                       : R::failure(SavePlace::kInsideGone);
        if (target == SaveTarget::SaveTo) // SAVE TO USB (PRJ-060)
        {
            usb = usbTarget();
            if (! usb)
                return R::failure(usbChoice_ ? "The selected USB stick is no longer available"
                                             : "No USB stick: insert one to save to it");
        }
        else
        {
            auto saving = savingStick(place);
            if (! saving)
                return saving.error();
            usb = std::move(saving).value();
            if (! usb)
            {
                auto folder = doc_.projectsDir();
                return folder.empty() ? R::failure(SavePlace::kNoInternal) : R(Place {std::move(folder)});
            }
        }
        if (usb->readOnly)
            return R::failure(SavePlace::kReadOnly);
        return Place {projectsOn(*usb), usb};
    }
    services::library::SampleRoots sampleRoots() const
    {
        services::library::SampleRoots roots;
        if (samples_ != nullptr)
            roots = samples_->tracks().roots();
        roots.bundle = doc_.bundle();
        return roots;
    }
    // A stock package always goes below the volume root. Only native projects use sp16boot.
    // Bind both the replacement question and the worker to the same mounted directory.
    struct StockPlace
    {
        fs::path folder;
        std::optional<UsbStick> mount;
        bool internal = false;
    };
    base::Result<StockPlace> stockPlace(PackageTarget target) const
    {
        const bool usb = target == PackageTarget::Usb || target == PackageTarget::ReplaceUsb;
        const auto& place = doc_.place();
        const bool explicitInside = target == PackageTarget::Internal || target == PackageTarget::ReplaceInternal;
        if (explicitInside || (! usb && place.toInternal()))
        {
            const auto root = place.inside().parent_path();
            if (! place.insideReady())
                return base::Result<StockPlace>::failure(explicitInside ? SavePlace::kInsideGone : SavePlace::kNoInternal);
            const auto directory = base::os::OpenDirectory::open(root.string());
            if (! directory || ! place.insideReady())
                return base::Result<StockPlace>::failure(explicitInside ? SavePlace::kInsideGone : SavePlace::kNoInternal);
            return StockPlace {packageFolder(root), UsbStick {root, "INTERNAL", directory->identity()}, true};
        }
        const auto destination = placeOf(usb ? SaveTarget::SaveTo : SaveTarget::SaveAs);
        if (! destination)
            return destination.error();
        return StockPlace {destination->folder, destination->usb};
    }
    static base::Result<base::os::OpenDirectory> openStockMount(const UsbStick& mount)
    {
        auto directory = openStick(mount);
        if (! directory)
            return base::Result<base::os::OpenDirectory>::failure("The selected disk is no longer available");
        return directory;
    }
    // The files `folder` holds with `extension` as reference entries (never written by the screens).
    static std::vector<ProjectEntry> filesIn(const fs::path& folder, std::string_view extension)
    {
        std::vector<ProjectEntry> out;
        std::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto& p = it->path();
            std::error_code typeError;
            if (! pj::extensionIs(p, extension) || it->is_symlink(typeError) || ! it->is_regular_file(typeError) ||
                p.filename().string().starts_with('.'))
                continue;
            ProjectEntry e;
            e.name = p.stem().string();
            const auto when = fs::last_write_time(p, typeError);
            e.sequence = typeError ? 0
                               : std::chrono::duration_cast<std::chrono::seconds>(
                                     std::chrono::file_clock::to_sys(when).time_since_epoch())
                                     .count();
            e.path = p.string();
            e.foreign = true; // imported as a new project, never written
            e.location = p.filename().string();
            out.push_back(std::move(e));
        }
        return out;
    }

    // The volumes that can hold stock projects: the unit's stock disk (INTERNAL, the eMMC the stock firmware saves to:
    // PIONEER DJ SAMPLER/Projects) and the removable volumes.
    std::vector<hal::Volume> stockVolumes() const
    {
        std::vector<hal::Volume> out;
        if (context_.platform == nullptr)
            return out;
        for (auto& v : context_.platform->storage().volumes())
            if ((v.removable || v.id == "internal") && ! v.mountPoint.empty())
                out.push_back(std::move(v));
        return out;
    }

    // The stock files on the stock disk and the removable volumes, as reference entries with the volume's badge.
    static std::vector<ProjectEntry> stockOnVolumes(const std::vector<hal::Volume>& volumes)
    {
        std::vector<ProjectEntry> out;
        for (const auto& v : volumes)
        {
            for (const auto& f : pj::stockFiles(v.mountPoint))
            {
                ProjectEntry e;
                e.name = f.name;
                e.sequence = f.modifiedSeconds;
                e.path = f.path.string();
                e.foreign = true;
                e.external = v.removable;
                e.location = volumeDisplayLabel(v);
                out.push_back(std::move(e));
            }
        }
        return out;
    }

    std::vector<UsbStick> usbVolumes() const { return usbSticks(stockVolumes()); }
    static fs::path projectsOn(const UsbStick& usb) { return packageFolder(usb.root); }
    static std::array<fs::path, 4> foldersOn(const UsbStick& usb) // that, and those of earlier versions
    {
        return {projectsOn(usb), usb.root / pj::kUsbProjectsFolder, usb.root / pj::kPreviousUsbProjectsFolder,
                usb.root / pj::kLegacyUsbProjectsFolder};
    }
    // A row may outlive its stick, even if a new one appears at the same path. Before a change, the project itself has to
    // be the one that was listed.
    std::string unavailable(const ProjectEntry& entry, bool write) const
    {
        if (entry.foreign)
            return write ? "This project is read-only" : "";
        if (! entry.external)
            return {};
        for (const auto& usb : usbVolumes())
        {
            const auto& id = usb.identity;
            if (usb.root != entry.mount || entry.volumeId != std::array {id.device, id.inode, id.mount})
                continue;
            if (write && usb.readOnly)
                return "The USB stick is read-only";
            return write && Document::seenAt(entry.path) != entry.seen ? kChanged : "";
        }
        return kChanged;
    }
    std::optional<UsbStick> usbTarget() const // the one chosen (chooseUsbTarget), else the first
    {
        const auto all = usbVolumes();
        if (all.empty())
            return std::nullopt;
        if (! usbChoice_)
            return all.front();
        const auto match =
            std::find_if(all.begin(), all.end(), [&](const auto& usb)
                         { return usb.root == usbChoice_->root && usb.identity == usbChoice_->identity; });
        return match == all.end() ? std::nullopt : std::optional<UsbStick>(*match);
    }
    // The bundles SAVE TO USB wrote and the DriftOS packages, with their volume's badge.
    static std::vector<ProjectEntry> onUsb(const std::vector<hal::Volume>& volumes, std::set<fs::path>& listed)
    {
        std::vector<ProjectEntry> out;
        for (const auto& usb : usbSticks(volumes))
        {
            for (const auto& folder : foldersOn(usb))
            {
                if (! listed.insert(folder.lexically_normal()).second)
                    continue;
                for (auto& info : pj::list(folder))
                {
                    ProjectEntry e;
                    e.name = info.name;
                    e.sequence = info.modifiedSeconds;
                    e.scenes = info.scenesWithContent;
                    e.path = info.path.string();
                    e.external = true;
                    e.mount = usb.root.string();
                    e.volumeId = {usb.identity.device, usb.identity.inode, usb.identity.mount};
                    e.seen = Document::seenAt(info.path);
                    e.v1 = info.v1.has_value();
                    e.location = info.v1 ? std::string("V1") : usb.badge;
                    out.push_back(std::move(e));
                }
                for (auto& package : filesIn(folder, drift::kExtension))
                {
                    package.external = true;
                    package.location = usb.badge;
                    out.push_back(std::move(package));
                }
            }
        }
        return out;
    }

    // Where the other apps' data folders may be (services/universal knows their names under it): the boot menu's
    // stick, every volume of stockVolumes(), and the folders above this app's data folder (a desktop build keeps the
    // apps side by side). A folder found twice is listed once.
    static std::vector<fs::path> otherAppRoots(const std::vector<hal::Volume>& volumes, const fs::path& projects)
    {
        std::vector<fs::path> roots;
        if (const auto stick = base::os::environment("BOOTMENU_STICK"); stick && ! stick->empty())
            roots.emplace_back(*stick);
        for (const auto& v : volumes)
            roots.emplace_back(v.mountPoint);
        auto up = projects.parent_path(); // the data folder
        for (int level = 0; level < kOtherAppLevels && up.has_relative_path(); ++level, up = up.parent_path())
            roots.push_back(up);
        return roots;
    }
    // The data folder and the two above it: a desktop build keeps <root>/<app>-data/<app>, so <root> is the last. On
    // the unit the data folder is bound elsewhere, and BOOTMENU_STICK names the stick.
    static constexpr int kOtherAppLevels = 3;

    // The projects freesp16 and LiveSP16 saved, as reference entries with their app's badge: OPEN imports one as a new
    // project (openOther); the other app's bundle is never written.
    static std::vector<ProjectEntry> otherApps(const std::vector<hal::Volume>& volumes,
                                               const fs::path& projects)
    {
        namespace uni = services::universal;
        std::vector<ProjectEntry> out;
        const auto roots = otherAppRoots(volumes, projects);
        for (const auto& o : uni::otherAppProjects(roots, projects))
        {
            ProjectEntry e;
            e.name = o.name;
            e.sequence = o.modifiedSeconds;
            e.path = o.path.string();
            e.foreign = true;
            e.external = true; // the badge names the app the project belongs to
            e.location = std::string(uni::badge(o.app));
            out.push_back(std::move(e));
        }
        return out;
    }

    template<class T, class Work, class Finish>
    void runFileJob(std::string error, Work work, Finish finish, std::shared_ptr<std::atomic<bool>> stop = {})
    {
        using Result = base::Result<T>;
        if (! samples_)
            return finish(*this, work());
        if (! samples_->workers().threads())
            return finish(*this, Result::failure("No project worker available"));

        auto result = std::make_shared<Result>(Result::failure(std::move(error)));
        doc_.setFileEditInProgress(true, std::move(stop));
        samples_->workers().run([result, work = std::move(work)] {
            try
            {
                *result = work();
            }
            catch (...)
            {
                // Keep the default failure and release the file lock through the normal completion.
            }
        }, [weak = weak_from_this(), result, finish = std::move(finish)] {
            if (auto self = weak.lock())
            {
                self->doc_.setFileEditInProgress(false);
                finish(*self, std::move(*result));
            }
        });
    }

    struct OpenedPackage // the DriftOS package that the open project came from
    {
        fs::path file;
        std::string seen; // Document::seenAt
        std::vector<drift::Packed> plugins;
        fs::path project; // what was made of it, with its own seenAt
        std::string projectSeen;
    };
    // Its project was not opened after all. Not a project of that name on a stick that has come in since.
    static void removeUnpacked(const OpenedPackage& package)
    {
        std::error_code ec;
        if (Document::seenAt(package.project) == package.projectSeen)
            fs::remove_all(package.project, ec);
    }
    void forget(const std::optional<OpenedPackage>& package)
    {
        if (! package)
            return;
        if (samples_ == nullptr)
        {
            removeUnpacked(*package);
            ++revision_;
            return;
        }
        doc_.setFileEditInProgress(true);
        samples_->workers().run([unpacked = *package] { removeUnpacked(unpacked); }, [weak = weak_from_this()] {
            if (auto self = weak.lock())
            {
                self->doc_.setFileEditInProgress(false);
                ++self->revision_;
            }
        });
    }
    struct LoadedProject
    {
        Document::PreparedOpen prepared;
        std::vector<std::string> missing;
        std::string notice;
        std::optional<OpenedPackage> package;
    };

    // Where a stock project goes when the projects folder cannot be written.
    struct Unsaved
    {
        fs::path folder;
        std::string_view disk;              // the one that refused, for the notice
        Document::TemporaryFolder owner {}; // set when the import went there
        std::string notice {};              // what the user should know about it
        std::string why {};                 // there is no projects folder now (SavePlace::problem())
        std::optional<OpenedPackage> package {}; // it was a DriftOS package
        const std::atomic<bool>* stop = nullptr; // the player cancelled
        bool playing = false;
    };
    // Every open has its own temporary folder (in RAM on the unit): the project open now can still be in the last one.
    fs::path importFolder()
    {
        const auto temp = context_.platform ? context_.platform->storage().paths().temp : base::os::tempDirectory();
        return fs::path(temp) / ("import-" + std::to_string(base::os::processId()) + "-" + std::to_string(++imports_));
    }

    // A renamed stock package can have a .prj suffix. Check the selected file on the
    // open worker, never every file while listing the disk. Keep ZIPs on the streamed path.
    static bool stockPackage(const fs::path& path, bool byName)
    {
        auto file = base::os::InputFile::open(path.string());
        if (! file)
            return byName;
        file->keepCache();
        char prefix[sp::kContainerMagic.size()] {};
        const auto n = file->read(0, prefix, sizeof(prefix));
        const std::string_view start(prefix, n);
        if (start.starts_with("PK\003\004"))
            return true;
        return byName && start != sp::kContainerMagic;
    }

    static base::Result<fs::path> projectToRead(const ProjectEntry& entry, const std::vector<fs::path>& folders,
                                               const fs::path& projectsDir, const std::vector<hal::Volume>& volumes,
                                               const services::library::SampleRoots& roots, const fs::path& disk,
                                               Unsaved& unsaved)
    {
        fs::path path = entry.path.empty() ? pj::bundleFor(projectsDir, entry.name) : fs::path(entry.path);
        if (! entry.foreign && ! entry.v1)
        {
            std::error_code ec;
            if (! fs::is_directory(path, ec))
                return base::Result<fs::path>::failure("Project not found: " + entry.name);
            return path;
        }

        const auto bundle = newBundle(unsaved.why.empty() ? projectsDir : unsaved.folder, entry.name);
        if (entry.v1)
        {
            auto stock = v1Source(entry, folders, volumes);
            if (! stock)
                return stock.error();
            return importStock(stock.value(), bundle, volumes, unsaved);
        }
        const bool package = pj::extensionIs(path, sp::kPackageExtension);
        const bool stock = package || pj::extensionIs(path, ".prj");
        if (stock && ! stockPackage(path, package))
            return importStock(path, bundle, volumes, unsaved);
        if (! unsaved.why.empty()) // packages bring files that need a place
            return base::Result<fs::path>::failure(unsaved.why);
        if (stock)
        {
            const auto imported = sp::openPackageFile(path, disk, bundle);
            if (! imported)
                return imported.error();
            addNotices(unsaved.notice, imported->report);
            return bundle;
        }
        if (pj::extensionIs(path, drift::kExtension))
        {
            auto seen = Document::seenAt(path);
            services::store::Pace pace {{.restNs = 1'200'000}}; // someone waits for it, but the music goes on meanwhile
            pace.hurry(! unsaved.playing);
            const services::store::Pace::Scope paced(pace);
            auto contents = drift::unpack(path, bundle, unsaved.stop);
            if (! contents)
                return contents.error();
            unsaved.package = OpenedPackage {path, std::move(seen), std::move(contents->plugins), bundle,
                                             Document::seenAt(bundle)};
            return bundle;
        }
        if (pj::extensionIs(path, services::store::AtomicWriter::kBundleExtension))
        {
            services::universal::ImportOptions options;
            options.roots = roots;
            const auto imported = services::universal::importBundle(path, bundle, options);
            if (! imported)
                return imported.error();
            APP_LOG_INFO("project", "imported %s: %s", entry.path.c_str(), imported.value().summary().c_str());
            return bundle;
        }
        return base::Result<fs::path>::failure("Unsupported project: " + entry.name);
    }

    // A free bundle name for an import: "<name>", "<name> 2", …
    static fs::path newBundle(const fs::path& projectsDir, const std::string& base)
    {
        std::string name = base;
        std::error_code ec;
        for (int n = 2; fs::exists(pj::bundleFor(projectsDir, name), ec); ++n)
            name = base + " " + std::to_string(n);
        return pj::bundleFor(projectsDir, name);
    }

    // The disks that "$Int0" and "$Ext0" mean in the sample paths of the stock file at `path`.
    static std::vector<sp::StockVolume> stockDisksOf(const fs::path& path, const std::vector<hal::Volume>& volumes)
    {
        std::vector<sp::StockVolume> out;
        const auto file = path.lexically_normal();
        const auto onDisk = [&](const hal::Volume& v) {
            const auto relative = file.lexically_relative(fs::path(v.mountPoint).lexically_normal());
            return ! relative.empty() && *relative.begin() != "..";
        };
        const auto disk = std::find_if(volumes.begin(), volumes.end(), onDisk);
        if (disk == volumes.end()) // self-contained backups outside the mounted volumes use their own disk layout
            return out;
        const auto sticks = std::count_if(volumes.begin(), volumes.end(), [](const auto& v) { return v.removable; });
        for (const auto& volume : volumes)
            if (volume.id == "internal" ||
                (volume.removable && (sticks == 1 || (disk->removable && volume.id == disk->id))))
            {
                const auto name = volume.removable ? "$Ext0" : "$Int0";
                const auto root = volume.id == disk->id ? sp::inferDiskRoot(file) : fs::path {};
                if (! root.empty())
                    out.push_back({name, root});
                for (auto& other : sp::stockDiskRoots(volume.mountPoint))
                    if (other != root)
                        out.push_back({name, std::move(other)});
            }
        return out;
    }

    // Stock projects keep using samples on the source volume. One that cannot be saved as `bundle` is imported into
    // the temporary folder instead: opening it needs no copy.
    static base::Result<fs::path> importStock(const fs::path& path, const fs::path& bundle,
                                             const std::vector<hal::Volume>& volumes, Unsaved& unsaved)
    {
        sp::PrjBundleOptions options;
        options.disk.volumes = stockDisksOf(path, volumes);
        const auto imported = unsaved.why.empty() ? sp::importPrjFile(path, bundle, options)
                                                  : base::Result<sp::PrjBundleImport>::failure(unsaved.why);
        if (imported)
        {
            addNotices(unsaved.notice, imported->report);
            return bundle;
        }
        unsaved.owner.reset(new fs::path(unsaved.folder));
        const auto temporary = unsaved.folder / bundle.filename();
        const auto opened = sp::importPrjFile(path, temporary, options);
        if (! opened)
            return unsaved.why.empty() ? imported.error() : opened.error();
        const auto& error = imported.error();
        APP_LOG_WARN("project", "opened %s unsaved: %s (%s)", path.c_str(), error.message.c_str(),
                     error.detail.c_str());
        // Taking the DriftOS stick out closes DriftOS, so "use another stick" would lose the project.
        unsaved.notice = bundle.stem().string() + " is open, but DriftOS could not save its copy" +
                         (error.code != 0 ? ": " + base::os::systemReason(error.code, unsaved.disk) : std::string()) +
                         ". Edits can be lost when DriftOS closes, so " +
                         (unsaved.disk == kBootStick ? "keep the stick in and " : "") +
                         "use SAVE once it can be written.";
        addNotices(unsaved.notice, opened->report);
        return temporary;
    }

    // A freesp16 v1 bundle must be re-imported from its stock project.
    static base::Result<fs::path> v1Source(const ProjectEntry& entry, const std::vector<fs::path>& folders,
                                         const std::vector<hal::Volume>& volumes)
    {
        const auto v1 = pj::v1Bundle(entry.path);
        if (! v1 || v1->file.empty())
            return base::Result<fs::path>::failure(
                entry.name + " was saved by freesp16 v1, which this version cannot open. In v1, export it as "
                             "a stock project (PROJECT EXPORT .PRJ) and open that.");
        std::vector<pj::StockFile> files;
        for (const auto& v : volumes)
            for (auto& f : pj::stockFiles(v.mountPoint))
                files.push_back(std::move(f));
        for (const auto& folder : folders)
            for (const auto& prj : filesIn(folder, ".prj"))
                files.push_back({prj.name, prj.path, 0, false});
        const auto source = pj::stockSourceOf(*v1, files);
        if (! source)
            return base::Result<fs::path>::failure(
                entry.name + " was saved by freesp16 v1, which this version cannot open, and its stock "
                             "project " + v1->file + " is not on INTERNAL or a USB stick.");
        return *source;
    }

    fs::path pathOf(const ProjectEntry& e) const
    {
        return e.path.empty() ? pj::bundleFor(doc_.projectsDir(), e.name) : fs::path(e.path);
    }
    static bool fail(std::string& error, std::string why)
    {
        error = std::move(why);
        return false;
    }
    // A package worker can still be reading the bundle and its samples. Do not move them or wait on SAVE
    // from the UI thread while the progress popup is opening.
    std::string fileBusy() const
    {
        if (doc_.fileEditInProgress())
            return "A file operation is still in progress";
        return doc_.saving() ? "Wait for SAVE to finish" : "";
    }

    // For a package: the plug-ins that the open project uses, with their settings as they are now. Returns why not.
    std::string addPlugins(drift::Source& source)
    {
        auto* host = context_.plugins;
        if (host != nullptr)
        {
            if (auto r = host->saveFor(doc_.bundle()); ! r)
                return r.error().message;
            doc_.bus().flush();
        }
        const auto& project = doc_.bus().project();
        const auto used = drift::used(project);
        if (host != nullptr && ! used.empty() && ! host->scanned())
        {
            host->requestScan();
            return "DriftOS is still looking for the plug-ins. Try again in a moment.";
        }
        for (const auto& plugin : used)
        {
            std::string binary;
            if (const auto* here = host != nullptr ? host->scanner()->plugin(plugin.id, &binary) : nullptr)
                source.plugins.push_back({plugin.id, here->info.name, here->info.version, binary});
            else
                source.absent.push_back(plugin.name + " (plug-in)");
        }
        return {};
    }

    void exported(std::function<void(bool, std::string)> done, std::string text)
    {
        backUpExported(context_, weak_from_this(),
                       [done = std::move(done), text = std::move(text)] { done(true, text); });
    }

    // The scene the screens show (the context bar's), else the project's stored one.
    int currentScene() const
    {
        if (const auto* st = context_.state())
            return (st->scene - 1) & (base::kScenes - 1);
        return std::clamp(doc_.bus().project().settings.currentScene, 0, base::kScenes - 1);
    }

    Document& doc_;
    SampleHost* samples_;
    AppContext& context_;
    struct Preparing
    {
        std::uint64_t generation, dropped;
        std::optional<double> started;
        std::optional<std::uint64_t> afterBlock;
        std::function<void(float)> progress;
        std::function<void(bool, std::string, std::vector<std::string>)> done;
        std::vector<std::string> missing;
        std::string notice;
        double lastProgress = 0.0;
        std::size_t pending = 0;
    };

    void finishOpen(bool replaced, bool incomplete)
    {
        auto job = std::move(*preparing_);
        preparing_.reset();
        if (samples_)
            doc_.setFileEditInProgress(false);
        if (job.progress)
            job.progress(1.0f);
        std::string warning = job.notice.empty() ? doc_.recoveryWarning() : std::move(job.notice);
        if (incomplete)
        {
            if (! warning.empty())
                warning += " ";
            warning += "Audio setup incomplete. Check the project before playing.";
        }
        if (context_.performer)
            context_.performer->endProjectOpen(! replaced && warning.empty() && job.missing.empty());
        if (replaced)
            return job.done(false, "Another project was opened during audio setup.", {});
        job.done(true, std::move(warning), std::move(job.missing));
    }

    std::optional<OpenedPackage> package_;
    std::optional<Preparing> preparing_;
    bool openCancelled_ = false;
    std::shared_ptr<std::atomic<bool>> stopReading_; // the open's in flight
    std::shared_ptr<std::atomic<bool>> stopPackage_; // and that of the package that is written, or its plug-ins installed
    unsigned imports_ = 0;
    std::uint32_t revision_ = 1;
    std::vector<UsbStick> usbChoices_;
    std::optional<UsbStick> usbChoice_;
    struct Asked // what the REPLACE question is about: one file, on the stick that was in
    {
        fs::path file;
        std::optional<UsbStick> stick;
        std::string seen; // the file (Document::seenAt)
    };
    static bool isAsked(const std::optional<Asked>& asked, const fs::path& file, const std::optional<UsbStick>& stick)
    {
        return asked && asked->file == file && asked->stick.has_value() == stick.has_value() &&
               (! stick || asked->stick->identity == stick->identity);
    }
    std::optional<Asked> replaceOn_; // until the next save
    struct Told // sample names checked for this save and space warnings for this project
    {
        std::uint64_t project = 0;
        std::vector<std::string> missing;
        int left = 0; // no room for them
    };
    Told told_ {};
};

struct ProjectState
{
    std::shared_ptr<DocumentProjects> source;
    gui::screens::ProjectView view;
};
} // namespace

void registerProjectViews(UiRouter& router, AppContext& context)
{
    if (context.document == nullptr)
        return;
    auto state = std::make_shared<ProjectState>();
    state->source = std::make_shared<DocumentProjects>(*context.document, context.samples, context);
    state->view.source = state->source.get();
    router.addFrame([state](double nowMs) { state->source->frame(nowMs); });
    router.addView("project", [state] { return static_cast<const void*>(&state->view); });
}
} // namespace app::frame
