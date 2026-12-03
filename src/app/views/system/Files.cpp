#include "app/views/system/SystemViews.h"

#include "app/Document.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "base/os/File.h"
#include "domain/LibraryFiles.h"
#include "domain/MidiImport.h"
#include "domain/ModelSlots.h"
#include "domain/Projects.h"
#include "edit/SetValue.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/widgets/Progress.h"
#include "hal/Platform.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/library/AudioFile.h"
#include "services/library/FileOps.h"
#include "services/library/Locations.h"
#include "services/library/Workers.h"
#include "services/interop/sp16/StockDisk.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <string>
#include <vector>

namespace app
{
namespace
{
namespace fs = std::filesystem;
namespace sp = services::interop::sp16;
namespace libfiles = domain::libraryFiles;
using services::library::FileOps;
constexpr std::size_t kMaxMidiFileBytes = 16u << 20; // bounded Standard MIDI file input

struct Entry
{
    std::string label;
    std::function<void()> action;
};

class Files : public std::enable_shared_from_this<Files>
{
public:
    explicit Files(AppContext& context) : ctx_(context) {}

    void frame()
    {
        if (worker_)
            worker_->pump();
    }

    bool open()
    {
        if (ctx_.host == nullptr || ctx_.document == nullptr || ctx_.bus == nullptr)
            return false;
        const auto root = ctx_.document->projectsDir().parent_path();
        std::vector<Entry> entries {{"LIBRARY", [this, root] { folder(root, root, false); }}};
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
                if ((volume.removable || volume.id == "internal") && ! volume.mountPoint.empty())
                    entries.push_back({volume.label, [this, path = fs::path(volume.mountPoint), ro = volume.readOnly] {
                        folder(path, path, ro);
                    }});
        list("FILES", std::move(entries));
        return true;
    }

    bool trashSample(const fs::path& file, std::function<void()> done)
    {
        if (busy_ || ctx_.document == nullptr || ctx_.host == nullptr ||
            ! services::library::isAudioFileName(file.filename().string()))
            return false;
        const auto root = writableRoot(file);
        if (root.empty())
        {
            ctx_.host->showToast("This sample is on a read-only or unavailable location");
            return false;
        }
        reviewTrash(file, root, std::move(done));
        return true;
    }

private:
    fs::path writableRoot(const fs::path& file) const
    {
        const auto inside = [&file](const fs::path& root) {
            return ! root.empty() && services::library::safeRelativePath(file.lexically_relative(root).generic_string());
        };
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
                if ((volume.removable || volume.id == "internal") && inside(volume.mountPoint))
                    return volume.readOnly ? fs::path {} : fs::path(volume.mountPoint);
        const auto data = ctx_.document->projectsDir().parent_path();
        return inside(data) ? data : fs::path {};
    }

    void list(std::string_view title, std::vector<Entry> entries)
    {
        auto items = std::make_shared<std::vector<Entry>>(std::move(entries));
        gui::ListRequest request;
        request.title = title;
        for (std::size_t i = 0; i < items->size(); ++i)
            request.items.push_back({(*items)[i].label, {}, {}, static_cast<int>(i)});
        if (request.items.empty())
            request.items.push_back({"EMPTY FOLDER", {}, {}, -1});
        request.onChoose = [items](int, const gui::ListItem& item) {
            if (item.value >= 0)
                (*items)[static_cast<std::size_t>(item.value)].action();
        };
        ctx_.host->showList(std::move(request));
    }

