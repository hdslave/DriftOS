#include "app/views/system/SystemViews.h"

#include "app/views/system/Chop.h"
#include "app/views/system/ChopWaveform.h"
#include "app/views/FileOrder.h"
#include "app/views/FolderCounts.h"
#include "app/Document.h"
#include "app/SampleHost.h"
#include "app/SampleVolumes.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "base/Log.h"
#include "base/StickFolders.h"
#include "base/ZeroCrossing.h"
#include "base/os/File.h"
#include "domain/LibraryFiles.h"
#include "domain/MidiImport.h"
#include "domain/ModelSlots.h"
#include "domain/Projects.h"
#include "domain/SampleEdits.h"
#include "domain/SliceEdits.h"
#include "edit/SetValue.h"
#include "engine/voice/stretch/StretchMode.h"
#include "params/Params.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ColumnSpec.h"
#include "gui/core/UiState.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/SettingPopup.h"
#include "gui/popups/SampleName.h"
#include "base/os/Fpu.h"
#include "hal/Platform.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/library/AudioFile.h"
#include "services/library/FileOps.h"
#include "services/library/Locations.h"
#include "services/library/Workers.h"
#include "services/interop/sp16/StockDisk.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <type_traits>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

namespace app
{
namespace
{
namespace fs = std::filesystem;
namespace sp = services::interop::sp16;
namespace libfiles = domain::libraryFiles;
using services::library::FileOps;
namespace lib = services::library;
constexpr std::size_t kMaxMidiFileBytes = 16u << 20; // bounded Standard MIDI file input
// TRASH AUTO-EMPTY (UTILITY > SYSTEM, "files.trashAutoEmpty"): OFF, 7 DAYS, 30 DAYS
constexpr int kTrashAutoEmptyDays[] = {0, 7, 30};
constexpr std::string_view kBusy = "A file operation is still in progress";
constexpr std::array<std::string_view, 3> kAfterExport {"FILES ONLY", "LOAD TO TRACK", "MAKE KIT"}; // chop::AfterExport

struct Entry
{
    std::string label;
    std::function<void()> action;
    fs::path audio {};
    std::string_view detail {};
    fs::path folder {};
    FolderCounts::Cell count {};
};

struct FileProgress
{
    chop::Progress progress;
    gui::Progress* popup = nullptr; // owned by the shell; cleared immediately on cancellation
};

class Files : public std::enable_shared_from_this<Files>
{
public:
    explicit Files(AppContext& context) : ctx_(context) {}

    ~Files()
    {
        if (progress_)
            progress_->progress.cancelled = true;
        if (audition_)
            audition_->cancelled = true;
    }

    void frame()
    {
        if (worker_)
            worker_->pump();
        if (progress_ && progress_->popup != nullptr)
            progress_->popup->set(progress_->progress.fraction.load(std::memory_order_relaxed));
    }

    bool open()
    {
        if (ctx_.host == nullptr || ctx_.document == nullptr || ctx_.bus == nullptr)
            return false;
        const auto root = ctx_.document->dataDir();
        emptyOldTrash();
        std::vector<Entry> entries {{"LIBRARY", [this, root] { folder(root, root, false); }}};
        if (const auto inside = insideRoot(); ! inside.empty())
            entries.push_back({"SAVED TO INTERNAL", [this, inside] { folder(inside, inside, false); }});
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
            {
                const auto path = filesDriveRoot(volume);
                if (path.empty())
                    continue;
                const auto label = volume.removable
                    ? "ALL FILES (WHOLE USB STICK) " + volumeDisplayLabel(volume)
                    : "ALL FILES (" + path.filename().string() + ")";
                entries.push_back({label, [this, path, ro = volume.readOnly] { folder(path, path, ro); }});
            }
        list("FILES", std::move(entries));
        return true;
    }

