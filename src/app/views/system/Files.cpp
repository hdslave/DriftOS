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
#include "base/os/File.h"
#include "domain/LibraryFiles.h"
#include "domain/MidiImport.h"
#include "domain/ModelSlots.h"
#include "domain/Projects.h"
#include "domain/SampleEdits.h"
#include "edit/SetValue.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ColumnSpec.h"
#include "gui/core/UiState.h"
#include "gui/widgets/Progress.h"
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
        if (busy_ || ctx_.document == nullptr || ctx_.host == nullptr ||
            ! lib::isAudioFileName(file.filename().string()))
            return false;
        chopSettings(file);
        return true;
    }

    // The slice editor on a file that a track plays, with the track's cuts (`at`: fractions of its length).
    bool openChopAt(const fs::path& file, const std::vector<double>& at)
    {
        if (busy_ || at.empty() || ctx_.document == nullptr || ctx_.host == nullptr ||
            ! lib::isAudioFileName(file.filename().string()))
            return false;
        auto options = chopDefaults();
        options.parts = 1; // the file whole: the cuts are where the track has them
        options.zeroSnap = false;
        job<chop::SlicePlan>("PREPARE SLICES", [file, options](chop::Progress& progress) {
            return chop::planSlices(file, options, progress, true);
        }, [this, options, at](auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            auto plan = std::make_shared<chop::SlicePlan>(std::move(result.value()));
            plan->slices.clear();
            for (const double f : at)
            {
                const auto start = std::clamp<std::int64_t>(std::llround(f * static_cast<double>(plan->frames)), 0, plan->frames - 1);
                if (plan->slices.empty() || start > plan->slices.back().start)
                    plan->slices.push_back({start});
            }
            auto again = options; // AUTO SLICE in the editor: by transients
            again.mode = chop::Mode::Transient;
            sliceList(std::make_shared<ChopSession>(ChopSession {again, std::move(plan)}));
        });
        return true;
    }