    void folder(const fs::path& path, const fs::path& root, bool readOnly)
    {
        std::vector<Entry> actions;
        if (path != root)
            actions.push_back({"PARENT FOLDER", [this, path, root, readOnly] { folder(path.parent_path(), root, readOnly); }});
        else
            actions.push_back({"LOCATIONS", [this] { open(); }});
        actions.push_back({"DISK SPACE", [this, path] {
            std::error_code ec;
            const auto space = fs::space(path, ec);
            if (ec)
                return ctx_.host->showToast("Could not read disk space");
            info("DISK SPACE", {sizeText(space.available) + " free", sizeText(space.capacity) + " total"});
        }});
        if (! readOnly)
        {
            actions.push_back({"NEW FOLDER", [this, path, root] { newFolder(path, root); }});
            if (! marked_.empty())
            {
                actions.push_back({"COPY " + std::to_string(marked_.size()) + " HERE",
                                   [this, path, root] { paste(path, root, false); }});
                if (std::none_of(marked_.begin(), marked_.end(), [](const auto& item) { return item.second; }))
                    actions.push_back({"MOVE " + std::to_string(marked_.size()) + " HERE",
                                       [this, path, root] { paste(path, root, true); }});
                actions.push_back({"CLEAR SELECTION", [this, path, root] {
                    marked_.clear();
                    folder(path, root, false);
                }});
            }
            actions.push_back({"TRASH", [this, root] { showTrash(root); }});
        }
        actions.push_back({"FIND UNUSED SAMPLES", [this, path] { scanUnused(path); }});
        std::error_code ec;
        std::vector<fs::directory_entry> files;
        for (auto it = fs::directory_iterator(path, fs::directory_options::skip_permission_denied, ec);
             ! ec && it != fs::directory_iterator(); it.increment(ec))
        {
            const auto name = it->path().filename().string();
            std::error_code entryError;
            const auto status = it->symlink_status(entryError);
            if (! entryError && ! name.empty() && name.front() != '.' && ! fs::is_symlink(status) &&
                ! domain::projects::extensionIs(it->path(), sp::kProjectSidecarSuffix) &&
                ! (domain::projects::extensionIs(it->path(), ".dat") &&
                    services::library::isAudioFileName(it->path().stem().string())) &&
                (fs::is_directory(status) || fs::is_regular_file(status)))
                files.push_back(*it);
        }
        if (ec)
            ctx_.host->showToast("Could not read the folder");
        std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
            return a.path().filename() < b.path().filename();
        });
        for (const auto& entry : files)
        {
            auto child = entry.path();
            std::error_code typeError;
            if (entry.is_directory(typeError) && ! domain::projects::extensionIs(child, domain::projects::kExtension))
                actions.push_back({child.filename().string() + "/", [this, child, root, readOnly] {
                    folder(child, root, readOnly);
                }});
            else if (! entry.is_directory(typeError))
                actions.push_back({(marked_.contains(child) ? std::string("✓ ") : std::string{}) + child.filename().string(), [this, child, path, root, readOnly] {
                    chooseFile(child, path, root, readOnly);
                }});
        }
        list("FILES", std::move(actions));
    }

    void chooseFile(const fs::path& file, const fs::path& path, const fs::path& root, bool readOnly)
    {
        std::vector<Entry> actions;
        if (domain::projects::extensionIs(file, ".mid") || domain::projects::extensionIs(file, ".midi"))
            actions.push_back({"IMPORT TO TRACK", [this, file] { confirmImport(file); }});
        actions.push_back({"FILE INFO", [this, file] { fileInfo(file); }});
        actions.push_back({marked_.contains(file) ? "CLEAR MARK" : "MARK FOR COPY OR MOVE",
                           [this, file, path, root, readOnly] {
            if (! marked_.erase(file))
                marked_.emplace(file, readOnly);
            folder(path, root, readOnly);
        }});
        if (! readOnly)
        {
            actions.push_back({"RENAME", [this, file, path, root] { rename(file, path, root); }});
            actions.push_back({"MOVE TO TRASH", [this, file, root] { reviewTrash(file, root); }});
        }
        actions.push_back({"BACK TO FILES", [this, path, root, readOnly] { folder(path, root, readOnly); }});
        list("FILE ACTIONS", std::move(actions));
    }