    bool nameSample(AppContext::SampleNameRequest action)
    {
        if (busy_ || ! ctx_.document || ! ctx_.host || ! ctx_.bus ||
            ! lib::isAudioFileName(action.file.filename().string()))
            return false;
        const auto root = writableRoot(action.file);
        if (root.empty() || (ctx_.samples && ctx_.samples->library().isReadOnly(action.file)))
        {
            ctx_.host->showToast("This sample is read-only or unavailable");
            return false;
        }
        const auto file = action.file;
        rename(file, file.parent_path(), root, std::move(action));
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

    bool openChop(const fs::path& file)
    {
        if (! canChop(file))
            return false;
        if (! askGoOn(file, [this, file] { chopSettings(file); }))
            chopSettings(file);
        return true;
    }

    // The slice editor on a file that a track plays, with the track's cuts.
    bool openChopAt(const fs::path& file, AppContext::ChopCuts cuts)
    {
        if (cuts.starts.empty() || ! canChop(file))
            return false;
        // The song can go on to another scene before the question is answered and the file is read.
        auto open = [this, file, cuts = std::move(cuts), generation = ctx_.bus->generation(), scene = shownScene(),
                     options = chopDefaults()] { editTrackSlices(file, cuts, generation, scene, options); };
        if (! askGoOn(file, open))
            open();
        return true;
    }

private:
    lib::Workers& workers()
    {
        if (! worker_)
            worker_ = std::make_unique<lib::Workers>(ctx_.platform ? ctx_.platform->threadMap() : base::threads::ThreadMap {}, 1);
        return *worker_;
    }

    // On a stick without a start menu a folder "data" or "updates" is the user's own.
    libfiles::DriveKind stickKind(const fs::path& mount) const
    {
        std::error_code ec;
        return mount == ctx_.document->bootUsbRoot() || fs::exists(mount / "autoexec.bin", ec)
                   ? libfiles::DriveKind::BootUsb
                   : libfiles::DriveKind::Usb;
    }

    // What DriftOS saved on the internal storage (SAVE TO), which is not in the sampler folder that the volume shows.
    fs::path insideRoot() const
    {
        const auto& place = ctx_.document->place();
        std::error_code ec;
        const auto root = place.insideReady() ? base::stick::listed(place.inside(), base::stick::kPlayer) : fs::path {};
        return ! root.empty() && fs::is_directory(fs::symlink_status(root, ec)) ? root : fs::path {};
    }

    libfiles::DriveKind driveKind(const fs::path& root) const
    {
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
                if (volume.removable && root == volume.mountPoint)
                    return stickKind(root);
        return libfiles::DriveKind::Library;
    }

    bool canChange(const fs::path& root, const fs::path& path, const fs::path& source = {}) const
    {
        const auto data = ctx_.document->dataDir();
        bool available = root == data || (! root.empty() && root == insideRoot());
        auto kind = libfiles::DriveKind::Library;
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
            {
                const fs::path mount(volume.mountPoint);
                if (mount.empty())
                    continue;
                if (volume.readOnly && (path == mount || lib::safeRelativePath(path.lexically_relative(mount).generic_string())))
                    return false;
                if (root == filesDriveRoot(volume))
                {
                    available = true;
                    if (volume.removable)
                        kind = stickKind(root);
                }
            }
        return available && libfiles::reachableDrivePath(root, path) &&
               libfiles::driveProtection(root, kind, path, source).lock == libfiles::WriteLock::None;
    }

    // A location whose Trash FILES may change: not on a read-only volume, reached without links, and not a protected
    // tree (where FILES offers no TRASH either).
    bool trashable(const fs::path& root) const
    {
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
            {
                const fs::path mount(volume.mountPoint);
                if (! mount.empty() && volume.readOnly &&
                    (root == mount || lib::safeRelativePath(root.lexically_relative(mount).generic_string())))
                    return false;
            }
        return libfiles::reachableDrivePath(root, root) &&
               libfiles::driveProtection(root, driveKind(root), root).lock != libfiles::WriteLock::Tree;
    }

    // TRASH AUTO-EMPTY (ported from tristantinus's SP-16 APP, its own rule): each time FILES opens, the Trash entries
    // older than the setting go for good from every writable location's Trash, on the FILES worker (never the UI or
    // audio thread); each removed file is logged.
    void emptyOldTrash()
    {
        auto& values = ctx_.host->values();
        constexpr std::string_view key = "files.trashAutoEmpty";
        const int choice = values.spec(key) != nullptr ? static_cast<int>(std::lround(values.get(key, 0))) : 0;
        const int days = choice > 0 && choice < static_cast<int>(std::size(kTrashAutoEmptyDays))
                             ? kTrashAutoEmptyDays[static_cast<std::size_t>(choice)]
                             : 0;
        if (days <= 0 || emptying_)
            return;
        std::vector<fs::path> roots;
        const auto add = [&](const fs::path& root) {
            if (! root.empty() && std::find(roots.begin(), roots.end(), root) == roots.end() && trashable(root))
                roots.push_back(root);
        };
        add(ctx_.document->dataDir());
        add(insideRoot());
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
                if (! volume.readOnly)
                    add(filesDriveRoot(volume));
        if (roots.empty())
            return;
        emptying_ = true;
        workers().run([roots, days, now = std::chrono::system_clock::now()] {
            int removed = 0;
            for (const auto& root : roots)
            {
                const auto r = libfiles::emptyTrashOlderThan(root, days, now);
                if (! r)
                {
                    APP_LOG_WARN("files", "trash auto-empty: %s: %s", root.string().c_str(), r.error().message.c_str());
                    continue;
                }
                for (const auto& original : r.value().removed)
                    APP_LOG_INFO("files", "trash auto-empty: removed %s (trashed over %d days ago)",
                                 original.string().c_str(), days);
                if (r.value().failed > 0)
                    APP_LOG_WARN("files", "trash auto-empty: %d item(s) in %s could not be removed", r.value().failed,
                                 root.string().c_str());
                removed += static_cast<int>(r.value().removed.size());
            }
            if (removed > 0)
                APP_LOG_INFO("files", "trash auto-empty: %d item(s) removed", removed);
        }, [weak = weak_from_this()] {
            if (const auto self = weak.lock())
                self->emptying_ = false;
        });
    }

    fs::path writableRoot(const fs::path& file) const
    {
        const auto data = ctx_.document->dataDir();
        if (canChange(data, file))
            return data;
        if (const auto inside = insideRoot(); canChange(inside, file))
            return inside;
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
            {
                const auto root = filesDriveRoot(volume);
                if (! root.empty() && canChange(root, file))
                    return root;
            }
        return {};
    }

    void list(std::string_view title, std::vector<Entry> entries, bool preview = false,
              std::function<void()> back = {})
    {
        auto items = std::make_shared<std::vector<Entry>>(std::move(entries));
        gui::ListRequest request;
        request.title = title;
        request.onBack = std::move(back);
        for (std::size_t i = 0; i < items->size(); ++i)
            request.items.push_back({(*items)[i].label, {}, {}, static_cast<int>(i), true, (*items)[i].detail});
        if (request.items.empty())
            request.items.push_back({"EMPTY FOLDER", {}, {}, -1});
        request.onChoose = [items, preview, weak = weak_from_this()](int, const gui::ListItem& item) {
            if (auto self = weak.lock(); self && preview)
                self->previewFile({});
            if (item.value >= 0)
                (*items)[static_cast<std::size_t>(item.value)].action();
        };
        if (preview)
        {
            request.rowDetail = [items, weak = weak_from_this()](int index) -> std::string_view {
                if (index < 0 || static_cast<std::size_t>(index) >= items->size())
                    return {};
                auto& row = (*items)[static_cast<std::size_t>(index)];
                auto self = weak.lock();
                if (! self || row.folder.empty())
                    return row.detail;
                if (row.count)
                    return *row.count;
                return self->counts_.label(row.count, row.folder, FolderCounts::View::Files, self->workers(), [weak] {
                    if (auto files = weak.lock())
                        files->ctx_.host->requestRedraw();
                }, row.detail);
            };
            request.onFocus = [items, weak = weak_from_this()](const gui::ListItem& item) {
                if (auto self = weak.lock(); self && item.value >= 0)
                    self->previewFile((*items)[static_cast<std::size_t>(item.value)].audio);
            };
            request.onCancel = [weak = weak_from_this()] {
                if (auto self = weak.lock())
                    self->previewFile({});
            };
        }
        ctx_.host->showList(std::move(request));
    }

    void previewFile(const fs::path& file)
    {
        if (ctx_.samples != nullptr)
            ctx_.samples->preview().focus(file);
    }

    struct FileRow : FileOrderKey
    {
        bool protectedItem = false;
    };
    struct FolderListing
    {
        libfiles::Protection guard;
        std::vector<FileRow> files;
    };

    void folder(const fs::path& path, const fs::path& root, bool readOnly)
    {
        job<FolderListing>("READING FOLDER",
            [path, root, kind = driveKind(root), order = order_](chop::Progress& progress) -> base::Result<FolderListing> {
                FolderListing listing;
                listing.guard = libfiles::driveProtection(root, kind, path);
                std::error_code ec;
                for (auto it = fs::directory_iterator(path, ec); ! ec && it != fs::directory_iterator(); it.increment(ec))
                {
                    if (progress.cancelled.load(std::memory_order_relaxed))
                        return base::Result<FolderListing>::failure("Cancelled");
                    if (! visibleFilesEntry(*it))
                        continue;
                    std::error_code typeError;
                    FileRow key;
                    key.name = it->path().filename().string();
                    key.folder = it->is_directory(typeError);
                    if (typeError)
                        continue;
                    if (order != base::FileOrder::AToZ && order != base::FileOrder::ZToA)
                        key.prepare(it->path());
                    key.protectedItem = libfiles::driveProtection(root, kind, it->path()).lock != libfiles::WriteLock::None;
                    listing.files.push_back(std::move(key));
                }
                if (ec)
                    return base::Result<FolderListing>::failure("Could not read the folder. Check storage.");
                std::sort(listing.files.begin(), listing.files.end(),
                          [order](const auto& a, const auto& b) { return a.compare(b, order) < 0; });
                return listing;
            },
            [this, path, root, readOnly](const base::Result<FolderListing>& result) {
                if (! result)
                    return ctx_.host->showToast(result.error().message);
                showFolder(path, root, readOnly, result.value());
            });
    }

    void showFolder(const fs::path& path, const fs::path& root, bool readOnly, const FolderListing& listing)
    {
        std::vector<Entry> actions;
        const auto back = [this, path, root, readOnly] {
            if (path == root)
                open();
            else
                folder(path.parent_path(), root, readOnly);
        };
        actions.push_back({path == root ? "LOCATIONS" : "PARENT FOLDER", back});
        actions.push_back({"SORT   " + std::string(base::kFileOrderLabels[static_cast<std::size_t>(order_)]),
            [this, path, root, readOnly] {
                gui::ListRequest sort;
                sort.title = "SORT FILES";
                sort.current = static_cast<int>(order_);
                for (const auto label : base::kFileOrderChoices)
                    sort.items.push_back({label, {}, {}, static_cast<int>(sort.items.size())});
                sort.onChoose = [this, path, root, readOnly](int index, const gui::ListItem&) {
                    order_ = base::fileOrder(index);
                    folder(path, root, readOnly);
                };
                sort.onBack = [this, path, root, readOnly] { folder(path, root, readOnly); };
                ctx_.host->showList(std::move(sort));
            }});
        const auto guard = listing.guard;
        addProtection(actions, guard, readOnly);
        if (ctx_.samples != nullptr)
        {
            const bool on = ctx_.samples->preview().enabled();
            actions.push_back({on ? "PREVIEW ON" : "PREVIEW OFF", [this, path, root, readOnly, on] {
                ctx_.host->values().set("browse.preview", 0, on ? 0.0f : 1.0f);
                folder(path, root, readOnly);
            }});
            actions.push_back({"PREVIEW SETTING", [this] { ctx_.host->open("browse.setting"); }}); // VOLUME, MONITOR
        }
        actions.push_back({"DISK SPACE", [this, path] {
            std::error_code ec;
            const auto space = fs::space(path, ec);
            if (ec)
                return ctx_.host->showToast("Could not read disk space");
            info("DISK SPACE", {sizeText(space.available) + " free", sizeText(space.capacity) + " total"});
        }});
        if (! readOnly && guard.lock != libfiles::WriteLock::Tree)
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
        for (const auto& entry : listing.files)
        {
            auto child = path / entry.name;
            const auto detail = entry.protectedItem ? "SYSTEM" : "";
            if (entry.folder)
                actions.push_back({child.filename().string() + "/", [this, child, root, readOnly] {
                    folder(child, root, readOnly);
                }, {}, detail, child});
            else
                actions.push_back({(marked_.contains(child) ? std::string("✓ ") : std::string{}) + child.filename().string(), [this, child, path, root, readOnly] {
                    chooseFile(child, path, root, readOnly);
                }, lib::isAudioFileName(child.filename().string()) ? child : fs::path {}, detail});
        }
        list("FILES", std::move(actions), true, back);
    }

    void addProtection(std::vector<Entry>& actions, libfiles::Protection guard, bool readOnly)
    {
        if (readOnly || guard.lock != libfiles::WriteLock::None)
            actions.push_back({"PROTECTED: WHY?", [this, guard, readOnly] {
                info("PROTECTED", {readOnly ? "This volume is read-only" : std::string(guard.reason),
                     ! readOnly && guard.lock == libfiles::WriteLock::Item ? "You can edit the contents."
                                                                          : "Files can be read and copied out."});
            }});
    }

    void chooseFile(const fs::path& file, const fs::path& path, const fs::path& root, bool readOnly)
    {
        std::vector<Entry> actions;
        if (domain::projects::extensionIs(file, ".mid") || domain::projects::extensionIs(file, ".midi"))
            actions.push_back({"IMPORT TO TRACK", [this, file] { confirmImport(file); }});
        actions.push_back({"FILE INFO", [this, file] { fileInfo(file); }});
        if (lib::isAudioFileName(file.filename().string()))
            actions.push_back({"OPEN IN CHOP", [this, file] { openChop(file); }});
        const auto guard = libfiles::driveProtection(root, driveKind(root), file);
        const bool locked = readOnly || guard.lock != libfiles::WriteLock::None;
        addProtection(actions, guard, readOnly);
        actions.push_back({marked_.contains(file) ? "CLEAR MARK" : locked ? "MARK FOR COPY" : "MARK FOR COPY OR MOVE",
                           [this, file, path, root, readOnly, locked] {
            if (! marked_.erase(file))
                marked_.emplace(file, locked);
            folder(path, root, readOnly);
        }});
        if (! locked)
        {
            if (lib::isAudioFileName(file.filename().string()))
                actions.push_back({"NORMALIZE (COPY)", [this, file, path, root] { normalizeCopy(file, path, root); }});
            actions.push_back({"RENAME", [this, file, path, root] { rename(file, path, root); }});
            actions.push_back({"MOVE TO TRASH", [this, file, root] { reviewTrash(file, root); }});
        }
        actions.push_back({"BACK TO FILES", [this, path, root, readOnly] { folder(path, root, readOnly); }});
        list("FILE ACTIONS", std::move(actions), false, [this, path, root, readOnly] { folder(path, root, readOnly); });
    }

    chop::Options chopDefaults() const
    {
        chop::Options options;
        if (const auto* state = ctx_.state())
            options.destinationTrack = state->selectedTrack - 1;
        options.bpm = std::clamp(ctx_.bus->project().settings.tempo, chop::kMinBpm, chop::kMaxBpm);
        options.zeroSnap = ctx_.host->values().get("wave.zeroSnap", 0) >= 0.5f;
        return options;
    }

    bool canChop(const fs::path& file)
    {
        if (ctx_.document == nullptr || ctx_.host == nullptr || ! lib::isAudioFileName(file.filename().string()))
            return false;
        if (busy_)
            ctx_.host->showToast(kBusy);
        return ! busy_;
    }

    static bool sameFile(const fs::path& a, const fs::path& b)
    {
        std::error_code ec;
        return a == b || fs::equivalent(a, b, ec);
    }

    // Whether that track of the current scene plays this file now.
    int shownScene() const { return ctx_.state() != nullptr ? ctx_.state()->scene - 1 : -1; }

    bool trackPlays(int scene, int track, const fs::path& file) const
    {
        if (ctx_.samples == nullptr || scene < 0)
            return false;
        const auto playing = ctx_.samples->tracks().file(base::SceneIndex {scene}, base::TrackIndex {track});
        return ! playing.empty() && (sameFile(playing, file) || copyOf(file, playing));
    }

    // A SAVE has put `file` into the open project as `copy`, and `file` has not been replaced by another since, as far as
    // its size tells.
    bool copyOf(const fs::path& file, const fs::path& copy) const
    {
        if (ctx_.samples == nullptr || ctx_.bus == nullptr)
            return false;
        const auto& roots = ctx_.samples->tracks().roots();
        std::error_code ec;
        if (roots.bundle.empty() || copy.parent_path() != roots.bundle / lib::kBundleSamplesFolder ||
            fs::file_size(file, ec) != fs::file_size(copy, ec) || ec)
            return false;
        return std::ranges::any_of(ctx_.bus->project().samples, [&](const auto& ref) {
            const auto* before = ctx_.bus->adoptedFrom(ref);
            const auto was = before != nullptr ? lib::resolveSamplePath(*before, roots) : std::nullopt;
            const auto now = was ? lib::resolveSamplePath(ref.path, roots) : std::nullopt;
            return now && *now == copy && sameFile(*was, file);
        });
    }

    // The tempo a track plays its sample at: its SOURCE BPM, else the file's own, else the one TIME STRETCH makes of its
    // length, which is only a guess where the track is not stretched by it.
    struct Tempo
    {
        double bpm = 0;
        bool known = false;
    };
    Tempo playedTempo(int shown, int track) const
    {
        const base::SceneIndex scene {shown};
        const base::TrackIndex at {track};
        const auto& project = ctx_.bus->project();
        const auto& playback = project.scenes[static_cast<std::size_t>(scene.value())].tracks[static_cast<std::size_t>(track)].playback;
        const auto* buffer = ctx_.samples->tracks().current(scene, at);
        const auto tag = ctx_.samples->tracks().tempo(scene, at);
        const auto tempo = engine::voice::stretch::sampleTempo(playback.sourceBpm > 0 ? playback.sourceBpm : tag.bpm, tag.bars,
                                                               static_cast<double>(buffer->frames) / buffer->sampleRate,
                                                               project.settings.tempo);
        const bool stretched = playback.stretch == model::StretchMode::Resample || model::usesMasterTempo(playback.stretch);
        return {tempo.bpm, stretched || ! tempo.estimated};
    }

    static void takeTempo(chop::Options& options, double bpm)
    {
        if (bpm < chop::kMinBpm || bpm > chop::kMaxBpm)
            return;
        options.bpm = bpm;
        options.bpmKnown = true;
    }

    // CHOP's settings page. It closes while the slice editor is open and comes back as it was.
    struct ChopSettings
    {
        fs::path file;
        chop::Options options;
        gui::SettingPopup* page = nullptr; // owned by the shell; null while it is closed
    };
    using Settings = std::shared_ptr<ChopSettings>;
    static constexpr int kModeRow = 0, kBpmRow = 2, kEditRow = 10;

    void chopSettings(const fs::path& file)
    {
        auto settings = std::make_shared<ChopSettings>(ChopSettings {file, chopDefaults()});
        auto& options = settings->options;
        if (const int scene = shownScene(); trackPlays(scene, options.destinationTrack, file))
            if (const auto tempo = playedTempo(scene, options.destinationTrack); tempo.known)
                takeTempo(options, tempo.bpm);
        settingsPage(settings);
        if (options.bpmKnown)
            return;
        auto bpm = std::make_shared<double>(0.0);
        workers().run([file, bpm] { *bpm = chop::fileTempo(file); }, [weak = std::weak_ptr<ChopSettings>(settings), bpm] {
            const auto open = weak.lock();
            if (! open || open->options.bpmKnown) // typed meanwhile
                return;
            takeTempo(open->options, *bpm);
            if (open->page)
                open->page->setValue(kBpmRow, static_cast<float>(open->options.bpm));
        });
    }

    void settingsPage(const Settings& settings, int focus = 0)
    {
        using Kind = gui::ColumnSpec::Kind;
        static constexpr gui::ColumnSpec parts {.label = "EQUAL PARTS", .kind = Kind::Integer, .minValue = 1, .maxValue = 999};
        static constexpr gui::ColumnSpec bpm {.label = "SOURCE / GRID BPM", .kind = Kind::Continuous,
            .minValue = static_cast<float>(chop::kMinBpm), .maxValue = static_cast<float>(chop::kMaxBpm), .coarseStep = 1,
            .fineStep = 0.1f};
        static constexpr gui::ColumnSpec beats {.label = "BEATS PER SLICE", .kind = Kind::Continuous,
            .minValue = 0.25f, .maxValue = 16, .coarseStep = 1, .fineStep = 0.25f};
        static constexpr gui::ColumnSpec first {.label = "FIRST CUT (SECONDS)", .kind = Kind::Continuous,
            .minValue = 0, .maxValue = 86400, .coarseStep = 1, .fineStep = 0.01f};
        static constexpr gui::ColumnSpec sensitivity {.label = "TRANSIENT SENSITIVITY", .kind = Kind::Integer,
            .minValue = 1, .maxValue = 100};
        static constexpr gui::ColumnSpec track {.label = "DESTINATION TRACK", .kind = Kind::Integer,
            .minValue = 1, .maxValue = base::kTracks};
        const auto& now = settings->options;
        gui::SettingRequest request;
        request.title = "CHOP";
        request.focus = focus;
        request.rows = {{"CUT MODE", {"EQUAL", "BPM GRID", "TRANSIENT", "MANUAL"}, static_cast<int>(now.mode)},
                        {parts.label, {}, 0, &parts, static_cast<float>(now.parts)},
                        {bpm.label, {}, 0, &bpm, static_cast<float>(now.bpm)},
                        {beats.label, {}, 0, &beats, static_cast<float>(now.beats)},
                        {first.label, {}, 0, &first, static_cast<float>(now.firstSeconds)},
                        {sensitivity.label, {}, 0, &sensitivity, static_cast<float>(now.sensitivity)},
                        {"MANUAL CUT TIMES", {}, 0, nullptr, 0, false, true},
                        {"ZERO SNAP", {"OFF", "ON"}, now.zeroSnap ? 1 : 0},
                        {"NORMALIZE EACH SLICE", {"OFF", "ON"}, now.normalize ? 1 : 0},
                        {"EXPORT TO SAMPLES", {}, 0, nullptr, 0, false, true},
                        {"EDIT SLICES", {}, 0, nullptr, 0, false, true},
                        {"AFTER EXPORT", {kAfterExport.begin(), kAfterExport.end()}, static_cast<int>(now.after)},
                        {track.label, {}, 0, &track, static_cast<float>(now.destinationTrack + 1)},
                        {"CHOP IN PLACE ON TRACK", {}, 0, nullptr, 0, false, true}};
        request.onCancel = [settings] { settings->page = nullptr; };
        request.onCommit = [this, settings, options = &settings->options, file = settings->file](int row, int selected, float value) {
            switch (row)
            {
                case kModeRow: options->mode = static_cast<chop::Mode>(selected); break;
                case 1: options->parts = static_cast<int>(std::lround(value)); break;
                case kBpmRow: takeTempo(*options, static_cast<double>(value)); break;
                case 3: options->beats = static_cast<double>(value); break;
                case 4: options->firstSeconds = static_cast<double>(value); break;
                case 5: options->sensitivity = static_cast<int>(std::lround(value)); break;
                case 6: manualCuts(settings); break;
                case 7: // the wave screens' one switch
                    options->zeroSnap = selected != 0;
                    ctx_.host->values().set("wave.zeroSnap", 0, options->zeroSnap ? 1.0f : 0.0f);
                    break;
                case 8: options->normalize = selected != 0; break;
                case 9: exportChop(file, *options); break;
                case kEditRow: editChop(settings); break;
                case 11: options->after = static_cast<chop::AfterExport>(selected); break;
                case 12: options->destinationTrack = std::clamp(static_cast<int>(std::lround(value)) - 1, 0, base::kTracks - 1); break;
                case 13: chopInPlace(file, *options); break;
                default: break;
            }
        };
        auto page = std::make_unique<gui::SettingPopup>(std::move(request));
        auto* shown = page.get();
        settings->page = ctx_.host->showPopup(std::move(page)) != nullptr ? shown : nullptr;
    }

    // The slices a track plays, as the editor put them there or found them: what the next chop's steps, colors and AREA
    // follow. The track must still hold this sample with these cuts.
    struct Placed
    {
        std::uint64_t generation = 0; // the open project's …
        fs::path project;             // … and its file, empty when it was never saved
        int scene = 0, track = 0;
        std::string sample;
        model::SliceSettings slices;
        std::vector<chop::Cut> cuts; // … as the source has them, with the sounds the track gives them
        bool inPlan = false;         // the plan's REVERSE, PITCH and GAIN are these slices' own sounds
    };

    static constexpr std::size_t kPlaced = 32;

    struct ChopSession
    {
        chop::Options options {};
        std::shared_ptr<chop::SlicePlan> plan {};
        std::shared_ptr<chop::SliceView> view = std::make_shared<chop::SliceView>(); // kept through every page
        Settings settings {};            // the settings page it came from, null for a track's slices
        gui::PopupWidget* page = nullptr; // the page that shows, owned by the shell; null when none does
        bool fromWaveform = false;       // the slice page was opened there and goes back there
        std::vector<Placed> placed {}; // the latest last; UNDO and REDO bring the others back, up to kPlaced
        int ids = 0;                   // the last Slice::id given
        enum class Target { Selected, Marked, All } target = Target::Selected;
        bool snapping = false;                // a worker looks for a zero crossing …
        struct Snap { std::size_t line; int direction; };
        std::optional<Snap> snapNext {};      // … and this line came to rest since
        int waveforms = 0;                    // how many WAVEFORM pages have closed: cuts stay as the last one showed them

        // What was opened, exported or put on a track: leaving loses nothing of it.
        struct Kept
        {
            chop::Slice slice;
            std::int64_t end;
            static Kept of(const chop::Cut& cut, bool marked = false)
            {
                Kept k {{}, cut.end};
                k.slice.start = cut.start;
                k.slice.marked = marked;
                k.slice.take(cut.sound);
                return k;
            }
            bool operator== (Kept k) const
            {
                k.slice.id = slice.id;
                return k.slice == slice && k.end == end;
            }
        };
        std::vector<Kept> kept {};
        void keepAll()
        {
            kept.clear();
            for (std::size_t i = 0; i < plan->slices.size(); ++i)
                keep(i);
        }
        void keep(std::size_t i) { kept.push_back({plan->slices[i], plan->boundary(i + 1)}); }
        bool saved(std::size_t i) const
        {
            return std::ranges::find(kept, Kept {plan->slices[i], plan->boundary(i + 1)}) != kept.end();
        }
        bool unsaved() const
        {
            for (std::size_t i = 0; i < plan->slices.size(); ++i)
                if (! saved(i))
                    return true;
            return false;
        }

        // The slice whose values the slice page shows: with MARKED as the target and this one unmarked, the first marked.
        const chop::Slice& shown() { return plan->slices[shownAt()]; }
        std::size_t shownAt()
        {
            const auto marked = std::ranges::find_if(plan->slices, &chop::Slice::marked);
            if (marked == plan->slices.end() && target == Target::Marked)
                target = Target::Selected;
            return target == Target::Marked && ! plan->slices[view->selected].marked
                       ? static_cast<std::size_t>(marked - plan->slices.begin())
                       : view->selected;
        }

        template <class Change> void process(Change change)
        {
            for (std::size_t i = 0; i < plan->slices.size(); ++i)
                if (target == Target::All || (target == Target::Marked ? plan->slices[i].marked : i == view->selected))
                    change(plan->slices[i]);
        }
    };
    using Session = std::shared_ptr<ChopSession>;

    void editChop(const Settings& settings)
    {
        job<chop::SlicePlan>("PREPARE SLICES", [file = settings->file, options = settings->options](chop::Progress& progress) {
            return chop::planSlices(file, options, progress, true);
        }, [this, settings](auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            auto session = std::make_shared<ChopSession>();
            session->plan = std::make_shared<chop::SlicePlan>(std::move(result.value()));
            session->options = settings->options;
            session->settings = settings;
            if (settings->page) // a page under the editor would leave no room for its dialogs
                settings->page->cancel();
            openEditor(session, true);
        });
    }

    void editTrackSlices(const fs::path& file, const AppContext::ChopCuts& cuts, std::uint64_t generation, int scene,
                         chop::Options options)
    {
        const int track = options.destinationTrack;
        options.parts = 1; // the file whole: the cuts are where the track has them
        options.zeroSnap = false;
        if (trackPlays(scene, track, file))
        {
            const auto tempo = playedTempo(scene, track);
            takeTempo(options, tempo.bpm);
            options.bpmKnown = options.bpmKnown && tempo.known;
        }
        job<chop::SlicePlan>("PREPARE SLICES", [file, options](chop::Progress& progress) {
            return chop::planSlices(file, options, progress, true);
        }, [this, options, file, generation, scene, track, at = cuts](auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            if (ctx_.bus->generation() != generation)
                return ctx_.host->showToast("Project changed. Reopen CHOP.");
            auto session = std::make_shared<ChopSession>();
            session->plan = std::make_shared<chop::SlicePlan>(std::move(result.value()));
            session->options = options;
            session->options.mode = chop::Mode::Transient; // AUTO SLICE in the editor: by transients
            auto& plan = *session->plan;
            auto placed = trackPlays(scene, track, file) ? placedOn(scene, track, plan.rate, plan.frames) : std::nullopt;
            if (placed)
                for (auto& cut : placed->cuts)
                    cut.id = ++session->ids;
            const bool shown = placed && ! at.sounds.empty(); // the slices as the track has them by now
            plan.slices.clear();
            for (std::size_t i = 0; i < (shown ? placed->cuts.size() : at.starts.size()); ++i)
            {
                const auto start = std::clamp<std::int64_t>(
                    shown ? placed->cuts[i].start : std::llround(at.starts[i] * static_cast<double>(plan.frames)), 0, plan.frames - 1);
                if (! plan.slices.empty() && start <= plan.slices.back().start)
                    continue;
                if (static_cast<int>(i) <= at.selected)
                    session->view->selected = plan.slices.size();
                auto& slice = plan.slices.emplace_back();
                slice.start = start;
                if (placed && i < placed->cuts.size())
                    slice.id = placed->cuts[i].id;
                if (shown)
                    slice.take(placed->cuts[i].sound);
                else if (i < at.sounds.size())
                    slice.take(at.sounds[i]);
            }
            if (placed)
            {
                placed->inPlan = shown;
                session->placed.push_back(std::move(*placed));
            }
            openEditor(session, at.selected < 0);
        });
    }

    void openEditor(const Session& session, bool opening)
    {
        session->keepAll();
        std::erase_if(editors_, [&](const Session& s) { // an older one of this file has cuts of what it was then
            return ! s->unsaved() || sameFile(s->plan->source, session->plan->source);
        });
        editors_.push_back(session);
        slicesPage(session, opening);
    }

    const model::Track& trackAt(int scene, int track) const
    {
        return ctx_.bus->project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    }

    // The slices the editor knows a track by, while that has the sample they are of. Null: it knows none.
    Placed* placedNow(const Session& session) const
    {
        const auto generation = ctx_.bus->generation();
        const auto& project = ctx_.document->bundle();
        auto& all = session->placed;
        const auto found = std::find_if(all.rbegin(), all.rend(), [&](const Placed& p) {
            const auto& track = trackAt(p.scene, p.track);
            return track.playback.sample == p.sample && // … and it is the same project, opened again or not
                   (p.generation == generation || track.slices == p.slices || (! p.project.empty() && p.project == project));
        });
        if (found == all.rend())
            return nullptr;
        std::rotate(found.base() - 1, found.base(), all.end());
        all.back().generation = generation;
        all.back().project = project;
        return &all.back();
    }

    // Two cuts this far apart are one that ZERO SNAP or a rate's rounding moved.
    static std::int64_t nearFrames(double rate) { return base::zero::frames(base::zero::kNearMs, rate); }

    double projectRatio(double bpm) const
    {
        const double ratio = bpm / std::clamp(ctx_.bus->project().settings.tempo, chop::kMinBpm, chop::kMaxBpm);
        return std::abs(ratio - 1.0) < 1e-4 ? 1.0 : ratio;
    }

    void followTempo(const Session& session) const
    {
        for (auto& slice : session->plan->slices)
            if (slice.toProject)
                slice.durationRatio = projectRatio(session->options.bpm);
    }

    // What SLICE, UNDO or a new tempo changed since the editor last looked comes into it, so it shows what it will write.
    // True when that changed the list: it is shown again, to be looked at before the slices go anywhere.
    bool lookAgain(const Session& session)
    {
        using Kept = ChopSession::Kept;
        followTempo(session);
        auto* was = placedNow(session);
        if (was == nullptr || ! was->inPlan || was->slices == trackAt(was->scene, was->track).slices)
            return false;
        auto& plan = *session->plan;
        auto now = placedOn(was->scene, was->track, plan.rate, plan.frames, was);
        if (! now)
            return false;
        auto& selected = session->view->selected;
        const auto at = plan.slices[std::min(selected, plan.slices.size() - 1)];
        const bool moved = plan.catchUp(was->cuts, now->cuts, nearFrames(plan.rate), session->ids);
        selected = static_cast<std::size_t>(std::ranges::min_element(plan.slices, {}, [&](const chop::Slice& s) {
            return at.id != 0 && s.id == at.id ? -1 : std::abs(s.start - at.start); }) - plan.slices.begin());
        std::erase_if(session->kept, [&](const Kept& k) { // what the track had is not there any more
            return std::ranges::any_of(was->cuts, [&](const auto& cut) { return k == Kept::of(cut, k.slice.marked); });
        });
        for (const auto& cut : now->cuts)
            session->kept.push_back(Kept::of(cut));
        now->inPlan = true;
        *was = std::move(*now);
        if (moved)
        {
            slicesPage(session);
            ctx_.host->showToast("The track's slices have changed. Look at them again");
        }
        return moved;
    }

    // HOME and the screen keys close the editor with the edits still in it: its file asks about them when it is opened
    // again. False when there are none to go on with, or the file is another by now. `anew` drops them.
    bool askGoOn(const fs::path& file, std::function<void()> anew)
    {
        std::error_code ec;
        const auto modified = fs::last_write_time(file, ec);
        const auto left = std::ranges::find_if(editors_, [&](const Session& s) {
            return ((sameFile(s->plan->source, file) && (ec || modified == s->plan->modified)) ||
                    copyOf(s->plan->source, file)) && s->unsaved();
        });
        if (left == editors_.end())
            return false;
        gui::MessageRequest request;
        request.title = "GO ON WITH YOUR SLICE EDITS?";
        std::string of; // another track or scene can play this file too
        if (const auto* placed = placedNow(*left))
            of = " for track " + std::to_string(placed->track + 1) + " in scene " + std::to_string(placed->scene + 1);
        request.lines = {file.filename().string(),
                         "You changed its slices" + of + " and did not export them. START AGAIN drops the changes."};
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"START AGAIN", gui::ButtonStyle::Plain},
                           {"GO ON", gui::ButtonStyle::Primary}};
        request.onResult = [this, session = *left, start = std::move(anew)](int button) {
            if (button == 2)
                return lookAgain(session) ? void() : slicesPage(session);
            if (button != 1)
                return;
            std::erase(editors_, session);
            start();
        };
        ctx_.host->showMessage(std::move(request));
        return true;
    }