private:
    lib::Workers& workers()
    {
        if (! worker_)
            worker_ = std::make_unique<lib::Workers>(ctx_.platform ? ctx_.platform->threadMap() : base::threads::ThreadMap {}, 1);
        return *worker_;
    }

    libfiles::DriveKind driveKind(const fs::path& root) const
    {
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
                if (volume.removable && root == volume.mountPoint)
                    return libfiles::DriveKind::Usb;
        return libfiles::DriveKind::Library;
    }

    bool canChange(const fs::path& root, const fs::path& path, const fs::path& source = {}) const
    {
        const auto data = ctx_.document->dataDir();
        bool available = root == data;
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
                        kind = libfiles::DriveKind::Usb;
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
            actions.push_back({"OPEN IN CHOP", [this, file] { chopSettings(file); }});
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
        options.bpm = std::clamp(ctx_.bus->project().settings.tempo, 20.0, 300.0);
        options.zeroSnap = ctx_.host->values().get("wave.zeroSnap", 0) >= 0.5f;
        return options;
    }

    void chopSettings(const fs::path& file)
    {
        if (busy_)
            return;
        using Kind = gui::ColumnSpec::Kind;
        static constexpr gui::ColumnSpec parts {.label = "EQUAL PARTS", .kind = Kind::Integer, .minValue = 1, .maxValue = 999};
        static constexpr gui::ColumnSpec bpm {.label = "SOURCE / GRID BPM", .kind = Kind::Continuous,
            .minValue = 20, .maxValue = 300, .coarseStep = 1, .fineStep = 0.1f};
        static constexpr gui::ColumnSpec beats {.label = "BEATS PER SLICE", .kind = Kind::Continuous,
            .minValue = 0.25f, .maxValue = 16, .coarseStep = 1, .fineStep = 0.25f};
        static constexpr gui::ColumnSpec first {.label = "FIRST CUT (SECONDS)", .kind = Kind::Continuous,
            .minValue = 0, .maxValue = 86400, .coarseStep = 1, .fineStep = 0.01f};
        static constexpr gui::ColumnSpec sensitivity {.label = "TRANSIENT SENSITIVITY", .kind = Kind::Integer,
            .minValue = 1, .maxValue = 100};
        static constexpr gui::ColumnSpec track {.label = "DESTINATION TRACK", .kind = Kind::Integer,
            .minValue = 1, .maxValue = base::kTracks};
        auto options = std::make_shared<chop::Options>(chopDefaults());
        gui::SettingRequest request;
        request.title = "CHOP";
        request.rows = {{"CUT MODE", {"EQUAL", "BPM GRID", "TRANSIENT", "MANUAL"}},
                        {parts.label, {}, 0, &parts, static_cast<float>(options->parts)},
                        {bpm.label, {}, 0, &bpm, static_cast<float>(options->bpm)},
                        {beats.label, {}, 0, &beats, static_cast<float>(options->beats)},
                        {first.label, {}, 0, &first, static_cast<float>(options->firstSeconds)},
                        {sensitivity.label, {}, 0, &sensitivity, static_cast<float>(options->sensitivity)},
                        {"MANUAL CUT TIMES", {}, 0, nullptr, 0, false, true},
                        {"ZERO SNAP", {"OFF", "ON"}, options->zeroSnap ? 1 : 0},
                        {"NORMALIZE EACH SLICE", {"OFF", "ON"}},
                        {"EXPORT TO SAMPLES", {}, 0, nullptr, 0, false, true},
                        {"EDIT SLICES", {}, 0, nullptr, 0, false, true},
                        {"AFTER EXPORT", {"FILES ONLY", "LOAD TO TRACK", "MAKE KIT"}},
                        {track.label, {}, 0, &track, static_cast<float>(options->destinationTrack + 1)},
                        {"CHOP IN PLACE ON TRACK", {}, 0, nullptr, 0, false, true}};
        request.onCommit = [this, file, options](int row, int selected, float value) {
            switch (row)
            {
                case 0: options->mode = static_cast<chop::Mode>(selected); break;
                case 1: options->parts = static_cast<int>(std::lround(value)); break;
                case 2: options->bpm = static_cast<double>(value); break;
                case 3: options->beats = static_cast<double>(value); break;
                case 4: options->firstSeconds = static_cast<double>(value); break;
                case 5: options->sensitivity = static_cast<int>(std::lround(value)); break;
                case 6: manualCuts(options); break;
                case 7: // the wave screens' one switch
                    options->zeroSnap = selected != 0;
                    ctx_.host->values().set("wave.zeroSnap", 0, options->zeroSnap ? 1.0f : 0.0f);
                    break;
                case 8: options->normalize = selected != 0; break;
                case 9: exportChop(file, *options); break;
                case 10: editChop(file, *options); break;
                case 11: options->after = static_cast<chop::AfterExport>(selected); break;
                case 12: options->destinationTrack = std::clamp(static_cast<int>(std::lround(value)) - 1, 0, base::kTracks - 1); break;
                case 13: chopInPlace(file, *options); break;
                default: break;
            }
        };
        ctx_.host->showSetting(std::move(request));
    }

    struct ChopSession
    {
        chop::Options options;
        std::shared_ptr<chop::SlicePlan> plan;
        enum class Target { Selected, Marked, All } target = Target::Selected;
        bool snapping = false;                // a worker looks for a zero crossing …
        struct Snap { std::size_t line; int direction; };
        std::optional<Snap> snapNext {};      // … and this line came to rest since

        template <class Change> void process(std::size_t selected, Change change)
        {
            for (std::size_t i = 0; i < plan->slices.size(); ++i)
                if (target == Target::All || (target == Target::Marked ? plan->slices[i].marked : i == selected))
                    change(plan->slices[i]);
        }
    };
    using Session = std::shared_ptr<ChopSession>;

    void editChop(const fs::path& file, chop::Options options)
    {
        job<chop::SlicePlan>("PREPARE SLICES", [file, options](chop::Progress& progress) {
            return chop::planSlices(file, options, progress, true);
        }, [this, options](auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            auto plan = std::make_shared<chop::SlicePlan>(std::move(result.value()));
            sliceList(std::make_shared<ChopSession>(ChopSession {options, std::move(plan)}));
        });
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
        }, [weak = weak_from_this(), session, found, line, frame] {
            const auto self = weak.lock();
            if (! self)
                return;
            session->snapping = false;
            auto& now = *session->plan;
            if (line <= now.slices.size() && now.boundary(line) == frame && now.move(line, *found))
                self->ctx_.host->requestRedraw();
            if (const auto next = std::exchange(session->snapNext, std::nullopt))
                self->snapLine(session, *next);
        });
    }

    void exportEdited(const Session& session, int only = -1, bool marked = false)
    {
        auto options = session->options;
        options.edited = std::make_shared<const chop::SlicePlan>(*session->plan);
        options.onlySlice = only;
        options.markedOnly = marked;
        exportChop(session->plan->source, std::move(options));
    }

    void sliceList(const Session& session)
    {
        std::vector<Entry> entries;
        const auto& plan = *session->plan;
        entries.push_back({"WAVEFORM", [this, session] {
            chop::WaveformActions actions;
            actions.back = [this, session] { sliceList(session); };
            actions.edit = [this, session](std::size_t i) { sliceMenu(session, i); };
            actions.stop = [this] { stopAudition(); };
            actions.snap = [this, session](std::size_t line, int direction) { snapLine(session, {line, direction}); };
            if (ctx_.samples)
            {
                actions.audition = [this, session](std::size_t i) { auditionSlice(session, i); };
                actions.toPad = [this, session](std::size_t i, int pad) { sliceToPad(session, i, pad); };
            }
            ctx_.host->showPopup(chop::waveformPopup(session->plan, std::move(actions)));
        }});
        entries.push_back({"CHOP IN PLACE ON TRACK " + std::to_string(session->options.destinationTrack + 1),
                           [this, session] { loadInPlace(session->plan, session->options); }});
        entries.push_back({"EXPORT ALL", [this, session] { exportEdited(session); }});
        if (std::any_of(plan.slices.begin(), plan.slices.end(), [](const auto& slice) { return slice.marked; }))
            entries.push_back({"EXPORT MARKED", [this, session] { exportEdited(session, -1, true); }});
        entries.push_back({"AUTO SLICE", [this, session] { confirmAutoSlice(session); }});
        for (std::size_t i = 0; i < plan.slices.size(); ++i)
        {
            char label[96];
            std::snprintf(label, sizeof(label), "%s%03u   %.3f - %.3f s", plan.slices[i].marked ? "* " : "",
                          static_cast<unsigned>(i + 1), static_cast<double>(plan.boundary(i)) / plan.rate,
                          static_cast<double>(plan.boundary(i + 1)) / plan.rate);
            entries.push_back({label, [this, session, i] { sliceMenu(session, i); }});
        }
        list("EDIT SLICES", std::move(entries));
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
            sliceList(session);
        });
    }

    void sliceMenu(const Session& session, std::size_t i)
    {
        auto& plan = *session->plan;
        auto& slice = plan.slices[i];
        std::vector<Entry> entries;
        const auto number = [this, &entries, session, i](std::string label, std::int64_t current,
            std::int64_t lo, std::int64_t hi, std::function<void(std::int64_t)> apply) {
            if (lo > hi)
                return;
            auto display = label + "   " + std::to_string(current);
            entries.push_back({std::move(display), [this, session, i, label, current, lo, hi, apply] {
                gui::DialogRequest request;
                request.title = label;
                request.text = std::to_string(current);
                request.prompt = "Enter " + std::to_string(lo) + " to " + std::to_string(hi);
                request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"APPLY", gui::ButtonStyle::Primary}};
                auto parse = [lo, hi](std::string_view text) -> std::optional<std::int64_t> {
                    std::int64_t value = 0;
                    const auto [ptr, error] = std::from_chars(text.data(), text.data() + text.size(), value);
                    if (error != std::errc{} || ptr != text.data() + text.size() || value < lo || value > hi)
                        return {};
                    return value;
                };
                request.validate = [parse](std::string_view text) {
                    return parse(text) ? "" : "Enter a whole number in range";
                };
                request.onResult = [this, session, i, apply, parse](int button, std::string_view text) {
                    if (button == 1)
                        if (auto value = parse(text))
                            apply(*value);
                    sliceMenu(session, i);
                };
                ctx_.host->showDialog(std::move(request));
            }});
        };
        const auto start = plan.boundary(i), end = plan.boundary(i + 1);
        number("START FRAME", start, i == 0 ? 0 : plan.boundary(i - 1) + 1, end - 1,
               [session, i](auto frame) { session->plan->move(i, frame); });
        number("END FRAME", end, start + 1, i + 1 == plan.slices.size() ? plan.frames : plan.boundary(i + 2) - 1,
               [session, i](auto frame) { session->plan->move(i + 1, frame); });
        if (plan.slices.size() < chop::kMaxSlices)
            number("SPLIT AT FRAME", start + (end - start) / 2, start + 1, end - 1,
                   [session, i](auto frame) { session->plan->split(i, frame); });
        if (i > 0)
            entries.push_back({"MERGE WITH PREVIOUS", [this, session, i] {
                session->plan->mergePrevious(i);
                sliceList(session);
            }});
        entries.push_back({slice.marked ? "UNMARK SLICE" : "MARK SLICE", [this, session, i] {
            auto& marked = session->plan->slices[i].marked;
            marked = ! marked;
            sliceList(session);
        }});
        using Target = ChopSession::Target;
        const auto firstMarked = std::find_if(plan.slices.begin(), plan.slices.end(), [](const auto& s) { return s.marked; });
        const bool marked = firstMarked != plan.slices.end();
        if (! marked && session->target == Target::Marked)
            session->target = Target::Selected;
        const std::string target = session->target == Target::Marked ? "MARKED" :
                                   session->target == Target::All ? "ALL" : "THIS SLICE";
        entries.push_back({"PROCESS TARGET   " + target, [this, session, i, marked] {
            session->target = session->target == Target::Selected && marked ? Target::Marked :
                              session->target == Target::All ? Target::Selected : Target::All;
            sliceMenu(session, i);
        }});
        const auto& settings = session->target == Target::Marked && ! slice.marked ? *firstMarked : slice;
        entries.push_back({settings.mono ? "CHANNELS   MONO" : "CHANNELS   ORIGINAL", [this, session, i, mono = ! settings.mono] {
            session->process(i, [mono](auto& s) { s.mono = mono; });
            sliceMenu(session, i);
        }});
        if (! settings.paulStretch)
        {
            entries.push_back({settings.reverse ? "REVERSE   ON" : "REVERSE   OFF", [this, session, i, reverse = ! settings.reverse] {
                session->process(i, [reverse](auto& s) { s.paulStretch = false; s.reverse = reverse; });
                sliceMenu(session, i);
            }});
            number("PITCH (semitones)", settings.semitones, -24, 24, [session, i](auto v) {
                session->process(i, [v](auto& s) { s.paulStretch = false; s.semitones = static_cast<int>(v); });
            });
            const double bpm = std::clamp(ctx_.bus->project().settings.tempo, 20.0, 300.0);
            char stretch[96];
            std::snprintf(stretch, sizeof(stretch), "TIME STRETCH   %s   %.1f > %.1f BPM",
                          settings.durationRatio == 1.0 ? "OFF" : "ON", session->options.bpm, bpm);
            entries.push_back({stretch, [this, session, i, ratio = settings.durationRatio == 1.0 ? session->options.bpm / bpm : 1.0] {
                session->process(i, [ratio](auto& s) { s.paulStretch = false; s.durationRatio = ratio; });
                sliceMenu(session, i);
                if (ratio == 1.0 && session->options.bpm == ctx_.bus->project().settings.tempo)
                    ctx_.host->showToast("Source and project already have the same tempo");
            }});
        }
        else
        {
            char ratio[48];
            std::snprintf(ratio, sizeof ratio, "STRETCH   %.10g x", settings.paul.ratio);
            entries.push_back({ratio, [this, session, i, value = settings.paul.ratio] {
                gui::DialogRequest request;
                request.title = "STRETCH";
                request.prompt = "Multiplier from 1 to 16";
                char text[32];
                std::snprintf(text, sizeof text, "%.10g", value);
                request.text = text;
                request.buttons = {{"CANCEL"}, {"APPLY", gui::ButtonStyle::Primary}};
                const auto parse = [](std::string_view input) {
                    double v = 0;
                    const auto [ptr, ec] = std::from_chars(input.data(), input.data() + input.size(), v);
                    return ec == std::errc{} && ptr == input.data() + input.size() && v >= 1 && v <= dsp::stretch::PaulSettings::maxRatio ? v : 0.0;
                };
                request.validate = [parse](std::string_view input) { return parse(input) ? "" : "Enter 1 to 16"; };
                request.onResult = [this, session, i, parse](int button, std::string_view input) {
                    if (const double v = parse(input); button == 1 && v > 0)
                        session->process(i, [v](auto& s) { s.paulStretch = true; s.paul.ratio = v; });
                    sliceMenu(session, i);
                };
                ctx_.host->showDialog(std::move(request));
            }});
            const auto windowText = [rate = plan.rate](int n) {
                return std::to_string(n) + "  (" + std::to_string(std::lround(1000.0 * n / rate)) + " ms)";
            };
            entries.push_back({"WINDOW   " + windowText(settings.paul.window), [this, session, i, windowText] {
                std::vector<Entry> windows;
                for (int n : {4096, 8192, 16384})
                    windows.push_back({windowText(n), [this, session, i, n] {
                        session->process(i, [n](auto& s) { s.paulStretch = true; s.paul.window = n; });
                        sliceMenu(session, i);
                    }});
                list("WINDOW", std::move(windows), false, [this, session, i] { sliceMenu(session, i); });
            }});
        }
        number("GAIN (dB)", settings.gainDb, -60, 24, [session, i](auto v) {
            session->process(i, [v](auto& s) { s.gainDb = static_cast<int>(v); });
        });
        number("FADE IN (ms)", settings.fadeInMs, 0, 10000, [session, i](auto v) {
            session->process(i, [v](auto& s) { s.fadeInMs = static_cast<int>(v); });
        });
        number("FADE OUT (ms)", settings.fadeOutMs, 0, 10000, [session, i](auto v) {
            session->process(i, [v](auto& s) { s.fadeOutMs = static_cast<int>(v); });
        });
        entries.push_back({settings.trimSilence ? "TRIM SILENCE   ON" : "TRIM SILENCE   OFF", [this, session, i, trim = ! settings.trimSilence] {
            session->process(i, [trim](auto& s) { s.trimSilence = trim; });
            sliceMenu(session, i);
        }});
        entries.push_back({settings.paulStretch ? "PAUL STRETCH   ON" : "PAUL STRETCH   OFF",
                           [this, session, i, enable = ! settings.paulStretch] {
            session->process(i, [enable](auto& s) { s.paulStretch = enable; });
            sliceMenu(session, i);
        }});
        entries.push_back({"EXPORT THIS SLICE", [this, session, i] { exportEdited(session, static_cast<int>(i)); }});
        list("EDIT SLICE", std::move(entries), false, [this, session] { sliceList(session); });
    }

    void manualCuts(const std::shared_ptr<chop::Options>& options)
    {
        gui::DialogRequest request;
        request.title = "MANUAL CUTS";
        request.prompt = "Enter cut times in seconds, separated by commas";
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"SET CUTS", gui::ButtonStyle::Primary}};
        request.validate = [](std::string_view text) {
            auto cuts = chop::parseCuts(text);
            return cuts ? std::string {} : cuts.error().message;
        };
        request.onResult = [options](int result, std::string_view text) {
            if (result == 1)
                if (auto cuts = chop::parseCuts(text); cuts)
                    options->cutsSeconds = std::move(cuts.value());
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
        bool stay = false;                          // the slice editor stays open instead of the exported folder
    };
    using Load = std::shared_ptr<ChopLoad>;

    void exportChop(const fs::path& file, chop::Options options)
    {
        if (busy_)
            return;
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
        request.onResult = [this, file, options](int button, std::string_view stem) mutable {
            if (button != 1 || ! gui::popups::sampleNameError(stem).empty())
                return;
            options.folderStem = stem;
            confirmChop(file, std::move(options));
        };
        ctx_.host->showDialog(std::move(request));
    }

    void confirmChop(const fs::path& file, chop::Options options)
    {
        if (options.after == chop::AfterExport::Files)
            return renderChop(file, std::move(options), {});
        const auto* state = ctx_.state();
        if (! state || ! ctx_.samples)
            return ctx_.host->showToast("Sample loading is unavailable");
        const bool kit = options.after == chop::AfterExport::MakeKit;
        auto batch = kit ? loadOnto(0, base::kTracks) : loadOnto(options.destinationTrack, 1);
        if (kit)
            batch->label = "MAKE KIT";
        if (! kit && batch->original.front().type != model::TrackType::Sample)
            return ctx_.host->showToast("Choose a SAMPLE track for the chain");
        const auto title = kit ? "MAKE KIT" : "LOAD TO TRACK";
        const auto detail = kit ? "First 16 exported slices to tracks 1-16. Non-sample tracks are skipped." :
            "Join the exported slices and replace the sample on track " + std::to_string(batch->first + 1) + "?";
        confirm(title, {"Scene " + std::to_string(batch->scene + 1), detail}, title, [this, batch, file, options] {
            if (ctx_.bus->generation() != batch->generation)
                return ctx_.host->showToast("Project changed. Reopen CHOP.");
            renderChop(file, options, batch);
        });
    }

    // What tracks first … first + count − 1 of the current scene play now, to be replaced together or not at all.
    Load loadOnto(int first, int count) const
    {
        auto batch = std::make_shared<ChopLoad>();
        batch->generation = ctx_.bus->generation();
        batch->scene = ctx_.state()->scene - 1;
        batch->first = first;
        const auto& scene = ctx_.bus->project().scenes[static_cast<std::size_t>(batch->scene)];
        for (int i = first; i < first + count; ++i)
        {
            const auto& t = scene.tracks[static_cast<std::size_t>(i)];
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
        auto batch = loadOnto(pad, 1);
        if (batch->original.front().type != model::TrackType::Sample)
            return ctx_.host->showToast("Choose a SAMPLE track's pad");
        batch->label = "SLICE TO PAD";
        batch->finished = "Slice " + std::to_string(slice + 1) + " is on pad " + std::to_string(pad + 1);
        batch->stay = true;
        auto options = session->options;
        options.edited = std::make_shared<const chop::SlicePlan>(*session->plan);
        options.after = chop::AfterExport::MakeKit; // one file for one track, no chain
        options.onlySlice = static_cast<int>(slice);
        options.markedOnly = false;
        renderChop(session->plan->source, std::move(options), batch);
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
    void loadInPlace(const std::shared_ptr<const chop::SlicePlan>& plan, const chop::Options& options)
    {
        const int track = options.destinationTrack;
        if (! ctx_.samples || ctx_.state() == nullptr)
            return ctx_.host->showToast("Sample loading is unavailable");
        if (plan->processed() || options.normalize)
            return ctx_.host->showToast("Edited or normalized slices need an export: use LOAD TO TRACK");
        auto batch = loadOnto(track, 1);
        if (batch->original.front().type != model::TrackType::Sample)
            return ctx_.host->showToast("Choose a SAMPLE track");
        auto& out = batch->output;
        out.files = 1;
        out.rate = plan->rate;
        out.trackFiles.push_back({0, plan->source});
        for (const auto& slice : plan->slices)
            out.chainStarts.push_back(slice.start);
        if (plan->end < plan->frames) // what follows the last slice's end is a slice of its own
            out.chainStarts.push_back(plan->end);
        if (out.chainStarts.size() > model::slice::kTableSlices)
            return ctx_.host->showToast("A track plays up to 64 slices. Make fewer, or export them");
        batch->label = "CHOP IN PLACE";
        confirm("CHOP IN PLACE", {"Scene " + std::to_string(batch->scene + 1),
                                  "Play this file on track " + std::to_string(track + 1) + " in " +
                                      std::to_string(out.chainStarts.size()) + " slices? It replaces the track's sample."},
                "CHOP IN PLACE", [this, batch] {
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

    void renderChop(const fs::path& file, chop::Options options, const Load& batch)
    {
        const auto directory = ctx_.samples ? ctx_.samples->samplesDirectory() : ctx_.document->dataDir() / "Samples";
        job<chop::Output>("EXPORT CHOPS", [directory, file, options](chop::Progress& progress) {
            return chop::exportSlices(file, directory, options, progress);
        }, [this, root = directory.parent_path(), batch](auto& result) {
            if (! result)
                return ctx_.host->showToast(result.error().message);
            if (! batch || ! batch->stay)
                folder(result->folder, root, false);
            const auto status = std::to_string(result->files) + " slices exported";
            if (! batch || result->trackFiles.empty())
            {
                const auto detail = ! result->notice.empty() ? result->notice :
                    result->over64Seconds ? std::to_string(result->over64Seconds) + " over 64 seconds." : "";
                return ctx_.host->showToast(status + (detail.empty() ? "" : ". " + detail));
            }
            batch->output = std::move(result.value());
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
                        at[i] = static_cast<std::int64_t>(std::ceil(static_cast<double>(starts[i]) * base::kEngineRate / batch->output.rate));
                        if (i > 0)
                            at[i] = std::max(at[i], at[i - 1] + 1);
                    }
                    for (std::size_t i = starts.size(); i-- > 0;)
                        at[i] = std::min(at[i], i + 1 < starts.size() ? at[i + 1] - 1 : load.frames - 1);
                    grid.emplace();
                    grid->gridCount = static_cast<int>(count);
                    for (std::size_t i = 0; i < starts.size(); ++i)
                        grid->grids.insert(grid->grids.end(), {static_cast<std::int64_t>(i), at[i]});
                }
                const int offset = batch->output.trackFiles[batch->cursor++].offset;
                batch->loads.push_back({batch->first + offset, std::move(load), std::move(grid)});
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

    libfiles::Catalog catalog() const
    {
        libfiles::Catalog c;
        c.projects = ctx_.document->projectsDir();
        c.roots.library = ctx_.document->dataDir();
        const auto previous = ctx_.document->previousProjectsDir();
        if (previous != c.projects)
        {
            c.nativeRoots.push_back(previous);
            c.stockRoots.push_back(previous);
        }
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
                if (volume.removable)
                    for (const auto folder : {domain::projects::kPreviousUsbProjectsFolder,
                                              domain::projects::kLegacyUsbProjectsFolder})
                        if (const auto candidate = root / folder; fs::is_directory(candidate, ec))
                            c.nativeRoots.push_back(candidate);
                c.stockRoots.push_back(root);
            }
        return c;
    }

    template <typename T, typename Work, typename Done>
    void job(std::string title, Work work, Done done, bool editsFiles = false)
    {
        if (busy_)
            return ctx_.host->showToast("A file operation is still in progress");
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
        job<libfiles::References>("CHECK PROJECT REFERENCES", [scan, saved] {
            return libfiles::references(scan, *saved);
        }, [this, scan, saved, path, root, writable, current, returnToFiles, title = std::move(title)](const auto& result) {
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
            std::vector<std::string> lines {current ? "Use " + saved->front().target.filename().string() + "?"
                                                    : std::to_string(saved->size()) + " file(s) to " + path.filename().string()};
            if (live)
                lines.push_back("Update the open project and clear its undo history");
            else if (ctx_.bus->canRedo())
                lines.push_back("Clear redo history to avoid restoring old file links");
            const auto& linked = result.value().native;
            if (linked.size() > 2)
                lines.push_back("Update links in " + std::to_string(linked.size()) + " saved projects");
            else
                for (const auto& bundle : linked)
                    lines.push_back("Update " + bundle.stem().string());
            if (const int n = result.value().replaced; n == 1) // parameters a newer version wrote
                lines.push_back("1 parameter this version does not know is replaced by its default");
            else if (n > 1)
                lines.push_back(std::to_string(n) +
                                " parameters this version does not know are replaced by their defaults");
            confirm(title, std::move(lines), "APPLY",
                    [this, scan, saved, refs = result.value(), path, root, live, writable, current, returnToFiles] {
                if (ctx_.document->fileEditInProgress() || ctx_.document->saving() || (current && ! current()))
                    return ctx_.host->showToast("The file or take changed. Try again.");
                if (! std::all_of(saved->begin(), saved->end(), writable))
                    return ctx_.host->showToast("A source or destination is no longer writable");
                const auto mounted = catalog();
                if (mounted.nativeRoots != scan.nativeRoots || mounted.stockRoots != scan.stockRoots ||
                    mounted.roots.externals != scan.roots.externals)
                    return ctx_.host->showToast("Storage changed. Review the move again.");
                if (ctx_.document->bundle() != scan.roots.bundle || (live && ctx_.document->readOnly()) ||
                    libfiles::uses(ctx_.bus->project().samples, scan.roots, *saved) != live)
                    return ctx_.host->showToast("The open project changed. Review the move again.");
                auto relinked = std::make_shared<libfiles::RelinkedProject>();
                job<void>("UPDATE FILES AND PROJECT LINKS", [scan, saved, refs, relinked] {
                    return libfiles::relocate(scan, *saved, refs, relinked.get());
                }, [this, scan, saved, path, root, relinked, returnToFiles, rename = bool(current)](const auto& moved) {
                    ctx_.document->sampleLinksUpdated(scan.roots.bundle, relinked->before, relinked->after);
                    // Earlier originals can already have moved if a later path fails during cleanup.
                    const auto completed = std::span(*saved).first(relinked->removed);
                    for (const auto& change : completed)
                        if (ctx_.samples)
                            ctx_.samples->tracks().moved(change.source, change.target);
                    auto pool = ctx_.bus->project().samples;
                    if (libfiles::rebind(pool, scan.roots, completed))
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
            confirm("MOVE TO TRASH", {selected.source.filename().string()}, "MOVE TO TRASH", [this, root, selected, source, done] {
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
    context.openChopAt = [weak = std::weak_ptr<Files>(files)](const fs::path& file, const std::vector<double>& at) {
        const auto service = weak.lock();
        return service && service->openChopAt(file, at);
    };
    router.addCommand("system.files", [files](const gui::UiCommand&) { return files->open(); });
}
} // namespace app