    static std::string sizeText(std::uintmax_t bytes)
    {
        constexpr double kMiB = 1024.0 * 1024.0;
        char text[40];
        std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / kMiB);
        return text;
    }

    void info(std::string_view title, std::vector<std::string> lines)
    {
        gui::MessageRequest request;
        request.title = title;
        request.lines = std::move(lines);
        request.buttons = {{"OK", gui::ButtonStyle::Primary}};
        request.defaultButton = 0;
        ctx_.host->showMessage(std::move(request));
    }

    void fileInfo(const fs::path& file)
    {
        if (busy_)
            return;
        if (! worker_)
            worker_ = std::make_unique<services::library::Workers>(1);
        busy_ = true;
        auto lines = std::make_shared<std::vector<std::string>>();
        worker_->run(
            [lines, file] {
                lines->push_back(file.filename().string());
                std::error_code e;
                const auto size = fs::file_size(file, e);
                if (! e)
                    lines->push_back(sizeText(size));
                if (! services::library::isAudioFileName(file.filename().string()))
                    return;
                if (const auto audio = services::library::probeAudioFile(file); audio)
                {
                    const auto& a = audio.value();
                    char text[72];
                    std::snprintf(text, sizeof(text), "%.2f s  |  %.0f Hz  |  %d ch", a.seconds(), a.sampleRate, a.channels);
                    lines->emplace_back(text);
                    if (a.rootNote)
                        lines->push_back("Root MIDI note " + std::to_string(*a.rootNote));
                    if (a.loopStart && a.loopEnd)
                        lines->push_back("Loop " + std::to_string(*a.loopStart) + "–" + std::to_string(*a.loopEnd));
                    if (auto bytes = base::os::readFile(file.string() + ".dat", sp::kMaxWavDatBytes); bytes)
                        if (auto metadata = sp::parseWavDat(bytes.value()); metadata && metadata.value().bpm > 0)
                        {
                            std::snprintf(text, sizeof(text), "%.2f BPM", metadata.value().bpm);
                            lines->emplace_back(text);
                        }
                }
            },
            [weak = weak_from_this(), lines] {
                if (const auto self = weak.lock())
                {
                    self->busy_ = false;
                    self->info("FILE INFO", std::move(*lines));
                }
            });
    }

    void confirmImport(const fs::path& file)
    {
        const auto* selection = ctx_.state();
        if (selection == nullptr || ctx_.bus == nullptr)
            return;
        const int s = selection->scene - 1, p = selection->pattern - 1, t = selection->selectedTrack - 1;
        gui::MessageRequest request;
        request.title = "IMPORT MIDI FILE";
        request.lines = {file.filename().string(), "Replace the steps on track " + std::to_string(t + 1) + "?",
                         "Starts in pattern " + std::to_string(p + 1) + "."};
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"IMPORT", gui::ButtonStyle::Primary}};
        request.defaultButton = 0;
        request.onResult = [this, file, s, p, t](int result) {
            if (result != 1)
                return;
            auto bytes = base::os::readFile(file.string(), kMaxMidiFileBytes);
            if (! bytes)
                return ctx_.host->showToast(bytes.error().message);
            auto imported = domain::importMidiFile(*ctx_.bus, bytes.value(), s, p, t);
            if (! imported)
                return ctx_.host->showToast(imported.error().message);
            const auto& stats = imported.value();
            auto text = std::to_string(stats.notes) + " notes imported";
            if (stats.dropped != 0)
                text += ", " + std::to_string(stats.dropped) + " skipped";
            ctx_.host->showToast(text);
        };
        ctx_.host->showMessage(std::move(request));
    }

    void newFolder(const fs::path& path, const fs::path& root)
    {
        gui::DialogRequest request;
        request.title = "NEW FOLDER";
        request.prompt = "Folder name";
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CREATE", gui::ButtonStyle::Primary}};
        request.validate = [](std::string_view name) {
            const auto error = domain::projects::validateName(name);
            return error ? std::string(*error) : std::string{};
        };
        request.onResult = [this, path, root](int button, std::string_view name) {
            if (button != 1)
                return;
            const FileOps files(ctx_.document->systemDir() / "trash");
            auto made = files.newFolder(path, name);
            if (! made)
                ctx_.host->showToast(made.error().message);
            folder(path, root, false);
        };
        ctx_.host->showDialog(std::move(request));
    }

    libfiles::Catalog catalog() const
    {
        libfiles::Catalog c;
        c.projects = ctx_.document->projectsDir();
        c.roots.library = c.projects.parent_path();
        c.roots.bundle = ctx_.document->bundle();
        if (ctx_.samples != nullptr)
            c.roots.externals = ctx_.samples->library().roots().externals;
        c.stockRoots.push_back(c.projects);
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
            {
                const auto root = fs::path(volume.mountPoint);
                if ((! volume.removable && volume.id != "internal") || root.empty())
                    continue;
                std::error_code ec;
                for (const auto& candidate : {root / "PIONEER DJ SAMPLER" / "Projects",
                                              root / "TORAIZ" / "Projects", root / "Projects"})
                    if (fs::is_directory(candidate, ec))
                        c.nativeRoots.push_back(candidate);
                c.stockRoots.push_back(root);
            }
        return c;
    }

    template <typename T, typename Work, typename Done>
    void job(std::string title, Work work, Done done, bool editsFiles = false)
    {
        if (busy_)
            return;
        if (! worker_)
            worker_ = std::make_unique<services::library::Workers>(1);
        busy_ = true;
        if (editsFiles)
            ctx_.document->setFileEditInProgress(true);
        auto result = std::make_shared<std::optional<base::Result<T>>>();
        auto* progress = ctx_.host->showProgress({std::move(title), {}, false, {}});
        worker_->run([result, work = std::move(work)] { result->emplace(work()); },
                     [weak = weak_from_this(), result, progress, done = std::move(done), editsFiles] {
            if (const auto self = weak.lock())
            {
                if (editsFiles)
                    self->ctx_.document->setFileEditInProgress(false);
                self->busy_ = false;
                if (progress != nullptr)
                    progress->done();
                done(**result);
            }
        });
    }

    void confirm(std::string title, std::vector<std::string> lines, std::string button, std::function<void()> accept)
    {
        gui::MessageRequest request;
        request.title = std::move(title);
        request.lines = std::move(lines);
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {std::move(button), gui::ButtonStyle::Primary}};
        request.defaultButton = 0;
        request.onResult = [accept = std::move(accept)](int buttonIndex) {
            if (buttonIndex == 1)
                accept();
        };
        ctx_.host->showMessage(std::move(request));
    }

    void rename(const fs::path& source, const fs::path& path, const fs::path& root)
    {
        gui::DialogRequest request;
        request.title = "RENAME FILE";
        request.prompt = "File name";
        request.text = source.stem().string();
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"NEXT", gui::ButtonStyle::Primary}};
        request.validate = [](std::string_view name) {
            const auto error = domain::projects::validateName(name);
            return error ? std::string(*error) : std::string{};
        };
        request.onResult = [this, source, path, root](int button, std::string_view stem) {
            if (button != 1)
                return;
            const auto target = path / (std::string(stem) + source.extension().string());
            if (target == source)
                return folder(path, root, false);
            reviewMove({{source, target}}, path, root, "RENAME FILE");
        };
        ctx_.host->showDialog(std::move(request));
    }

    void paste(const fs::path& path, const fs::path& root, bool move)
    {
        std::vector<libfiles::Change> changes;
        std::set<fs::path> occupied;
        for (const auto& [source, readOnly] : marked_)
        {
            if (move && readOnly)
                return ctx_.host->showToast("A marked file is on a read-only volume");
            if (move && source.parent_path() == path)
                continue;
            auto target = FileOps::uniqueChild(path, source.filename().string());
            for (int i = 2; occupied.contains(target); ++i)
                target = FileOps::uniqueChild(path, source.stem().string() + " " + std::to_string(i) +
                                                       source.extension().string());
            occupied.insert(target);
            changes.push_back({source, target});
        }
        if (changes.empty())
            return ctx_.host->showToast("Choose a different destination");
        if (move)
            return reviewMove(std::move(changes), path, root, "MOVE FILES");
        job<void>("COPY FILES", [changes] {
            for (const auto& change : changes)
                if (auto copied = libfiles::copy(change); ! copied)
                    return copied;
            return base::Result<void>{};
        }, [this, path, root](const auto& result) {
            ctx_.host->showToast(result ? "Files copied" : result.error().message);
            folder(path, root, false);
        });
    }

    void reviewMove(std::vector<libfiles::Change> changes, const fs::path& path, const fs::path& root, std::string title)
    {
        auto scan = catalog();
        auto saved = std::make_shared<std::vector<libfiles::Change>>(std::move(changes));
        job<libfiles::References>("CHECK PROJECT REFERENCES", [scan, saved] {
            return libfiles::references(scan, *saved);
        }, [this, scan, saved, path, root, title = std::move(title)](const auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            if (! result.value().stock.empty())
                return info("STOCK PROJECT USES THIS FILE", {result.value().stock.front().filename().string(),
                                                             "Copy the file to keep that project's sample link."});
            if (! result.value().recovery.empty())
                return info("PROJECT RECOVERY COPY IN USE", {result.value().recovery.front().stem().string(),
                                                              "Save the recovered edits before moving this file."});
            const bool live = libfiles::uses(ctx_.bus->project().samples, scan.roots, *saved);
            if (live && ctx_.document->readOnly())
                return ctx_.host->showToast("The open project uses this file and is read-only");
            std::vector<std::string> lines {std::to_string(saved->size()) + " file(s) to " + path.filename().string()};
            for (const auto& bundle : result.value().native)
                if (lines.size() < 4)
                    lines.push_back("Update " + bundle.stem().string());
            if (result.value().native.size() > 3)
                lines.push_back("and " + std::to_string(result.value().native.size() - 3) + " more");
            if (live)
                lines.push_back("Update the open project and clear its undo history");
            confirm(title, std::move(lines), "APPLY", [this, scan, saved, refs = result.value(), path, root, live] {
                if (ctx_.document->bundle() != scan.roots.bundle ||
                    libfiles::uses(ctx_.bus->project().samples, scan.roots, *saved) != live)
                    return ctx_.host->showToast("The open project changed. Review the move again.");
                job<void>("UPDATE FILES AND PROJECT LINKS", [scan, saved, refs] {
                    return libfiles::relocate(scan, *saved, refs);
                }, [this, scan, saved, path, root](const auto& moved) {
                    // Earlier originals can already have moved if a later path fails during cleanup.
                    auto completed = *saved;
                    if (! moved)
                        std::erase_if(completed, [](const auto& change) {
                            std::error_code ec;
                            return fs::exists(change.source, ec) || ! fs::is_regular_file(change.target, ec);
                        });
                    auto pool = ctx_.bus->project().samples;
                    if (libfiles::rebind(pool, scan.roots, completed))
                    {
                        ctx_.bus->endGroup();
                        if (ctx_.bus->execute(edit::makeSetValue("RELINK MOVED FILES", domain::samplePoolValue(),
                                                                std::move(pool), edit::Coalesce::No)))
                            ctx_.bus->history().clear();
                    }
                    for (const auto& change : completed)
                        marked_.erase(change.source);
                    ctx_.host->showToast(moved ? "Files moved" : moved.error().message);
                    folder(path, root, false);
                }, true);
            });
        });
    }

    void reviewTrash(const fs::path& file, const fs::path& root, std::function<void()> done = {})
    {
        const auto source = libfiles::inspectTrashSource(root, file);
        if (! source)
            return ctx_.host->showToast(source.error().message);
        const auto scan = catalog();
        const libfiles::Change selected {file, {}};
        if (libfiles::uses(ctx_.bus->project().samples, scan.roots, {&selected, 1}))
            return info("FILE IN USE", {"The open project links to " + file.filename().string()});
        job<libfiles::References>("CHECK PROJECT REFERENCES", [scan, selected] {
            return libfiles::references(scan, {&selected, 1});
        }, [this, selected, root, source = source.value(), done = std::move(done)](const auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            if (! result.value().native.empty() || ! result.value().stock.empty() || ! result.value().recovery.empty())
            {
                const auto& refs = result.value();
                const auto& names = ! refs.native.empty() ? refs.native : ! refs.stock.empty() ? refs.stock : refs.recovery;
                return info("FILE IN USE", {names.front().filename().string()});
            }
            confirm("MOVE TO TRASH", {selected.source.filename().string()}, "MOVE TO TRASH", [this, root, selected, source, done] {
                if (writableRoot(selected.source).empty())
                    return ctx_.host->showToast("This location is no longer writable");
                const auto current = catalog();
                if (libfiles::uses(ctx_.bus->project().samples, current.roots, {&selected, 1}))
                    return ctx_.host->showToast("The open project now uses this file");
                job<void>("MOVE TO TRASH", [current, selected, source] {
                    const auto refs = libfiles::references(current, {&selected, 1});
                    if (! refs)
                        return base::Result<void>(refs.error());
                    if (! refs.value().native.empty() || ! refs.value().stock.empty() || ! refs.value().recovery.empty())
                        return base::Result<void>::failure("A project now uses this file");
                    return libfiles::trash(source);
                }, [this, selected, root, done](const auto& moved) {
                    if (moved)
                        marked_.erase(selected.source);
                    ctx_.host->showToast(moved ? "Moved to Trash" : moved.error().message);
                    if (done)
                    {
                        if (moved)
                            done();
                    }
                    else
                        folder(selected.source.parent_path(), root, false);
                }, true);
            });
        });
    }

    void showTrash(const fs::path& root)
    {
        job<std::vector<libfiles::TrashItem>>("OPEN TRASH", [root] { return libfiles::trashed(root); },
                                             [this, root](const auto& r) {
            if (! r)
                return ctx_.host->showToast(r.error().message);
            std::vector<Entry> entries;
            for (const auto& item : r.value())
                entries.push_back({item.original.filename().string(), [this, root, item] {
                    confirm("RESTORE FILE", {item.original.lexically_relative(root).string()}, "RESTORE", [this, root, item] {
                        job<void>("RESTORE FILE", [root, item] { return libfiles::restore(root, item); },
                                  [this, root](const auto& restored) {
                            ctx_.host->showToast(restored ? "File restored" : restored.error().message);
                            showTrash(root);
                        });
                    });
                }});
            list("TRASH", std::move(entries));
        });
    }

    void scanUnused(const fs::path& path)
    {
        auto scan = catalog();
        job<std::vector<fs::path>>("FIND UNUSED SAMPLES", [scan, path, open = ctx_.bus->project().samples] {
            return libfiles::unused(scan, path, open);
        }, [this, path](const auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            std::vector<Entry> entries;
            for (const auto& file : result.value())
                entries.push_back({file.lexically_relative(path).string(), [this, file] { fileInfo(file); }});
            list("UNUSED SAMPLES", std::move(entries));
        });
    }

    AppContext& ctx_;
    std::map<fs::path, bool> marked_;
    bool busy_ = false;
    std::unique_ptr<services::library::Workers> worker_;
};
} // namespace

void registerFilesApp(UiRouter& router, AppContext& context)
{
    auto files = std::make_shared<Files>(context);
    router.addFrame([files](double) { files->frame(); });
    context.trashSample = [weak = std::weak_ptr<Files>(files)](const fs::path& file, std::function<void()> done) {
        const auto service = weak.lock();
        return service && service->trashSample(file, std::move(done));
    };
    router.addCommand("system.files", [files](const gui::UiCommand&) { return files->open(); });
}
} // namespace app