    void stopAudition()
    {
        if (! audition_)
            return;
        audition_->cancelled = true;
        audition_.reset();
        ctx_.samples->preview().stop();
    }

    void auditionSlice(const Session& session, std::size_t i)
    {
        if (! ctx_.samples)
            return;
        if (! workers().threads())
            return ctx_.host->showToast("No worker available for audition");
        if (audition_)
            stopAudition();
        else
            ctx_.samples->preview().stop();
        followTempo(session);
        const auto progress = std::make_shared<chop::Progress>();
        audition_ = progress;
        // Edits on the UI thread can continue while the worker prepares this audition.
        auto plan = std::make_shared<chop::SlicePlan>(session->plan->sourceOnly());
        plan->slices.push_back(session->plan->slices[i]);
        plan->end = session->plan->boundary(i + 1);
        using Clip = base::Result<lib::SampleBufferPtr>;
        auto clip = std::make_shared<std::optional<Clip>>();
        workers().run([clip, progress, plan, normalize = session->options.normalize] {
            try
            {
                clip->emplace(chop::auditionSlice(*plan, 0, normalize, *progress));
            }
            catch (...)
            {
                clip->emplace(Clip::failure("Could not prepare the audition"));
            }
        }, [weak = weak_from_this(), clip, progress, file = plan->source] {
            auto self = weak.lock();
            if (! self || self->audition_ != progress)
                return;
            if (auto& result = **clip; result)
                self->ctx_.samples->preview().playClip(file, std::move(result.value()));
            else
                self->ctx_.host->showToast(result.error().message);
        });
    }

    // ZERO SNAP for a line that came to rest. One read at a time: a knob's detents only ever leave the last one waiting.
    void snapLine(const Session& session, ChopSession::Snap snap)
    {
        auto& plan = *session->plan;
        const auto line = snap.line;
        if (line > plan.slices.size())
            return;
        if (session->snapping)
        {
            session->snapNext = snap;
            return;
        }
        session->snapping = true;
        const auto frame = plan.boundary(line);
        const auto lo = line > 0 ? plan.boundary(line - 1) + 1 : 0;
        const auto hi = line < plan.slices.size() ? plan.boundary(line + 1) - 1 : plan.frames;
        auto found = std::make_shared<std::int64_t>(frame);
        workers().run([found, source = plan.sourceOnly(), frame, lo, hi, direction = snap.direction] {
            chop::Progress progress;
            if (auto zero = chop::zeroFrame(source, frame, direction, lo, hi, progress))
                *found = zero.value();
        }, [weak = weak_from_this(), session, found, line, frame, page = session->waveforms] {
            const auto self = weak.lock();
            if (! self)
                return;
            session->snapping = false;
            auto& now = *session->plan;
            if (page == session->waveforms && line <= now.slices.size() && now.boundary(line) == frame && now.move(line, *found))
                self->ctx_.host->requestRedraw();
            if (const auto next = std::exchange(session->snapNext, std::nullopt))
                self->snapLine(session, *next);
        });
    }

    void exportEdited(const Session& session, int only = -1, bool marked = false)
    {
        stopAudition(); // the one worker has the export to do
        if (lookAgain(session))
            return;
        auto options = session->options;
        options.edited = std::make_shared<const chop::SlicePlan>(*session->plan);
        options.onlySlice = only;
        options.markedOnly = marked;
        exportChop(session->plan->source, std::move(options), session);
    }

    // --- the slice editor's pages: the list, one slice, the waveform. Each stays open under its dialogs, questions and
    // jobs, so whatever is cancelled or refused there leaves the slices and the page as they were.
    struct PageRow
    {
        std::string label;
        std::function<void()> action;
        std::function<std::string()> value {}; // on the right, read each time it is drawn
        bool stays = true;                     // the page stays open under what it does
    };

    void closePage(const Session& session)
    {
        if (session->page)
            session->page->cancel(); // clears session->page
    }

    void showPage(const Session& session, std::string title, std::vector<PageRow> rows, gui::ListRequest request)
    {
        struct Page
        {
            std::string title;
            std::vector<PageRow> rows;
            std::vector<std::string> values;
            bool open = true;
        };
        closePage(session);
        auto page = std::make_shared<Page>();
        page->title = "CHOP \xE2\x80\xBA " + std::move(title); // ›
        page->rows = std::move(rows);
        page->values.resize(page->rows.size());
        request.title = page->title;
        for (const auto& row : page->rows)
            request.items.push_back({.label = row.label, .stays = row.stays});
        // A closed page fades out with the values it had: its slice may be gone by then.
        request.rowDetail = [page](int i) {
            const auto n = static_cast<std::size_t>(i);
            if (page->open && page->rows[n].value)
                page->values[n] = page->rows[n].value();
            return std::string_view(page->values[n]);
        };
        const auto close = [this, page, session] {
            page->open = false;
            session->page = nullptr;
            stopAudition();
        };
        request.onChoose = [page, close](int i, const gui::ListItem&) {
            const auto& row = page->rows[static_cast<std::size_t>(i)];
            if (! row.stays)
                close();
            row.action();
        };
        request.onCancel = close;
        session->page = ctx_.host->showPopup(std::make_unique<gui::ListPopup>(std::move(request)));
    }

    // The row under the selector, on the list or the slice page.
    static int focusedRow(const Session& session) { return static_cast<const gui::ListPopup*>(session->page)->focusedItem(); }

    // Pad 1–16 selects its slice of the selected one's sixteen. False: there is none.
    static bool selectSlice(const Session& session, int pad)
    {
        const auto first = session->view->selected / base::kPads * base::kPads;
        const auto slice = first + static_cast<std::size_t>(pad - 1);
        if (slice >= session->plan->slices.size())
            return false;
        session->view->selected = slice;
        return true;
    }

    // `opening`: at the top of the list, with no slice chosen yet; else on the selected slice.
    void slicesPage(const Session& session, bool opening = false)
    {
        const auto& plan = *session->plan;
        session->view->selected = std::min(session->view->selected, plan.slices.size() - 1);
        std::vector<PageRow> rows;
        rows.push_back({"WAVEFORM", [this, session] { waveformPage(session); }, {}, false});
        rows.push_back({"CHOP IN PLACE ON TRACK " + std::to_string(session->options.destinationTrack + 1),
                        [this, session] { loadInPlace(session->plan, session->options, session); }});
        rows.push_back({"EXPORT ALL", [this, session] { exportEdited(session); }});
        if (std::ranges::any_of(plan.slices, &chop::Slice::marked))
            rows.push_back({"EXPORT MARKED", [this, session] { exportEdited(session, -1, true); }});
        rows.push_back({"AFTER EXPORT", [session] {
            auto& after = session->options.after;
            after = static_cast<chop::AfterExport>((static_cast<std::size_t>(after) + 1) % kAfterExport.size());
        }, [session] { return std::string(kAfterExport[static_cast<std::size_t>(session->options.after)]); }});
        rows.push_back({"AUTO SLICE", [this, session] { confirmAutoSlice(session); }});
        const auto first = static_cast<int>(rows.size());
        for (std::size_t i = 0; i < plan.slices.size(); ++i)
        {
            char label[96];
            std::snprintf(label, sizeof(label), "%s%03u   %.3f - %.3f s", plan.slices[i].marked ? "* " : "",
                          static_cast<unsigned>(i + 1), static_cast<double>(plan.boundary(i)) / plan.rate,
                          static_cast<double>(plan.boundary(i + 1)) / plan.rate);
            rows.push_back({label, [this, session, i] {
                session->view->selected = i;
                session->fromWaveform = false;
                slicePage(session);
            }, [session, i] { return session->plan->slices[i].edits(); }, false});
        }
        gui::ListRequest request;
        request.focus = opening ? 0 : first + static_cast<int>(session->view->selected);
        request.detailW = 240;
        request.onPad = [this, session, first](int pad) { // the sixteen of the slice under the selector
            if (const int at = focusedRow(session) - first; at >= 0)
                session->view->selected = static_cast<std::size_t>(at);
            if (! selectSlice(session, pad))
                return -1;
            auditionSlice(session, session->view->selected);
            return first + static_cast<int>(session->view->selected);
        };
        request.leave = [this, session] {
            if (! session->unsaved())
                return true;
            confirm("DISCARD SLICE EDITS?", {"What was changed since the last export is lost."}, "DISCARD", [this, session] {
                closePage(session);
                leaveEditor(session);
            });
            return false;
        };
        request.onBack = [this, session] { leaveEditor(session); };
        showPage(session, "EDIT SLICES", std::move(rows), std::move(request));
    }

    void leaveEditor(const Session& session)
    {
        std::erase(editors_, session);
        if (! session->settings)
            return;
        session->settings->options = session->options; // AFTER EXPORT and SOURCE BPM as they were set here
        settingsPage(session->settings, kEditRow);
    }

    // Whether that track plays what is being cut: the file, or the slices the editor put there.
    bool playsSlices(const Session& session, int scene, int track) const
    {
        const auto* placed = placedNow(session);
        return trackPlays(scene, track, session->plan->source) || (placed && placed->scene == scene && placed->track == track);
    }

    void waveformPage(const Session& session)
    {
        closePage(session);
        chop::WaveformActions actions;
        actions.back = [this, session] { slicesPage(session); };
        actions.closed = [session] {
            session->page = nullptr;
            session->snapNext.reset();
            ++session->waveforms;
        };
        actions.edit = [this, session](std::size_t) {
            session->fromWaveform = true;
            slicePage(session);
        };
        actions.stop = [this] { stopAudition(); };
        actions.snap = [this, session](std::size_t line, int direction) { snapLine(session, {line, direction}); };
        if (ctx_.samples)
        {
            actions.audition = [this, session](std::size_t i) { auditionSlice(session, i); };
            actions.toPad = [this, session](std::size_t i, int pad) { sliceToPad(session, i, pad); };
        }
        if (const int track = session->options.destinationTrack; playsSlices(session, shownScene(), track))
            actions.source = track + 1;
        session->page = ctx_.host->showPopup(chop::waveformPopup(session->plan, std::move(actions), session->view));
    }

    // AUTO SLICE in the editor: the CHOP settings' CUT MODE cuts the plan again between its first start and its end,
    // so a moved slice 1 start (and a moved end) stay where they are; the slices' edits and marks are replaced.
    void confirmAutoSlice(const Session& session)
    {
        static constexpr std::array<std::string_view, 4> kModes {"EQUAL", "BPM GRID", "TRANSIENT", "MANUAL"};
        const auto& plan = *session->plan;
        char range[64];
        std::snprintf(range, sizeof(range), "%.3f - %.3f s", static_cast<double>(plan.boundary(0)) / plan.rate,
                      static_cast<double>(plan.end) / plan.rate);
        confirm("AUTO SLICE",
                {"Cut " + std::string(range) + " again with " +
                     std::string(kModes[static_cast<std::size_t>(session->options.mode)]) + "?",
                 "Slice 1's start and the end stay. Slice edits and marks are replaced."},
                "AUTO SLICE", [this, session] { autoSlice(session); });
    }

    void autoSlice(const Session& session)
    {
        stopAudition();
        auto options = session->options;
        options.edited.reset();
        options.firstFrame = session->plan->boundary(0);
        options.endFrame = session->plan->end;
        options.zeroSnap = ctx_.host->values().get("wave.zeroSnap", 0) >= 0.5f; // as the WAVEFORM page shows it now
        const auto file = session->plan->source;
        job<chop::SlicePlan>("AUTO SLICE", [file, options](chop::Progress& progress) {
            return chop::planSlices(file, options, progress, true);
        }, [this, session](auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            *session->plan = std::move(result.value());
            session->view->selected = 0;
            slicesPage(session);
        });
    }

    // A number typed in a dialog over the page: `digits` after the point, a leading + allowed.
    struct NumberField
    {
        std::string label;
        double value = 0, lo = 0, hi = 0;
        int digits = 0;
    };
    void askNumber(const NumberField& field, std::function<void(double)> apply)
    {
        gui::DialogRequest request;
        request.title = field.label;
        request.text = numberText(field.value);
        request.prompt = "Enter " + numberText(field.lo) + " to " + numberText(field.hi);
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"APPLY", gui::ButtonStyle::Primary}};
        const auto parse = [field](std::string_view text) -> std::optional<double> {
            if (text.starts_with('+') && ! text.starts_with("+-"))
                text.remove_prefix(1);
            double value = 0;
            const auto [ptr, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc{} || ptr != text.data() + text.size() || ! (value >= field.lo && value <= field.hi))
                return {};
            const double scale = std::pow(10.0, field.digits);
            const double rounded = std::round(value * scale) / scale;
            return field.digits > 0 || rounded == value ? std::optional(rounded) : std::nullopt;
        };
        request.validate = [parse, whole = field.digits == 0](std::string_view text) {
            return parse(text) ? "" : whole ? "Enter a whole number in range" : "Enter a number in range";
        };
        request.onResult = [parse, use = std::move(apply)](int button, std::string_view text) {
            if (button == 1)
                if (const auto value = parse(text))
                    use(*value);
        };
        ctx_.host->showDialog(std::move(request));
    }
    static std::string numberText(double value, bool sign = false)
    {
        char text[32];
        std::snprintf(text, sizeof text, sign && value != 0 ? "%+.10g" : "%.10g", value);
        return text;
    }

    // One slice, or what PROCESS TARGET names. A change is heard at once unless the pattern plays.
    void slicePage(const Session& session, std::string_view focus = {})
    {
        using chop::Slice;
        using Target = ChopSession::Target;
        const auto i = session->view->selected;
        const auto& plan = *session->plan;
        const bool paul = session->shown().paulStretch;
        std::vector<PageRow> rows;
        const auto row = [&rows](std::string label, std::function<void()> action, std::function<std::string()> value = {}) {
            rows.push_back({std::move(label), std::move(action), std::move(value)});
        };
        // PAUL STRETCH swaps rows, so the page is made again when the slice it shows has it and did not, or the reverse.
        // `cut`: it moved the open slice's own cuts, whatever PROCESS TARGET is.
        const auto changed = [this, session, paul](const std::string& label, bool cut = false) {
            if (session->shown().paulStretch != paul)
                slicePage(session, label);
            if (const auto* state = ctx_.state(); state == nullptr || ! state->playing)
                auditionSlice(session, cut ? session->view->selected : session->shownAt());
        };
        const auto line = [&](const char* label, std::size_t n) {
            row(label, [this, session, changed, label, n] {
                const auto& now = *session->plan;
                const auto lo = n > 0 ? now.boundary(n - 1) + 1 : 0;
                const auto hi = n < now.slices.size() ? now.boundary(n + 1) - 1 : now.frames;
                askNumber({label, static_cast<double>(now.boundary(n)), static_cast<double>(lo), static_cast<double>(hi)},
                          [session, changed, label, n](double frame) {
                    if (session->plan->move(n, std::llround(frame)))
                        changed(label, true);
                });
            }, [session, n] { return std::to_string(session->plan->boundary(n)); });
        };
        const auto number = [&](const char* label, double lo, double hi, int digits, double (*get)(const Slice&),
                                void (*set)(Slice&, double), const char* unit = "") {
            row(label, [=, this] {
                askNumber({label, get(session->shown()), lo, hi, digits}, [=](double value) {
                    session->process([=](Slice& s) { set(s, value); });
                    changed(label);
                });
            }, [=] { return numberText(get(session->shown()), lo < 0) + unit; });
        };
        const auto toggle = [&](const char* label, bool Slice::*field, const char* off = "OFF", const char* on = "ON") {
            row(label, [=] {
                session->process([field, value = ! (session->shown().*field)](Slice& s) { s.*field = value; });
                changed(label);
            }, [=] { return std::string(session->shown().*field ? on : off); });
        };

        if (ctx_.samples)
            row("LISTEN", [this, session] { auditionSlice(session, session->shownAt()); });
        row("PROCESS TARGET", [this, session, paul] {
            session->shown(); // MARKED with nothing marked is THIS SLICE again
            auto& target = session->target;
            const bool marked = std::ranges::any_of(session->plan->slices, &Slice::marked);
            target = target == Target::Selected && marked ? Target::Marked
                     : target == Target::All              ? Target::Selected
                                                          : Target::All;
            if (session->shown().paulStretch != paul)
                slicePage(session, "PROCESS TARGET");
        }, [session] {
            session->shown();
            return std::string(session->target == Target::Marked ? "MARKED" : session->target == Target::All ? "ALL" : "THIS SLICE");
        });
        if (! paul)
        {
            // PAUL STRETCH replaces these three: set for several slices at once, they turn it off.
            row("REVERSE", [session, changed] {
                session->process([on = ! session->shown().reverse](Slice& s) { s.paulStretch = false; s.reverse = on; });
                changed("REVERSE");
            }, [session] { return std::string(session->shown().reverse ? "ON" : "OFF"); });
            number("PITCH (semitones)", -24, 24, 2, [](const Slice& s) { return s.semitones; },
                   [](Slice& s, double v) { s.paulStretch = false; s.semitones = v; });
            row("TIME STRETCH TO PROJECT BPM", [this, session, changed] {
                const bool on = ! session->shown().toProject;
                const double ratio = on ? projectRatio(session->options.bpm) : 1.0;
                if (on && ratio == 1.0) // nothing to hear
                    return ctx_.host->showToast("SOURCE BPM is the project tempo: set it first");
                session->process([on, ratio](Slice& s) {
                    s.paulStretch = false;
                    s.toProject = on;
                    s.durationRatio = ratio;
                });
                changed("TIME STRETCH TO PROJECT BPM");
            }, [session] { return std::string(session->shown().toProject ? "ON" : "OFF"); });
            row("SOURCE BPM", [this, session, changed] {
                askNumber({"SOURCE BPM", session->options.bpm, chop::kMinBpm, chop::kMaxBpm, 2}, [this, session, changed](double bpm) {
                    takeTempo(session->options, bpm);
                    followTempo(session); // every slice that follows the project keeps to it
                    changed("SOURCE BPM");
                });
            }, [session] { return numberText(std::round(session->options.bpm * 100.0) / 100.0); });
        }
        else
        {
            number("STRETCH", 1, dsp::stretch::PaulSettings::maxRatio, 3, [](const Slice& s) { return s.paul.ratio; },
                   [](Slice& s, double v) { s.paulStretch = true; s.paul.ratio = v; }, " x");
            const auto windowText = [rate = plan.rate](int n) {
                return std::to_string(n) + "  (" + std::to_string(std::lround(1000.0 * n / rate)) + " ms)";
            };
            row("WINDOW", [this, session, changed, windowText] {
                std::vector<Entry> windows;
                for (int n : {4096, 8192, 16384})
                    windows.push_back({windowText(n), [session, changed, n] {
                        session->process([n](Slice& s) { s.paulStretch = true; s.paul.window = n; });
                        changed("WINDOW");
                    }});
                list("WINDOW", std::move(windows));
            }, [session, windowText] { return windowText(session->shown().paul.window); });
        }
        toggle("PAUL STRETCH", &Slice::paulStretch); // beside the rows it swaps
        number("GAIN (dB)", -60, 24, 1, [](const Slice& s) { return s.gainDb; }, [](Slice& s, double v) { s.gainDb = v; });
        number("FADE IN (ms)", 0, 10000, 0, [](const Slice& s) { return static_cast<double>(s.fadeInMs); },
               [](Slice& s, double v) { s.fadeInMs = static_cast<int>(v); });
        number("FADE OUT (ms)", 0, 10000, 0, [](const Slice& s) { return static_cast<double>(s.fadeOutMs); },
               [](Slice& s, double v) { s.fadeOutMs = static_cast<int>(v); });
        toggle("CHANNELS", &Slice::mono, "ORIGINAL", "MONO");
        toggle("TRIM SILENCE", &Slice::trimSilence);
        line("START FRAME", i);
        line("END FRAME", i + 1);
        if (plan.slices.size() < chop::kMaxSlices && plan.boundary(i + 1) - plan.boundary(i) > 1)
            row("SPLIT AT FRAME", [this, session, changed, i] {
                const auto& now = *session->plan;
                const auto start = now.boundary(i), end = now.boundary(i + 1);
                askNumber({"SPLIT AT FRAME", static_cast<double>(start + (end - start) / 2), static_cast<double>(start + 1),
                           static_cast<double>(end - 1)},
                          [session, changed, i](double frame) {
                    if (session->plan->split(i, std::llround(frame)))
                        changed("SPLIT AT FRAME", true);
                });
            });
        if (i > 0)
            rows.push_back({"MERGE WITH PREVIOUS", [this, session, i] {
                session->plan->mergePrevious(i);
                session->view->selected = i - 1;
                backFromSlice(session);
            }, {}, false});
        row("MARK SLICE", [session, i] {
            auto& marked = session->plan->slices[i].marked;
            marked = ! marked;
        }, [session, i] { return std::string(session->plan->slices[i].marked ? "ON" : "OFF"); });
        row("EXPORT THIS SLICE", [this, session] { exportEdited(session, static_cast<int>(session->view->selected)); });

        gui::ListRequest request;
        std::vector<std::string> labels;
        for (const auto& r : rows)
            labels.push_back(r.label);
        if (const auto at = std::ranges::find(labels, focus); at != labels.end())
            request.focus = static_cast<int>(at - labels.begin());
        request.onPad = [this, session, i, labels](int pad) { // another slice: the page turns to it, on the same row
            if (! selectSlice(session, pad))
                return -1;
            if (session->view->selected != i) // before it plays: a page that closes ends the preview
                slicePage(session, labels[static_cast<std::size_t>(focusedRow(session))]);
            auditionSlice(session, session->view->selected);
            return -1;
        };
        request.leave = [] { return true; };
        request.onBack = [this, session] { backFromSlice(session); };
        showPage(session, "EDIT SLICE " + std::to_string(i + 1), std::move(rows), std::move(request));
    }

    void backFromSlice(const Session& session)
    {
        session->fromWaveform ? waveformPage(session) : slicesPage(session);
    }

    void manualCuts(const Settings& settings)
    {
        gui::DialogRequest request;
        request.title = "MANUAL CUTS";
        request.prompt = "Enter cut times in seconds, separated by commas";
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"SET CUTS", gui::ButtonStyle::Primary}};
        request.validate = [](std::string_view text) {
            auto cuts = chop::parseCuts(text);
            return cuts ? std::string {} : cuts.error().message;
        };
        request.onResult = [settings](int result, std::string_view text) {
            auto cuts = chop::parseCuts(text);
            if (result != 1 || ! cuts)
                return;
            settings->options.cutsSeconds = std::move(cuts.value());
            settings->options.mode = chop::Mode::Manual; // typed to be used
            if (settings->page)
                settings->page->setOption(kModeRow, static_cast<int>(chop::Mode::Manual));
        };
        ctx_.host->showDialog(std::move(request));
    }

    struct ChopLoad
    {
        struct Original { model::TrackType type; model::Playback playback; model::SliceSettings slices; };
        int scene = 0, first = 0;
        std::uint64_t generation = 0;
        std::vector<Original> original;
        chop::Output output;
        std::size_t cursor = 0;
        std::vector<domain::TrackSampleLoad> loads;
        std::vector<lib::SampleHandle> buffers; // pin prepared audio until the model edit reaches the engine
        lib::SamplePool::RequestId request = 0;
        gui::Progress* popup = nullptr; // null when the host shows no progress popup
        bool cancelled = false;
        std::string_view label = "LOAD CHOP CHAIN"; // the undo step's name (a literal)
        std::string finished {};                    // the closing toast, when it is not the default one
        Session session {};                         // the slice editor it was asked from, null on CHOP's settings page
        std::vector<int> follow {};                 // the slice each slice of the track goes to; empty = other material
        std::int64_t frames = 0;                    // … and how long the track's sample is now
        std::vector<model::SliceSound> sounds {};   // the new slices' own, up to the last that has one
        std::vector<std::int64_t> at {};            // where the track has the cuts that stay, −1 for the others
        bool sameCuts = false;                      // all of them stay, and there are no others
    };
    using Load = std::shared_ptr<ChopLoad>;

    // `session`: the slice editor it is asked from. It stays open; without one FILES opens on the new folder.
    void exportChop(const fs::path& file, chop::Options options, const Session& session = {})
    {
        if (busy_)
            return ctx_.host->showToast(kBusy);
        auto request = gui::popups::sampleName("EXPORT CHOPS", file.stem().string());
        request.prompt = "Folder name (adds “ chops”)";
        if (const auto& plan = options.edited)
        {
            double sum = 0;
            bool longSlice = false;
            for (std::size_t i = 0; i < plan->slices.size(); ++i)
            {
                const auto& slice = plan->slices[i];
                if ((options.onlySlice >= 0 && options.onlySlice != static_cast<int>(i)) ||
                    (options.markedOnly && ! slice.marked))
                    continue;
                const auto frames = plan->boundary(i + 1) - plan->boundary(i);
                const double seconds = static_cast<double>(frames) / plan->rate *
                                       (slice.paulStretch ? slice.paul.ratio : slice.durationRatio);
                longSlice |= seconds > 64.0;
                sum += seconds;
            }
            if (longSlice || (options.after == chop::AfterExport::LoadTrack && sum > 64.0))
                request.hint = "Over 64 s before trimming. Long files export without loading.";
        }
        request.buttons[1].label = "NEXT";
        request.onResult = [this, file, options, session](int button, std::string_view stem) mutable {
            if (button != 1 || ! gui::popups::sampleNameError(stem).empty())
                return;
            options.folderStem = stem;
            confirmChop(file, std::move(options), session);
        };
        ctx_.host->showDialog(std::move(request));
    }

    void confirmChop(const fs::path& file, chop::Options options, const Session& session)
    {
        if (options.after == chop::AfterExport::Files)
            return renderChop(file, std::move(options), {}, session);
        const auto* state = ctx_.state();
        if (! state || ! ctx_.samples)
            return ctx_.host->showToast("Sample loading is unavailable");
        const bool kit = options.after == chop::AfterExport::MakeKit;
        auto batch = kit ? loadOnto(shownScene(), 0, base::kTracks)
                         : loadOnto(sceneFor(session, options.destinationTrack), options.destinationTrack, 1);
        batch->session = session;
        if (kit)
            batch->label = "MAKE KIT";
        if (! kit && batch->original.front().type != model::TrackType::Sample)
            return ctx_.host->showToast("Choose a SAMPLE track for the chain");
        const auto title = kit ? "MAKE KIT" : "LOAD TO TRACK";
        const auto on = " on track " + std::to_string(batch->first + 1);
        const bool one = options.onlySlice >= 0;
        std::vector<std::string> lines {
            "Scene " + std::to_string(batch->scene + 1),
            one   ? "Replace the sample" + on + " with slice " + std::to_string(options.onlySlice + 1) + "?"
            : kit ? "First 16 exported slices to tracks 1-16. Non-sample tracks are skipped."
                  : "Join the exported slices and replace the sample" + on + "?"};
        if (session && playsSlices(session, batch->scene, batch->first))
        {
            if (one || (options.markedOnly && ! kit))
                lines.push_back(std::string("Its other slices are removed.") + (kit ? "" : " EXPORT ALL keeps them."));
            const auto& now = batch->original.front();
            if (const auto* placed = placedNow(session);
                ! kit && placed != nullptr && placed->inPlan && ! playedOtherwise(now.playback, now.slices.sounds).empty())
                lines.push_back("The export sounds as you hear it in CHOP. On the track these slices play another way now: its TIME STRETCH is " +
                                stretchName(now.playback.stretch) + ".");
        }
        confirm(title, std::move(lines), title, [this, batch, file, options] {
            if (ctx_.bus->generation() != batch->generation)
                return ctx_.host->showToast("Project changed. Reopen CHOP.");
            renderChop(file, options, batch, batch->session);
        });
    }

    // The editor's slices go back to the scene they came from while that track has them, though the song may be in another
    // one by now. Else the scene that shows.
    int sceneFor(const Session& session, int track) const
    {
        const auto* placed = session ? placedNow(session) : nullptr;
        return placed != nullptr && placed->track == track ? placed->scene : shownScene();
    }

    // What tracks first … first + count − 1 of a scene play now, to be replaced together or not at all.
    Load loadOnto(int scene, int first, int count) const
    {
        auto batch = std::make_shared<ChopLoad>();
        batch->generation = ctx_.bus->generation();
        batch->scene = scene;
        batch->first = first;
        const auto& tracks = ctx_.bus->project().scenes[static_cast<std::size_t>(scene)].tracks;
        for (int i = first; i < first + count; ++i)
        {
            const auto& t = tracks[static_cast<std::size_t>(i)];
            batch->original.push_back({t.type, t.playback, t.slices});
        }
        return batch;
    }

    // TO PAD: the slice, with its edits, as a file of its own on that track; the editor stays open.
    void sliceToPad(const Session& session, std::size_t slice, int pad)
    {
        if (! ctx_.samples || ctx_.state() == nullptr)
            return;
        stopAudition();
        auto batch = loadOnto(shownScene(), pad, 1);
        if (batch->original.front().type != model::TrackType::Sample)
            return ctx_.host->showToast("Choose a SAMPLE track's pad");
        batch->label = "SLICE TO PAD";
        batch->finished = "Slice " + std::to_string(slice + 1) + " is on pad " + std::to_string(pad + 1);
        batch->session = session;
        followTempo(session);
        auto options = session->options;
        options.edited = std::make_shared<const chop::SlicePlan>(*session->plan);
        options.after = chop::AfterExport::MakeKit; // one file for one track, no chain
        options.onlySlice = static_cast<int>(slice);
        options.markedOnly = false;
        renderChop(session->plan->source, std::move(options), batch, session);
    }

    // A track's slices as cuts of the file CHOP reads (`rate`, `frames`), once its own sample is that file.
    // A cut that has not moved since `known` keeps the frame it has there: the track's own frames are coarser.
    std::optional<Placed> placedOn(int scene, int track, double rate, std::int64_t frames, const Placed* known = nullptr) const
    {
        const auto* buffer = ctx_.samples->tracks().current(base::SceneIndex {scene}, base::TrackIndex {track});
        if (buffer == nullptr)
            return {};
        const auto& t = trackAt(scene, track);
        Placed placed {ctx_.bus->generation(), ctx_.document->bundle(), scene, track, t.playback.sample, t.slices, {}};
        const auto points = domain::slice::slicePoints(t.slices, buffer->frames);
        const auto before = known != nullptr ? domain::slice::slicePoints(known->slices, buffer->frames) : domain::slice::SlicePoints {};
        int j = 0;
        for (int i = 0; i < points.count; ++i)
        {
            while (j < before.count && before.start(j) < points.start(i))
                ++j;
            const bool stays = j < before.count && before.start(j) == points.start(i) && std::cmp_less(j, known->cuts.size());
            const auto start = stays ? known->cuts[static_cast<std::size_t>(j)].start
                                     : std::llround(static_cast<double>(points.start(i)) * rate / buffer->sampleRate);
            if (i > 0)
                placed.cuts.back().end = start;
            placed.cuts.push_back({start, frames, 0, domain::slice::sliceSound(t.slices, i)});
        }
        return placed;
    }

    static std::string stretchName(model::StretchMode mode)
    {
        return std::string(params::spec(params::ParamId::PlaybackStretch).enumLabels[static_cast<std::size_t>(mode)]);
    }

    // How a track's TIME STRETCH plays its slices' own sounds where the editor plays them otherwise. Empty: the same.
    static std::string playedOtherwise(const model::Playback& track, std::span<const model::SliceSound> sounds)
    {
        const auto any = [&](auto test) { return std::ranges::any_of(sounds, test); };
        const bool pitched = any([](const auto& s) { return s.pitchCents != 0; });
        const char* what = nullptr;
        if (track.stretch == model::StretchMode::Off || track.stretch == model::StretchMode::Grain)
            what = pitched ? "PITCH changes a slice's speed too" : nullptr;
        else if (track.stretch == model::StretchMode::Resample)
            what = pitched ? "PITCH has no effect" : nullptr;
        else if (track.stretch == model::StretchMode::Wave)
            what = any([](const auto& s) { return s.reverse; }) ? "REVERSE has no effect" : nullptr;
        else if (any([&](const auto& s) {
                     return s.pitchCents != 0 && std::abs(track.pitchCents + s.pitchCents) > engine::voice::stretch::kMasterTempoMaxCents;
                 }))
            what = "PITCH, the track's included, goes no further than 12 semitones";
        return what == nullptr ? "" : std::string(what) + " while the track's TIME STRETCH is " + stretchName(track.stretch) + ".";
    }

    // The joined slices of an export, cut anew on SLICE since: `placed` gets the cuts the track has now. A new one is a part
    // of the slice it was cut from.
    static void recut(Placed& placed, const model::SliceSettings& now, const dsp::SampleBuffer& chain)
    {
        const auto cutsOf = [&](const model::SliceSettings& slices) {
            std::vector<chop::Cut> out;
            const auto points = domain::slice::slicePoints(slices, chain.frames);
            for (int i = 0; i < points.count; ++i)
                out.push_back({points.start(i), chain.frames});
            return out;
        };
        const auto old = cutsOf(placed.slices), is = cutsOf(now);
        const auto to = chop::pairCuts(old, is, nearFrames(chain.sampleRate));
        std::vector<chop::Cut> cuts;
        for (std::size_t j = 0; j < is.size(); ++j)
        {
            const auto pair = std::ranges::find(to, static_cast<int>(j));
            const auto from = pair != to.end() ? pair - to.begin()
                : std::max<std::ptrdiff_t>(std::ranges::upper_bound(old, is[j].start, {}, &chop::Cut::start) - old.begin() - 1, 0);
            if (std::cmp_less(from, placed.cuts.size()))
                cuts.push_back(placed.cuts[static_cast<std::size_t>(from)]);
        }
        placed.cuts = std::move(cuts);
    }

    // The track already plays what is chopped: its steps, colors, AREA and tempo go on with the new slices. Each slice's
    // own sound is the editor's (an export has it in the audio), else what the track's slice had that the editor never saw.
    void followTrack(const Load& batch, const fs::path& source)
    {
        using domain::slice::sliceSound;
        auto& cuts = batch->output.cuts;
        const auto& now = batch->original.front();
        const bool exported = ! batch->output.folder.empty(), plays = trackPlays(batch->scene, batch->first, source);
        const auto* buffer = ctx_.samples->tracks().current(base::SceneIndex {batch->scene}, base::TrackIndex {batch->first});
        const auto* known = batch->session ? placedNow(batch->session) : nullptr;
        auto was = known != nullptr ? std::optional(*known) : std::nullopt;
        if (! was || was->scene != batch->scene || was->track != batch->first)
            was = plays ? placedOn(batch->scene, batch->first, batch->output.rate, 0) : std::nullopt;
        else if (! was->inPlan && buffer != nullptr)
            recut(*was, now.slices, *buffer);
        auto& sounds = batch->sounds;
        sounds.resize(cuts.size());
        if (! exported) // CHOP IN PLACE
            std::ranges::transform(cuts, sounds.begin(), &chop::Cut::sound);
        if (was && buffer != nullptr)
        {
            batch->follow = chop::followCuts(was->cuts, cuts, nearFrames(batch->output.rate));
            batch->frames = buffer->frames;
            const auto points = domain::slice::slicePoints(now.slices, buffer->frames);
            batch->at.assign(cuts.size(), -1);
            batch->sameCuts = plays && ! exported && was->cuts.size() == cuts.size();
            std::vector<bool> given(cuts.size(), false);
            for (std::size_t i = 0; i < batch->follow.size(); ++i)
            {
                const int next = batch->follow[i];
                const auto to = static_cast<std::size_t>(std::max(next, 0));
                if (next < 0 || given[to])
                    continue;
                given[to] = true;
                const int n = static_cast<int>(i);
                if (plays && ! exported && cuts[to].start == was->cuts[i].start)
                    batch->at[to] = points.start(n);
                if (const auto &made = cuts[to].sound, its = sliceSound(now.slices, n); ! was->inPlan)
                {
                    if (made == model::SliceSound {})
                        sounds[to] = its;
                    else if (! plays || its != was->cuts[i].sound) // set on SLICE, on top of what the export has
                        sounds[to] = exported ? its : domain::slice::onTop(made, its);
                }
                if (i < now.slices.sounds.size())
                    sounds[to].unknown = now.slices.sounds[i].unknown;
            }
            batch->sameCuts = batch->sameCuts && std::ranges::none_of(batch->at, [](auto at) { return at < 0; });
        }
        while (! sounds.empty() && sounds.back() == model::SliceSound {})
            sounds.pop_back();
    }

    // What the editor put on a track, for the next time.
    void rememberPlaced(const Load& batch)
    {
        const auto& session = batch->session;
        if (! session || batch->output.cuts.empty())
            return;
        const auto& t = trackAt(batch->scene, batch->first);
        Placed placed {batch->generation, ctx_.document->bundle(), batch->scene, batch->first, t.playback.sample, t.slices,
                       batch->output.cuts, batch->output.folder.empty()};
        auto& plan = *session->plan;
        if (placed.inPlan && plan.end < plan.frames) // the track plays what follows the end: the list has it from here on
        {
            plan.slices.emplace_back().start = std::exchange(plan.end, plan.frames);
            if (session->page)
                slicesPage(session);
        }
        for (std::size_t i = 0; i < placed.cuts.size(); ++i)
        {
            auto& cut = placed.cuts[i];
            cut.sound = domain::slice::sliceSound(t.slices, static_cast<int>(i));
            const auto slice = std::ranges::find(plan.slices, cut.start, &chop::Slice::start);
            if (slice == plan.slices.end())
                continue;
            if (slice->id == 0)
                slice->id = ++session->ids;
            cut.id = slice->id;
            if (placed.inPlan)
                slice->take(cut.sound);
        }
        auto& all = session->placed;
        std::erase_if(all, [&](const Placed& p) {
            return p.scene == placed.scene && p.track == placed.track && p.sample == placed.sample;
        });
        if (all.size() >= kPlaced)
            all.erase(all.begin());
        all.push_back(std::move(placed));
    }

    void chopInPlace(const fs::path& file, const chop::Options& options)
    {
        job<chop::SlicePlan>("CHOP IN PLACE", [file, options](chop::Progress& progress) {
            return chop::planSlices(file, options, progress);
        }, [this, options](auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            loadInPlace(std::make_shared<chop::SlicePlan>(std::move(result.value())), options);
        });
    }

    // CHOP IN PLACE: the file itself on a track with the plan's cuts as its slices. Nothing is rendered or copied.
    void loadInPlace(const std::shared_ptr<const chop::SlicePlan>& plan, const chop::Options& options,
                     const Session& session = {})
    {
        const int track = options.destinationTrack;
        if (! ctx_.samples || ctx_.state() == nullptr)
            return ctx_.host->showToast("Sample loading is unavailable");
        if (session && lookAgain(session))
            return;
        if (plan->processed() || options.normalize)
            return ctx_.host->showToast((plan->processed() ? "Edits need an export: " : "Normalized: ") +
                                        std::string(options.after != chop::AfterExport::LoadTrack ? "set AFTER EXPORT to LOAD TO TRACK"
                                                    : session                                    ? "use EXPORT ALL"
                                                                                                 : "use EXPORT TO SAMPLES"));
        auto batch = loadOnto(sceneFor(session, track), track, 1);
        batch->session = session;
        const auto& original = batch->original.front();
        if (original.type != model::TrackType::Sample)
            return ctx_.host->showToast("Choose a SAMPLE track");
        auto& out = batch->output;
        out.files = 1;
        out.rate = plan->rate;
        out.trackFiles.push_back({0, plan->source});
        out.cuts = plan->cuts();
        if (plan->end < plan->frames) // what follows the last slice's end is a slice of its own
            out.cuts.push_back({plan->end, plan->frames});
        for (const auto& cut : out.cuts)
            out.chainStarts.push_back(cut.start);
        if (out.chainStarts.size() > model::slice::kTableSlices)
            return ctx_.host->showToast("A track plays up to 64 slices. Make fewer, or export them");
        followTrack(batch, plan->source);
        if (batch->sameCuts && batch->sounds == original.slices.sounds)
        {
            rememberPlaced(batch);
            if (session)
                session->keepAll();
            return ctx_.host->showToast("Track " + std::to_string(track + 1) + " has these slices already");
        }
        batch->label = "CHOP IN PLACE";
        const auto on = "track " + std::to_string(track + 1), count = std::to_string(out.chainStarts.size()) + " slices?";
        std::vector<std::string> lines {"Scene " + std::to_string(batch->scene + 1),
                                        trackPlays(batch->scene, track, plan->source)
                                            ? "Cut the sample on " + on + " into " + count + " Its steps and pad colors stay with their slices."
                                            : "Play this file on " + on + " in " + count + " It replaces the track's sample."};
        if (auto note = playedOtherwise(original.playback, batch->sounds); ! note.empty())
            lines.push_back(std::move(note));
        confirm("CHOP IN PLACE", std::move(lines), "CHOP IN PLACE", [this, batch] {
            if (ctx_.bus->generation() != batch->generation)
                return ctx_.host->showToast("Project changed. Reopen CHOP.");
            startLoad(batch);
        });
    }

    void startLoad(const Load& batch)
    {
        busy_ = true;
        gui::ProgressRequest loading {"LOAD CHOPS", {}, true, [weak = weak_from_this(), batch] {
            if (auto self = weak.lock())
            {
                batch->cancelled = true;
                batch->popup = nullptr;
                self->busy_ = false;
                if (batch->request)
                    self->ctx_.samples->pool().cancel(batch->request);
            }
        }};
        batch->popup = ctx_.host->showProgress(std::move(loading));
        loadNextChop(batch);
    }

    void renderChop(const fs::path& file, chop::Options options, const Load& batch, const Session& session)
    {
        if (const auto why = ctx_.samples ? ctx_.samples->cannotSave() : std::string(); ! why.empty())
            return ctx_.host->showToast(why);
        const auto directory = ctx_.samples ? ctx_.samples->samplesDirectory() : ctx_.document->dataDir() / "Samples";
        const SaveFolder place(ctx_.document->place(), directory);
        job<chop::Output>("EXPORT CHOPS", [directory, place, file, options](chop::Progress& progress) {
            using R = base::Result<chop::Output>;
            if (const auto there = place.check(); ! there)
                return R(there.error());
            auto output = chop::exportSlices(file, directory, options, progress);
            if (output)
                if (const auto still = place.check(); ! still) // it went out meanwhile
                    return R(still.error());
            return output;
        }, [this, file, options, batch, session](auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            auto status = std::to_string(result->files) + (result->files == 1 ? " slice exported" : " slices exported");
            if (session)
            {
                for (std::size_t i = 0; i < session->plan->slices.size(); ++i)
                    if ((options.onlySlice < 0 || options.onlySlice == static_cast<int>(i)) &&
                        (! options.markedOnly || session->plan->slices[i].marked))
                        session->keep(i);
                status += " to " + result->folder.filename().string();
            }
            else // the drive it is on: FILES changes nothing below another folder
            {
                const auto root = writableRoot(result->folder);
                folder(result->folder, root.empty() ? result->folder : root, root.empty());
            }
            if (! batch || result->trackFiles.empty())
            {
                const auto detail = ! result->notice.empty() ? result->notice :
                    result->over64Seconds ? std::to_string(result->over64Seconds) + " over 64 seconds." : "";
                return ctx_.host->showToast(status + (detail.empty() ? "" : ". " + detail));
            }
            batch->output = std::move(result.value());
            if (! batch->output.cuts.empty())
                followTrack(batch, file);
            startLoad(batch);
        }, true);
    }

    // Nothing was put on a track. An export's files are there all the same; CHOP IN PLACE made none.
    void failChopLoad(const Load& batch, const std::string& reason)
    {
        finishChopLoad(batch, batch->output.folder.empty() ? reason : "Slices exported. " + reason);
    }

    void finishChopLoad(const Load& batch, const std::string& message)
    {
        if (batch->popup)
            batch->popup->done();
        batch->popup = nullptr;
        busy_ = false;
        ctx_.host->showToast(message);
    }

    void loadNextChop(const Load& batch)
    {
        if (ctx_.bus->generation() != batch->generation)
            return failChopLoad(batch, "Project changed before loading.");
        const auto& files = batch->output.trackFiles;
        while (batch->cursor < files.size() &&
               batch->original[static_cast<std::size_t>(files[batch->cursor].offset)].type != model::TrackType::Sample)
            ++batch->cursor;
        if (batch->cursor == files.size())
        {
            for (const auto& item : batch->loads)
            {
                const auto& t = ctx_.bus->project().scenes[static_cast<std::size_t>(batch->scene)].tracks[static_cast<std::size_t>(item.track)];
                const auto& old = batch->original[static_cast<std::size_t>(item.track - batch->first)];
                if (t.type != old.type || t.playback != old.playback || t.slices != old.slices)
                    return failChopLoad(batch, "Destination changed before loading.");
            }
            if (batch->loads.empty())
                return failChopLoad(batch, "No eligible sample tracks.");
            const bool kit = batch->output.chainStarts.empty();
            if (! domain::assignTrackSamples(*ctx_.bus, batch->scene, batch->loads, batch->label))
                return failChopLoad(batch, "No track changes applied.");
            ctx_.bus->flush();
            rememberPlaced(batch);
            if (batch->session && batch->output.folder.empty()) // CHOP IN PLACE: nothing was exported, all of it is there
                batch->session->keepAll();
            const auto skipped = std::min(batch->output.files, base::kTracks) - static_cast<int>(batch->loads.size());
            const auto message = ! batch->finished.empty() ? batch->finished : kit ? std::to_string(batch->loads.size()) + " kit tracks loaded" +
                (skipped ? ", " + std::to_string(skipped) + " skipped" : "") :
                std::to_string(batch->output.chainStarts.size()) + " slices loaded on track " + std::to_string(batch->first + 1);
            return finishChopLoad(batch, message);
        }
        const auto& file = files[batch->cursor];
        if (batch->popup)
            batch->popup->set(static_cast<float>(batch->cursor) / static_cast<float>(files.size()), file.path.filename().string());
        batch->request = ctx_.samples->pool().request({file.path, base::kEngineRate, true},
            [weak = weak_from_this(), batch](base::Result<lib::SampleHandle> audio, const lib::LoadInfo& info) {
                const auto self = weak.lock();
                if (! self || batch->cancelled)
                    return;
                batch->request = 0;
                if (! audio || ! audio.value())
                    return self->finishChopLoad(batch, audio ? "Empty sample" : audio.error().message);
                domain::SampleLoad load;
                load.ref = self->ctx_.samples->tracks().refFor(info.file, info, &self->ctx_.bus->project());
                load.frames = audio.value()->frames;
                load.resetSlices = true;
                if (! batch->follow.empty())
                {
                    // The same length: start, loop and tempo are where they were. Else only a tempo set by hand goes along.
                    load.keepRegion = load.frames == batch->frames;
                    if (batch->original.front().playback.sourceBpm > 0 && batch->output.bpm > 0)
                        load.sourceBpm = batch->output.bpm;
                }
                std::optional<model::SliceSettings> grid;
                const auto& starts = batch->output.chainStarts;
                if (! starts.empty())
                {
                    // Each start rounds up to the engine rate. A slice of one source frame (a silent slice after
                    // TRIM SILENCE) can round onto its neighbour's frame or past the end: such boundaries move by one
                    // engine frame so every slice keeps at least one. Only a chain with fewer frames than slices fails.
                    const auto count = static_cast<std::int64_t>(starts.size());
                    if (count > load.frames)
                        return self->failChopLoad(batch, "A slice is shorter than one engine frame.");
                    std::vector<std::int64_t> at(starts.size());
                    for (std::size_t i = 0; i < starts.size(); ++i)
                    {
                        const bool stays = load.frames == batch->frames && i < batch->at.size() && batch->at[i] >= 0;
                        at[i] = stays ? batch->at[i] :
                            static_cast<std::int64_t>(std::ceil(static_cast<double>(starts[i]) * base::kEngineRate / batch->output.rate));
                        if (i > 0)
                            at[i] = std::max(at[i], at[i - 1] + 1);
                    }
                    for (std::size_t i = starts.size(); i-- > 0;)
                        at[i] = std::min(at[i], i + 1 < starts.size() ? at[i + 1] - 1 : load.frames - 1);
                    if (batch->sameCuts && load.frames == batch->frames)
                        grid = batch->original.front().slices; // an even grid stays one
                    else
                    {
                        grid.emplace();
                        grid->gridCount = static_cast<int>(count);
                        for (std::size_t i = 0; i < starts.size(); ++i)
                            grid->grids.insert(grid->grids.end(), {static_cast<std::int64_t>(i), at[i]});
                    }
                    grid->sounds = batch->sounds;
                }
                const int offset = batch->output.trackFiles[batch->cursor++].offset;
                batch->loads.push_back({batch->first + offset, std::move(load), std::move(grid), batch->follow});
                batch->buffers.push_back(std::move(audio.value()));
                self->loadNextChop(batch);
            });
    }

    void normalizeCopy(const fs::path& file, const fs::path& path, const fs::path& root)
    {
        if (! canChange(root, file))
            return ctx_.host->showToast("This location is protected or unavailable");
        if (busy_)
            return;
        auto request = gui::popups::sampleName("NORMALIZE COPY", file.stem().string() + " NORM");
        request.onResult = [this, file, path, root](int button, std::string_view stem) {
            if (button == 1 && gui::popups::sampleNameError(stem).empty() && canChange(root, file))
                writeNormalizedCopy(file, path, root, std::string(stem));
        };
        ctx_.host->showDialog(std::move(request));
    }

    void writeNormalizedCopy(const fs::path& file, const fs::path& path, const fs::path& root, const std::string& stem)
    {
        job<fs::path>("NORMALIZE COPY", [file, stem](chop::Progress& progress) {
            return chop::normalizeCopy(file, progress, stem);
        }, [this, path, root](const auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            ctx_.host->showToast("Saved " + result.value().filename().string());
            folder(path, root, false);
        }, true);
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
        busy_ = true;
        auto lines = std::make_shared<std::vector<std::string>>();
        workers().run(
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
            auto imported = domain::importMidiFile(*ctx_.bus, bytes.value(), s, p, t, maxPatternSteps(ctx_.settings));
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
            const auto target = FileOps::uniqueChild(path, lib::safeFileName(name));
            if (! canChange(root, target))
                return ctx_.host->showToast("This folder name or location is protected");
            const FileOps files(ctx_.document->systemDir() / "trash");
            auto made = files.newFolder(path, name);
            if (! made)
                ctx_.host->showToast(made.error().message);
            folder(path, root, false);
        };
        ctx_.host->showDialog(std::move(request));
    }

    static constexpr const char* kSticksUnseen = "Projects on a USB stick that is out are not checked";
    // Projects on a stick can use samples of the internal storage: nobody knows which while it is out.
    bool sticksUnseen(const fs::path& path) const
    {
        if (! ctx_.document->place().offered() || ctx_.platform == nullptr)
            return false;
        const auto volumes = ctx_.platform->storage().volumes();
        return std::none_of(volumes.begin(), volumes.end(), [&](const hal::Volume& volume) {
            const auto below = path.lexically_relative(volume.mountPoint);
            return volume.removable && ! below.empty() && *below.begin() != "..";
        });
    }

    libfiles::Catalog catalog() const
    {
        libfiles::Catalog c;
        c.stick = ctx_.document->place().stickRoot();
        c.projects = ctx_.document->projectsDir();
        c.roots.library = ctx_.document->dataDir();
        for (const auto& own : ctx_.document->projectFolders())
        {
            std::error_code ec; // an unreadable folder must still stop a move, a missing one has no projects
            if (fs::status(own, ec).type() == fs::file_type::not_found)
                continue;
            c.nativeRoots.push_back(own);
            c.stockRoots.push_back(own);
        }
        c.roots.bundle = ctx_.document->bundle();
        if (ctx_.samples != nullptr)
        {
            auto roots = ctx_.samples->library().roots();
            c.roots.olderLibraries = std::move(roots.olderLibraries);
            c.roots.externals = std::move(roots.externals);
            c.roots.olderExternals = std::move(roots.olderExternals);
        }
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
                if (volume.removable)
                    for (const auto folder : {domain::projects::kPreviousUsbProjectsFolder,
                                              domain::projects::kLegacyUsbProjectsFolder})
                        if (const auto candidate = root / folder; fs::is_directory(candidate, ec))
                            c.nativeRoots.push_back(candidate);
                c.stockRoots.push_back(root);
                if (volume.removable)
                    c.removableVolumes.push_back(root);
                else
                    c.internalVolume = root;
            }
        return c;
    }

    template <typename T, typename Work, typename Done>
    void job(std::string title, Work work, Done done, bool editsFiles = false)
    {
        if (busy_)
            return ctx_.host->showToast(kBusy);
        if (! workers().threads())
            return ctx_.host->showToast("No file worker available");
        busy_ = true;
        if (editsFiles)
            ctx_.document->setFileEditInProgress(true);
        auto result = std::make_shared<std::optional<base::Result<T>>>();
        constexpr bool cancellable = std::is_invocable_v<Work&, chop::Progress&>;
        auto run = std::make_shared<FileProgress>();
        gui::ProgressRequest request {std::move(title), {}, cancellable, {}};
        if constexpr (cancellable)
            request.onCancel = [weak = weak_from_this(), run] {
                run->popup = nullptr;
                run->progress.cancelled.store(true, std::memory_order_relaxed);
                // A folder scan owns no edits. Let the user retry immediately, even during slow USB I/O.
                if constexpr (std::is_same_v<T, FolderListing>)
                    if (const auto self = weak.lock(); self && self->progress_ == run)
                    {
                        self->busy_ = false;
                        self->progress_.reset();
                    }
            };
        run->popup = ctx_.host->showProgress(std::move(request));
        if constexpr (! cancellable || std::is_same_v<T, FolderListing>)
            if (run->popup)
                run->popup->setIndeterminate();
        progress_ = run;
        workers().run([result, run, work = std::move(work)] {
            try
            {
                const base::os::ScopedDenormalsOff ftz;
                if constexpr (cancellable)
                    result->emplace(work(run->progress));
                else
                    result->emplace(work());
            }
            catch (...)
            {
                result->emplace(base::Result<T>::failure("File operation failed"));
            }
        }, [weak = weak_from_this(), result, run, done = std::move(done), editsFiles] {
            if (const auto self = weak.lock(); self && self->progress_ == run)
            {
                if (editsFiles)
                    self->ctx_.document->setFileEditInProgress(false);
                self->busy_ = false;
                self->progress_.reset();
                if (run->popup != nullptr)
                    run->popup->done();
                if (! run->progress.cancelled.load(std::memory_order_relaxed))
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

    void rename(const fs::path& source, const fs::path& path, const fs::path& root,
                AppContext::SampleNameRequest action = {})
    {
        const auto stamp = libfiles::inspectTrashSource(root, source);
        if (! stamp)
            return ctx_.host->showToast(stamp.error().message);
        const auto title = action.save ? "SAVE RECORDING" : "RENAME FILE";
        const auto stem = source.stem().string();
        auto request = gui::popups::sampleName(title, stem);
        if (gui::popups::sampleNameError(stem).empty())
            request.text = stem;
        request.prompt = "File name";
        request.hint = "The " + source.extension().string() + " extension is kept";
        request.buttons[1].label = action.save ? "SAVE" : "NEXT";
        auto current = [stamp = stamp.value(), valid = action.current] {
            if (valid && ! valid())
                return false;
            const auto now = libfiles::inspectTrashSource(stamp.root, stamp.files.primary.path);
            return now && now.value() == stamp;
        };
        request.onResult = [this, source, path, root, title, action, current](int button, std::string_view name) {
            if (button != 1 || ! gui::popups::sampleNameError(name).empty())
                return;
            if (! current() || ! canChange(root, source))
                return ctx_.host->showToast("The source changed or is no longer available");
            const auto extension = source.extension().string();
            if (! extension.empty() && name.size() > extension.size() &&
                domain::projects::extensionIs(fs::path(name), extension))
                name.remove_suffix(extension.size());
            if (const auto error = gui::popups::sampleNameError(name); ! error.empty())
                return ctx_.host->showToast(error);
            const auto target = path / (std::string(name) + extension);
            if (target == source)
            {
                if (action.kept)
                {
                    action.kept();
                    ctx_.host->showToast("Saved " + source.filename().string());
                }
                if (action.file.empty())
                    folder(path, root, false);
                return;
            }
            std::error_code ec;
            if (fs::exists(fs::symlink_status(target, ec)))
                return ctx_.host->showToast("That file name is already in use");
            reviewMove({{source, target}}, path, root, title, current, action.file.empty());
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
                return ctx_.host->showToast("A marked file is protected or read-only");
            if (move && source.parent_path() == path)
                continue;
            auto target = FileOps::uniqueChild(path, source.filename().string());
            for (int i = 2; occupied.contains(target); ++i)
                target = FileOps::uniqueChild(path, source.stem().string() + " " + std::to_string(i) +
                                                       source.extension().string());
            if (! canChange(root, target, source))
                return ctx_.host->showToast("The destination is protected or unavailable");
            occupied.insert(target);
            changes.push_back({source, target});
        }
        if (changes.empty())
            return ctx_.host->showToast("Choose a different destination");
        if (move)
            return reviewMove(std::move(changes), path, root, "MOVE FILES");
        // A save of the open project gives it a new folder: neither may meet the other.
        const auto& open = ctx_.document->bundle();
        const bool intoOpen = ! open.empty() && std::mismatch(open.begin(), open.end(), path.begin(), path.end()).first == open.end();
        if (intoOpen && (ctx_.document->fileEditInProgress() || ctx_.document->saving()))
            return ctx_.host->showToast("Wait for the current file operation to finish");
        job<void>("COPY FILES", [changes] {
            for (const auto& change : changes)
                if (auto copied = libfiles::copy(change); ! copied)
                    return copied;
            return base::Result<void>{};
        }, [this, path, root](const auto& result) {
            ctx_.host->showToast(result ? "Files copied" : result.error().message);
            folder(path, root, false);
        }, intoOpen);
    }

    void reviewMove(std::vector<libfiles::Change> changes, const fs::path& path, const fs::path& root, std::string title,
                    std::function<bool()> current = {}, bool returnToFiles = true)
    {
        if (ctx_.document->fileEditInProgress() || ctx_.document->saving())
            return ctx_.host->showToast("Wait for the current file operation to finish");
        const auto writable = [this, root](const libfiles::Change& change) {
            return ! writableRoot(change.source).empty() && canChange(root, change.target, change.source);
        };
        if (! std::all_of(changes.begin(), changes.end(), writable))
            return ctx_.host->showToast("A source or destination is protected or unavailable");
        auto scan = catalog();
        auto saved = std::make_shared<std::vector<libfiles::Change>>(std::move(changes));
        auto others = std::make_shared<std::vector<model::SampleRef>>();
        job<libfiles::References>("CHECK PROJECT REFERENCES", [scan, saved, others, open = ctx_.bus->project().samples] {
            *others = libfiles::otherRecordings(scan, open, *saved);
            return libfiles::references(scan, *saved);
        }, [this, scan, saved, others, path, root, writable, current, returnToFiles,
            title = std::move(title)](const auto& result) {
            const libfiles::SampleTest notOurs = [others](const model::SampleRef& ref) {
                return std::find(others->begin(), others->end(), ref) != others->end();
            };
            if (! result)
                return ctx_.host->showToast(result.error().message);
            if (! result.value().stock.empty())
                return info("STOCK PROJECT USES THIS FILE", {result.value().stock.front().filename().string(),
                                                             "Copy the file to keep that project's sample link."});
            if (! result.value().recovery.empty())
                return info("PROJECT RECOVERY COPY IN USE", {result.value().recovery.front().stem().string(),
                                                              "Save the recovered edits before moving this file."});
            const bool live = libfiles::uses(ctx_.bus->project().samples, scan.roots, *saved, notOurs);
            if (live && ctx_.document->readOnly())
                return ctx_.host->showToast("The open project uses this file and is read-only");
            std::vector<std::string> lines {current ? "Use " + saved->front().target.filename().string() + "?"
                                                    : std::to_string(saved->size()) + " file(s) to " + path.filename().string()};
            if (live)
                lines.push_back("Update the open project and clear its undo history");
            else if (ctx_.bus->canRedo())
                lines.push_back("Clear redo history to avoid restoring old file links");
            if (sticksUnseen(saved->front().source))
                lines.push_back(kSticksUnseen);
            const auto& linked = result.value().native;
            if (linked.size() > 2)
                lines.push_back("Update links in " + std::to_string(linked.size()) + " saved projects");
            else
                for (const auto& bundle : linked)
                    lines.push_back("Update " + bundle.stem().string());
            if (! others->empty() || ! result.value().others.empty())
                lines.push_back("Links to other recordings by this name are not changed");
            if (const int n = result.value().replaced; n == 1) // parameters a newer version wrote
                lines.push_back("1 parameter this version does not know is replaced by its default");
            else if (n > 1)
                lines.push_back(std::to_string(n) +
                                " parameters this version does not know are replaced by their defaults");
            confirm(title, std::move(lines), "APPLY",
                    [this, scan, saved, refs = result.value(), path, root, live, notOurs, writable, current, returnToFiles] {
                if (ctx_.document->fileEditInProgress() || ctx_.document->saving() || (current && ! current()))
                    return ctx_.host->showToast("The file or take changed. Try again.");
                if (! std::all_of(saved->begin(), saved->end(), writable))
                    return ctx_.host->showToast("A source or destination is no longer writable");
                const auto mounted = catalog();
                if (mounted.nativeRoots != scan.nativeRoots || mounted.stockRoots != scan.stockRoots ||
                    mounted.internalVolume != scan.internalVolume || mounted.removableVolumes != scan.removableVolumes ||
                    mounted.roots.externals != scan.roots.externals ||
                    mounted.roots.olderExternals != scan.roots.olderExternals)
                    return ctx_.host->showToast("Storage changed. Review the move again.");
                if (ctx_.document->bundle() != scan.roots.bundle || (live && ctx_.document->readOnly()) ||
                    libfiles::uses(ctx_.bus->project().samples, scan.roots, *saved, notOurs) != live)
                    return ctx_.host->showToast("The open project changed. Review the move again.");
                auto relinked = std::make_shared<libfiles::RelinkedProject>();
                job<void>("UPDATE FILES AND PROJECT LINKS", [scan, saved, refs, relinked] {
                    return libfiles::relocate(scan, *saved, refs, relinked.get());
                }, [this, scan, saved, path, root, relinked, notOurs, returnToFiles, rename = bool(current)](const auto& moved) {
                    ctx_.document->sampleLinksUpdated(scan.roots.bundle, relinked->before, relinked->after);
                    // Earlier originals can already have moved if a later path fails during cleanup.
                    const auto completed = std::span(*saved).first(relinked->removed);
                    for (const auto& change : completed)
                        if (ctx_.samples)
                            ctx_.samples->tracks().moved(change.source, change.target);
                    auto pool = ctx_.bus->project().samples;
                    if (libfiles::rebind(pool, scan.roots, completed, notOurs))
                    {
                        ctx_.bus->endGroup();
                        if (ctx_.bus->execute(edit::makeSetValue("RELINK MOVED FILES", domain::samplePoolValue(),
                                                                std::move(pool), edit::Coalesce::No)))
                            ctx_.bus->history().clear();
                    }
                    for (const auto& change : completed)
                    {
                        marked_.erase(change.source);
                        if (lib::isAudioFileName(change.source.filename().string()))
                        {
                            ctx_.bus->history().clearRedo();
                            if (ctx_.sampleMoved)
                                ctx_.sampleMoved(change.source, change.target);
                        }
                    }
                    ctx_.host->showToast(! moved ? moved.error().message :
                        rename ? "Saved " + saved->front().target.filename().string() : "Files moved");
                    if (returnToFiles)
                        folder(path, root, false);
                }, true);
            });
        });
    }

    void reviewTrash(const fs::path& file, const fs::path& root, std::function<void()> done = {})
    {
        if (! canChange(root, file))
            return ctx_.host->showToast("This location is protected or unavailable");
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
            std::vector<std::string> lines {selected.source.filename().string()};
            if (sticksUnseen(selected.source))
                lines.push_back(kSticksUnseen);
            confirm("MOVE TO TRASH", std::move(lines), "MOVE TO TRASH", [this, root, selected, source, done] {
                if (! canChange(root, selected.source))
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
                        if (! canChange(root, item.original, item.savedFile()))
                            return ctx_.host->showToast("The original location is protected or unavailable");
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
            if (sticksUnseen(path))
                ctx_.host->showToast(kSticksUnseen);
        });
    }

    AppContext& ctx_;
    FolderCounts counts_;
    base::FileOrder order_ = base::FileOrder::AToZ;
    std::map<fs::path, bool> marked_;
    bool busy_ = false;
    bool emptying_ = false; // a TRASH AUTO-EMPTY pass is queued or running
    std::shared_ptr<FileProgress> progress_;
    std::shared_ptr<chop::Progress> audition_;
    std::vector<Session> editors_; // slice editors that were opened and not left with BACK
    std::unique_ptr<services::library::Workers> worker_;
};
} // namespace

void registerFilesApp(UiRouter& router, AppContext& context)
{
    auto files = std::make_shared<Files>(context);
    router.addFrame([files](double) { files->frame(); });
    context.nameSample = [weak = std::weak_ptr<Files>(files)](AppContext::SampleNameRequest action) {
        const auto service = weak.lock();
        return service && service->nameSample(std::move(action));
    };
    context.trashSample = [weak = std::weak_ptr<Files>(files)](const fs::path& file, std::function<void()> done) {
        const auto service = weak.lock();
        return service && service->trashSample(file, std::move(done));
    };
    context.openChop = [weak = std::weak_ptr<Files>(files)](const fs::path& file) {
        const auto service = weak.lock();
        return service && service->openChop(file);
    };
    context.openChopAt = [weak = std::weak_ptr<Files>(files)](const fs::path& file, AppContext::ChopCuts cuts) {
        const auto service = weak.lock();
        return service && service->openChopAt(file, std::move(cuts));
    };
    router.addCommand("system.files", [files](const gui::UiCommand&) { return files->open(); });
}
} // namespace app
