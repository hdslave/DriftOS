// BROWSE (browse/Commands.md, LIB-001…018): the library tree of the app's SampleLibrary flattened into view "browse",
// the preview through the SampleHost's PreviewService (installed into the engine's preview voice), loads through
// TrackSamples::loadFile and domain/SampleEdits (one undo step), unload.
// Folder reads and searches use a snapshot of the locations. Only the message thread publishes a finished tree.
// BROWSE BY › SEARCH lists matches across locations for "browse.search.<text>" (the search dialog's
// GO). The browse.* preferences are a parameter layer (no catalogue rows), so the screen, its strip and the SETTING
// popup read and write the same values.
// Opened for a plug-in (the screen "plugin.browse", SamplePick.h) the same tree shows the plug-in's file as the
// assigned one, greys out the types it cannot read and hands a loaded file to it instead of to the track.
#include "app/DeckHost.h"
#include "app/SampleVolumes.h"
#include "app/views/FileOrder.h"
#include "app/views/FolderCounts.h"
#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/SampleHost.h"
#include "domain/SampleEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/Popup.h"
#include "gui/widgets/Progress.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/browse/BrowseView.h"
#include "model/Project.h"
#include "params/MasterKey.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace app::track
{
namespace
{
namespace fs = std::filesystem;
namespace lib = services::library;
using Row = gui::TreeRowModel;

enum Setting : int
{
    kFilterType,
    kSort,
    kPreview,
    kPreviewVolume,
    kLoadTo,
    kInfo,          // read-only
    kPreviewMonitor // SETTING › PREVIEW MONITOR (not on the strip)
};
constexpr int kSettings = 7;
constexpr std::array<std::string_view, kSettings> kKeys = {{"browse.filterType", "browse.sort", "browse.preview",
                                                            "browse.previewVolume", "browse.loadTo", "browse.info",
                                                            "browse.previewMonitor"}};
constexpr std::array<float, kSettings> kDefaults = {{0, 0, 1, 50, 0, 0, 0}};
constexpr std::string_view kOffOnLabels[] = {"OFF", "ON"};
constexpr std::string_view kLoadToLabels[] = {"TRACK", "SLICES", "FOLDER \xE2\x86\x92 TRACKS"};
constexpr std::string_view kMonitorLabels[] = {"MASTER + HEADPHONES", "HEADPHONES"};

// Ordinary hits should stay at their original speed. For untagged loops use the same whole-file
// tempo estimate as SAMPLING, including when the player explicitly chooses LOAD TO SLICES.
bool syncOnLoad(const lib::LoadInfo& file, std::int64_t frames, bool toSlices)
{
    if (frames <= 0)
        return false;
    if (file.sidecarBpm >= 20.0 && file.sidecarBpm <= 300.0)
        return true;
    if (file.sidecarBars > 0 && std::isfinite(file.sidecarBars))
    {
        const double bpm = 240.0 * file.sidecarBars * base::kEngineRate / static_cast<double>(frames);
        if (bpm >= 20.0 && bpm <= 300.0)
            return true;
    }
    if (frames < base::kEngineRate / 5) // shorter than a beat even at 300 BPM
        return false;
    if (toSlices || (file.loopStart == 0 && file.loopEnd == frames))
        return true;
    const auto namedLoop = [](std::string name) {
        for (auto& c : name)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (std::size_t i = 0; i < name.size();)
        {
            const auto start = i;
            while (i < name.size() && name[i] >= 'a' && name[i] <= 'z')
                ++i;
            const auto word = std::string_view(name).substr(start, i - start);
            if (word == "loop" || word == "loops" || word == "bpm")
                return true;
            ++i;
        }
        return false;
    };
    return namedLoop(file.file.stem().string()) || namedLoop(file.file.parent_path().filename().string());
}

template <std::size_t N> int formatLabel(const std::string_view (&labels)[N], float v, char* buf, int n) noexcept
{
    const auto i = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(N) - 1));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(labels[i].size()),
                         labels[i].data());
}
int formatFilter(const void*, float v, char* buf, int n) noexcept { return formatLabel(gui::screens::kBrowseShort, v, buf, n); }
int formatSort(const void*, float v, char* buf, int n) noexcept { return formatLabel(base::kFileOrderLabels, v, buf, n); }
int formatOffOn(const void*, float v, char* buf, int n) noexcept { return formatLabel(kOffOnLabels, v, buf, n); }
int formatLoadTo(const void*, float v, char* buf, int n) noexcept { return formatLabel(kLoadToLabels, v, buf, n); }
int formatMonitor(const void*, float v, char* buf, int n) noexcept { return formatLabel(kMonitorLabels, v, buf, n); }
int formatInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%d", static_cast<int>(std::lround(v)));
}
gui::ColumnSpec column(std::string_view label, gui::ColumnSpec::Kind kind, float hi,
                       int (*format)(const void*, float, char*, int) noexcept)
{
    gui::ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = 0;
    c.maxValue = hi;
    c.format = format;
    return c;
}
const std::array<gui::ColumnSpec, kSettings> kColumns = {
    {column(gui::screens::kBrowseBy, gui::ColumnSpec::Kind::Enum, gui::screens::kLastFilter, &formatFilter),
     column("SORT", gui::ColumnSpec::Kind::Enum, static_cast<float>(base::FileOrder::Sequence), &formatSort),
     column("PREVIEW", gui::ColumnSpec::Kind::Bool, 1, &formatOffOn),
     column("PREVIEW VOLUME", gui::ColumnSpec::Kind::Integer, 127, &formatInt),
     column("LOAD TO", gui::ColumnSpec::Kind::Enum, 2, &formatLoadTo),
     column("INFO", gui::ColumnSpec::Kind::Integer, 0, &formatInt),
     column("PREVIEW MONITOR", gui::ColumnSpec::Kind::Enum, 1, &formatMonitor)}};

enum LoadTo : int
{
    kToTrack,
    kToSlices,
    kFolderToTracks
};

constexpr int kPickFrames = 3; // a screen that opens is there by then

struct Node : FileOrderKey
{
    std::string alias;
    fs::path file;
    std::vector<fs::path> older; // Entry::older
    int level = 0;
    bool open = false, message = false, removable = false, readable = true;
    bool instrument = false;
    float seconds = 0;
    FolderCounts::Cell count {};
};

struct BrowsePart : std::enable_shared_from_this<BrowsePart>
{
    explicit BrowsePart(Shared& s) : sh(s)
    {
        view.folderCount = [this](int i) -> std::string_view {
            if (! validRow(i) || host() == nullptr)
                return {};
            auto& node = nodes[static_cast<std::size_t>(i)];
            if (! node.folder)
                return {};
            if (node.count)
                return *node.count;
            const auto mode = node.alias == lib::kLibPrefix ? FolderCounts::View::LibraryRoot : FolderCounts::View::Browse;
            return counts.label(node.count, node.file, mode, host()->workers(), [weak = weak_from_this()] {
                if (const auto part = weak.lock(); part && part->sh.ctx.host != nullptr)
                    part->sh.ctx.host->requestRedraw();
            }, {}, node.older, files);
        };
        if (sh.ctx.settings != nullptr && host() != nullptr)
            for (const int k : {kPreview, kPreviewVolume, kPreviewMonitor}) // as saved: after a power-off too
                setting(k, static_cast<int>(std::lround(sh.ctx.settings->get(kKeys[static_cast<std::size_t>(k)], 0))));
    }
    Shared& sh;
    FolderCounts counts;
    lib::BrowseFiles files;
    std::vector<Node> nodes;
    std::vector<Row> rows;
    std::vector<gui::screens::BrowseRowInfo> info;
    gui::screens::BrowseView view;
    std::string freeSpace;
    int focus = -1;
    base::FileOrder sort = base::FileOrder::AToZ;
    int loadTo = kToTrack;
    // The load in flight: its row, scene and track (−1 = none).
    int loadingRow = -1, loadingScene = -1, loadingTrack = -1;
    int pendingLoads = 0;
    bool rowsDirty = true;
    std::string rowAssignment;
    // The file being chosen for a plug-in (sh.pick): what its rows, title and refusal say, and the screen's life.
    bool picking = false, pickShown = false;
    int pickWait = 0;
    std::string pickAssigned, pickTitle, pickOnly;

    // TrackSamples drops completions for superseded loads. Release the busy state
    // when the last copy of the callback goes away, including cancellation.
    struct LoadTicket
    {
        std::weak_ptr<BrowsePart> owner;
        ~LoadTicket()
        {
            if (auto part = owner.lock(); part && --part->pendingLoads == 0)
            {
                part->loadingRow = part->loadingScene = part->loadingTrack = -1;
                if (part->sh.ctx.host)
                    part->sh.ctx.host->requestRedraw();
            }
        }
    };
    std::array<float, kSettings> values = kDefaults;
    bool gainPending = false;
    bool monitorPending = false;
    std::string query, title;
    int filter = 0; // the last completed search, kept while a worker reads the next one

    struct TreeState
    {
        std::vector<std::string> open;
        std::string focus;
    };
    TreeState folderTree; // the folder tree while a search shows its hits
    // Keep the user's audio folder or text search separate from an instrument picker.
    struct AudioBrowser
    {
        std::vector<Node> nodes;
        TreeState tree;
        std::string query, title;
        int filter, focus;
        bool visited;
    };
    std::optional<AudioBrowser> audioBrowser;
    bool visited = false; // browse.open ran once: later entries resume the tree

    SampleHost* host() const noexcept { return sh.ctx.samples; }
    lib::SampleLibrary& library() const noexcept { return host()->library(); }
    bool validRow(int i) const noexcept { return i >= 0 && i < static_cast<int>(nodes.size()); }

    static Node nodeOf(const lib::Entry& e, int level)
    {
        Node n;
        n.name = e.name;
        n.alias = e.aliasPath;
        n.file = e.file;
        n.older = e.older;
        n.level = level;
        n.folder = e.folder;
        n.removable = e.removable;
        n.readable = e.readable;
        n.instrument = e.instrument;
        n.seconds = e.rate > 0 && e.frames > 0 ? static_cast<float>(static_cast<double>(e.frames) / e.rate) : 0.0f;
        return n;
    }

    bool before(const Node& a, const Node& b) const
    {
        if (const int order = a.compare(b, sort); order != 0)
            return order < 0;
        return a.alias < b.alias;
    }

    void orderListing(std::vector<Node>& entries) const
    {
        std::sort(entries.begin(), entries.end(), [this](const Node& a, const Node& b) { return before(a, b); });
    }

    // The list is flattened. Sort each group of siblings with its open subtrees attached, without
    // reading audio headers again, re-running a search or discarding a folder's count.
    void orderTree(std::vector<Node>& result, std::size_t begin, std::size_t end)
    {
        const int level = nodes[begin].level;
        using Range = std::pair<std::size_t, std::size_t>;
        std::vector<Range> children;
        for (auto i = begin; i < end;)
        {
            const auto start = i++;
            while (i < end && nodes[i].level > level)
                ++i;
            children.emplace_back(start, i);
        }
        if (level > 0) // location order is fixed
            std::sort(children.begin(), children.end(), [&](const Range& a, const Range& b) {
                return before(nodes[a.first], nodes[b.first]);
            });
        for (const auto& [i, next] : children)
        {
            result.push_back(std::move(nodes[i]));
            if (i + 1 < next)
                orderTree(result, i + 1, next);
        }
    }

    void reorder()
    {
        if (nodes.empty())
            return;
        rowsDirty = true;
        const auto selected = validRow(focus) ? nodes[static_cast<std::size_t>(focus)].alias : std::string();
        const auto loading = validRow(loadingRow) ? nodes[static_cast<std::size_t>(loadingRow)].alias : std::string();
        if (query.empty())
        {
            std::vector<Node> ordered;
            ordered.reserve(nodes.size());
            orderTree(ordered, 0, nodes.size());
            nodes.swap(ordered);
        }
        else if (! nodes.front().message)
            orderListing(nodes);
        loadingRow = loading.empty() ? -1 : find(loading);
        view.focusRow = selected.empty() ? std::max(0, focus) : find(selected);
        focus = view.focusRow;
        ++view.focusSerial;
    }

    static constexpr std::string_view favorites = "browse.favorites", recent = "browse.recent";

    void remember(const std::string& alias)
    {
        if (!sh.ctx.settings || alias.empty())
            return;
        auto list = sh.ctx.settings->list(recent);
        std::erase(list, alias);
        list.insert(list.begin(), alias);
        if (list.size() > 64)
            list.resize(64);
        sh.ctx.settings->setList(recent, list);
    }

    void updateBookmarks(const std::string& before, const std::string& after)
    {
        if (!sh.ctx.settings || before.empty() || before == after)
            return;
        for (auto key : {favorites, recent})
        {
            auto list = sh.ctx.settings->list(key);
            if (std::ranges::find(list, before) == list.end())
                continue;
            std::erase(list, after);
            std::ranges::replace(list, before, after);
            std::erase(list, std::string {});
            sh.ctx.settings->setList(key, list);
        }
        rowsDirty = true;
    }

    bool favorite(int row)
    {
        if (!sh.ctx.settings || !validRow(row))
            return false;
        const auto& n = nodes[static_cast<unsigned>(row)];
        if (n.folder || n.message || !n.readable || n.instrument)
            return false;
        auto list = sh.ctx.settings->list(favorites);
        const bool removed = std::erase(list, n.alias) != 0;
        if (!removed)
            list.push_back(n.alias);
        sh.ctx.settings->setList(favorites, list);
        sh.toast(removed ? "Removed from favorites" : "Added to favorites");
        rowsDirty = true;
        if (filter == 2)
            search(query, filter);
        return true;
    }

    void collection(int index, bool resuming = false)
    {
        if (index == 4 || index == 5)
        {
            const auto& settings = sh.project().settings;
            const int bpm = static_cast<int>(std::lround(settings.tempo));
            std::string text = "bpm:" + std::to_string(std::max(20, bpm - 3)) + "-" + std::to_string(std::min(400, bpm + 3));
            if (index == 5)
            {
                if (settings.masterKey <= 0 || settings.masterKey > params::masterKey::kLast)
                {
                    sh.toast("Set the project master key first");
                    if (resuming)
                        setting(kFilterType, 0);
                    return;
                }
                const auto label = params::masterKey::kLabels[static_cast<unsigned>(settings.masterKey)];
                text += " key:" + std::string(label.substr(label.rfind(' ') + 1));
            }
            if (resuming && text == query)
            {
                view.focusRow = std::max(0, focus);
                ++view.focusSerial;
                return;
            }
            search(text, index, resuming && validRow(focus) ? nodes[static_cast<std::size_t>(focus)].alias : "");
            return;
        }
        constexpr const char* labels[] = {"", "", "@favorites", "@recent", "", "", "kind:drums",
                                          "kind:bass", "kind:loop", "kind:vocal"};
        if (index >= 2 && index < static_cast<int>(std::size(labels)))
            search(labels[index], index);
    }

    struct Scan
    {
        lib::BrowseFiles files;
        std::vector<lib::Location> locations;
        std::map<std::string, std::vector<Node>> listings;
        std::stop_source stop;
        gui::Progress* popup = nullptr; // message thread only
        bool failed = false;

        void collection(const std::string& name, const std::vector<std::string>& aliases)
        {
            // Read each folder once. Retain only bookmarked files, in saved order, across volumes.
            std::map<std::string_view, std::vector<std::string_view>> folders;
            std::map<std::string_view, std::size_t> order;
            for (const std::string_view alias : aliases)
            {
                const auto slash = alias.rfind('/');
                if (slash != alias.npos && slash && order.emplace(alias, order.size()).second)
                    folders[alias.substr(0, slash)].push_back(alias.substr(slash + 1));
            }
            auto& items = listings[name];
            for (auto& [parent, names] : folders)
            {
                if (stop.stop_requested())
                    return;
                std::ranges::sort(names);
                const auto entries = lib::SampleLibrary::listIn(locations, parent, lib::SortOrder::AToZ,
                                                                stop.get_token(), files, names);
                for (const auto& entry : entries)
                {
                    if (stop.stop_requested())
                        return;
                    if (entry.folder || !order.contains(entry.aliasPath))
                        continue;
                    auto& node = items.emplace_back(nodeOf(entry, 0));
                    node.prepare(node.file);
                }
            }
            if (name == "@recent")
                std::sort(items.begin(), items.end(), [&](const Node& a, const Node& b) {
                    return order.at(a.alias) < order.at(b.alias);
                });
        }

        void read(const std::string& alias, bool search = false)
        {
            if (stop.stop_requested() || listings.contains(alias))
                return;
            const auto entries = search ?
                lib::SampleLibrary::searchIn(locations, alias, lib::SampleLibrary::kMaxSearchResults, stop.get_token(), files) :
                lib::SampleLibrary::listIn(locations, alias, lib::SortOrder::AToZ, stop.get_token(), files);
            auto& result = listings[alias];
            result.reserve(entries.size());
            for (const auto& entry : entries)
            {
                if (stop.stop_requested())
                    return;
                auto& n = result.emplace_back(nodeOf(entry, 0));
                n.prepare(n.file);
            }
        }
    };
    std::shared_ptr<Scan> active;

    void cancelScan()
    {
        if (! active)
            return;
        active->stop.request_stop();
        if (active->popup)
            active->popup->done();
        active.reset();
        values[kFilterType] = static_cast<float>(filter);
    }

    template<class Read, class Apply>
    void scan(std::string label, std::string detail, Read read, Apply apply)
    {
        cancelScan();
        const auto locations = library().locations();
        auto task = std::make_shared<Scan>();
        active = task;
        task->files = files;
        task->locations.assign(locations.begin(), locations.end());
        auto work = [task, read = std::move(read)] {
            try
            {
                read(*task);
            }
            catch (...)
            {
                task->failed = true;
            }
        };
        auto complete = [weak = weak_from_this(), task, generation = sh.bus().generation(), apply = std::move(apply)] {
            const auto self = weak.lock();
            if (! self || self->active != task)
                return;
            self->cancelScan();
            auto* ui = self->sh.ctx.host;
            if (ui)
                ui->requestRedraw();
            const auto current = self->library().locations();
            if (self->sh.bus().generation() != generation)
                return;
            if (task->failed || ! std::ranges::equal(task->locations, current, [](const auto& a, const auto& b) {
                    return a.alias == b.alias && a.root == b.root && a.readOnly == b.readOnly;
                }))
            {
                if (ui)
                    ui->showToast("Could not read the library. Check storage and try again.");
                return;
            }
            const auto loading = self->validRow(self->loadingRow) ?
                self->nodes[static_cast<std::size_t>(self->loadingRow)].alias : std::string {};
            apply(*task);
            self->loadingRow = loading.empty() ? -1 : self->find(loading);
        };
        if (! sh.ctx.host) // command-only use without a frame loop
        {
            work();
            return complete();
        }
        if (! host()->workers().threads())
        {
            cancelScan();
            return sh.ctx.host->showToast("No library worker available");
        }
        task->popup = sh.ctx.host->showProgress({std::move(label), std::move(detail), true,
            [weak = weak_from_this(), task] {
                task->popup = nullptr;
                if (auto self = weak.lock(); self && self->active == task)
                    self->cancelScan();
            }});
        if (task->popup)
            task->popup->setIndeterminate();
        host()->workers().run(std::move(work), std::move(complete));
    }

    void search(std::string text, int index = 1, std::string selected = {})
    {
        const bool saved = index == 2 || index == 3;
        std::vector<std::string> aliases;
        if (saved && sh.ctx.settings)
            aliases = sh.ctx.settings->list(index == 2 ? favorites : recent);
        scan("SEARCHING", index == 1 ? text : std::string(gui::screens::kBrowseFilters[index]), [text, saved, savedAliases = std::move(aliases)](Scan& task) {
            if (saved)
                task.collection(text, savedAliases);
            else
                task.read(text, true);
        },
             [this, text, selected, index](Scan& task) {
            if (query.empty())
                folderTree = treeState();
            rowsDirty = true;
            query = text;
            filter = index;
            values[kFilterType] = static_cast<float>(filter);
            nodes = std::move(task.listings[text]);
            if (filter != 3 && (filter == 2 || sort != base::FileOrder::AToZ))
                orderListing(nodes);
            if (nodes.empty())
            {
                Node none;
                none.name = "No samples match \"" + query + "\"";
                none.message = true;
                nodes.push_back(std::move(none));
            }
            if (filter == 1)
                title = std::string(gui::screens::kBrowseSearch) + ": \"" + query + "\"";
            else
            {
                title = gui::screens::kBrowseFilters[filter];
                if (nodes.front().message)
                    nodes.front().name = filter == 2 ? "Use SAMPLE ACTIONS to add favorites" :
                                         filter == 3 ? "No recent samples available" : "No matching samples";
            }
            view.focusRow = selected.empty() ? 0 : std::max(0, find(selected));
            focusRow(view.focusRow);
            ++view.focusSerial;
        });
    }

    void roots()
    {
        rowsDirty = true;
        nodes.clear();
        spaceRoot.clear();
        for (const auto& e : library().listNow("", lib::SortOrder::AToZ))
            nodes.push_back(nodeOf(e, 0));
        focus = -1;
    }

    void expand(int i)
    {
        const auto& n = nodes[static_cast<std::size_t>(i)];
        if (! n.folder || n.open)
            return;
        const auto alias = n.alias;
        scan("READING FOLDER", n.name, [alias](Scan& task) { task.read(alias); },
             [this, alias](Scan& task) { insertChildren(find(alias), task); });
    }

    void insertChildren(int i, Scan& task)
    {
        if (! validRow(i) || ! nodes[static_cast<std::size_t>(i)].folder || nodes[static_cast<std::size_t>(i)].open)
            return;
        auto& n = nodes[static_cast<std::size_t>(i)];
        rowsDirty = true;
        n.open = true;
        auto& children = task.listings[n.alias];
        for (auto& child : children)
            child.level = n.level + 1;
        if (sort != base::FileOrder::AToZ || n.alias == lib::kLibPrefix)
            orderListing(children);
        n.count = std::make_shared<std::string>(std::to_string(children.size()));
        if (children.empty())
        {
            Node empty;
            empty.name = "Empty";
            empty.level = n.level + 1;
            empty.message = true;
            children.push_back(std::move(empty));
        }
        nodes.insert(nodes.begin() + i + 1, std::make_move_iterator(children.begin()),
                     std::make_move_iterator(children.end()));
    }

    void collapse(int i)
    {
        if (! validRow(i))
            return;
        auto& n = nodes[static_cast<std::size_t>(i)];
        rowsDirty = true;
        n.open = false;
        auto end = nodes.begin() + i + 1;
        while (end != nodes.end() && end->level > n.level)
            ++end;
        if (loadingRow > i)
        {
            const auto removed = static_cast<int>(end - (nodes.begin() + i + 1));
            loadingRow = loadingRow <= i + removed ? -1 : loadingRow - removed;
        }
        nodes.erase(nodes.begin() + i + 1, end);
    }

    TreeState treeState() const
    {
        TreeState t;
        for (const auto& n : nodes)
            if (n.folder && n.open)
                t.open.push_back(n.alias);
        if (validRow(focus))
            t.focus = nodes[static_cast<std::size_t>(focus)].alias;
        return t;
    }

    // The roots listed afresh, `t`'s folders reopened where they still exist; the focus on its row, else on `fallback`
    // (clamped). The screen is asked to focus it.
    void restore(TreeState t, int fallback = 0, std::string path = {})
    {
        // Resolve the assigned path first. Only read the previous tree if that sample has gone.
        auto state = std::make_shared<TreeState>(std::move(t));
        scan("READING LIBRARY", {}, [state, path](Scan& task) {
            if (! path.empty())
            {
                std::vector<std::string> parents;
                for (auto at = path.find('/'); at != std::string::npos; at = path.find('/', at + 1))
                {
                    auto alias = path.substr(0, at);
                    task.read(alias);
                    parents.push_back(std::move(alias));
                    const auto next = path.substr(0, path.find('/', at + 1));
                    if (task.stop.stop_requested())
                        return;
                    const auto& children = task.listings.at(parents.back());
                    if (std::ranges::none_of(children, [&](const Node& n) { return n.alias == next; }))
                        break;
                    if (next == path)
                    {
                        *state = {std::move(parents), path};
                        return;
                    }
                }
            }
            for (const auto& alias : state->open)
                task.read(alias);
        }, [this, state, fallback](Scan& task) {
            filter = 0;
            query.clear();
            title.clear();
            values[kFilterType] = 0;
            roots();
            for (const auto& alias : state->open)
                insertChildren(find(alias), task);
            int f = state->focus.empty() ? -1 : find(state->focus);
            if (f < 0)
                f = std::clamp(fallback, 0, std::max(0, static_cast<int>(nodes.size()) - 1));
            view.focusRow = f;
            ++view.focusSerial;
            focusRow(f);
        });
    }

    // browse.resume, every entry to BROWSE: opens at the track's sample (its folder open, the file focused), else the
    // tree as it was last left (the last folder browsed, this run), else the roots. SEARCH keeps its hits and focus,
    // except when choosing for a plug-in: that starts at the plug-in's file.
    void resume(int track)
    {
        if (picking && ! query.empty())
            return restore(folderTree, 0, assignedRow(sh.scene(), track & (base::kTracks - 1)));
        if (filter == 4 || filter == 5)
            return collection(filter, true); // a project tempo or master key may have changed
        if (filter == 2 || filter == 3)
            return search(query, filter, validRow(focus) ? nodes[static_cast<std::size_t>(focus)].alias : "");
        if (! query.empty())
        {
            view.focusRow = std::max(0, focus);
            ++view.focusSerial;
            return;
        }
        open(track, true);
    }

    int find(std::string_view alias) const noexcept
    {
        for (std::size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].alias == alias)
                return static_cast<int>(i);
        return -1;
    }

    // The track's assigned file, as an alias path ("" = none); while choosing for a plug-in, the plug-in's file. One that
    // a SAVE has copied into the project is the file it was loaded from here, among the others of its folder.
    std::string assignedPath(int scene, int track) const
    {
        if (picking)
            return pickAssigned;
        const auto& p = sh.project();
        const auto& t = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto& id = t.type == model::TrackType::Deck ? t.deck.song : t.playback.sample;
        if (id.empty())
            return {};
        const auto* ref = p.sample(id);
        if (ref == nullptr)
            return {};
        const auto* from = sh.bus().adoptedFrom(*ref);
        return from != nullptr ? *from : ref->path;
    }

    // Only resolve the alias here. The worker walking its parent folders checks whether it still exists.
    std::string assignedRow(int scene, int track) const
    {
        const std::string model = assignedPath(scene, track);
        if (model.empty() || picking)
            return model;
        auto sampleRoots = library().roots();
        sampleRoots.bundle = host()->tracks().roots().bundle;
        const auto file = lib::resolveSamplePath(model, sampleRoots);
        if (! file)
            return {};
        return library().aliasPathOf(*file).value_or(std::string {});
    }

    void open(int track, bool entering = false)
    {
        auto path = assignedRow(sh.scene(), track & (base::kTracks - 1));
        // Beside a sample in the project's own folder are only the project's others: the last folder has more to try.
        if (entering && visited && ! picking &&
            assignedPath(sh.scene(), track & (base::kTracks - 1)).starts_with(lib::kBundlePrefix))
            path.clear();
        auto left = visited ? treeState() : TreeState {};
        if (! visited && ! files.audio && path.empty())
            left.open = {std::string(lib::kLibPrefix), std::string(lib::kLibPrefix) + "/Samples"};
        visited = true;
        if (path.empty() && left.open.empty())
        {
            cancelScan();
            roots(); // synthetic location rows, no file access
            view.focusRow = left.focus.empty() ? 0 : std::max(0, find(left.focus));
            ++view.focusSerial;
            focusRow(view.focusRow);
            return;
        }
        restore(std::move(left), focus, path);
    }

    fs::path spaceRoot;
    void focusRow(int i)
    {
        focus = i;
        const auto alias = validRow(i) ? std::string_view(nodes[static_cast<std::size_t>(i)].alias) : std::string_view {};
        const auto* loc = library().findLocation(alias.substr(0, alias.find('/')));
        const fs::path root = loc ? loc->root : fs::path {};
        if (! root.empty() && root == spaceRoot)
            return;
        spaceRoot = root;
        freeSpace.clear();
        if (root.empty() || ! host()->workers().threads())
            return;
        auto space = std::make_shared<std::string>();
        host()->workers().run([root, space] {
            std::error_code ec;
            const auto available = fs::space(root, ec).available;
            if (ec)
                return;
            char buf[32];
            const double gb = static_cast<double>(available) / (1024.0 * 1024.0 * 1024.0);
            if (gb >= 1.0)
                std::snprintf(buf, sizeof buf, "%.1f GB FREE", gb);
            else
                std::snprintf(buf, sizeof buf, "%d MB FREE", static_cast<int>(gb * 1024.0));
            *space = buf;
        }, [weak = weak_from_this(), root, space] {
            if (auto self = weak.lock(); self && self->spaceRoot == root)
            {
                self->freeSpace = std::move(*space);
                if (self->sh.ctx.host)
                    self->sh.ctx.host->requestRedraw();
            }
        });
    }

    void preview(int i)
    {
        auto& pv = host()->preview();
        if (! validRow(i) || nodes[static_cast<std::size_t>(i)].folder || nodes[static_cast<std::size_t>(i)].message ||
            nodes[static_cast<std::size_t>(i)].instrument)
        {
            pv.stop();
            pv.focus({});
            return;
        }
        pv.focus(nodes[static_cast<std::size_t>(i)].file);
    }

    // A project install can fill the control queue at startup. Keep only the latest
    // requested values and retry rejected controls on the UI thread.
    void postPreviewControls()
    {
        if ((! gainPending && ! monitorPending) || ! sh.ctx.engine)
            return;
        auto& bridge = sh.ctx.engine->bridge();
        if (gainPending && bridge.roomForControl())
            gainPending = ! bridge.control(engine::bridge::ControlId::PreviewGain,
                                           std::clamp(values[kPreviewVolume], 0.0f, 127.0f) / 127.0f);
        if (monitorPending && bridge.roomForControl())
            monitorPending = ! bridge.control(engine::bridge::ControlId::PreviewPhones, 0.0f,
                                              values[kPreviewMonitor] != 0.0f);
    }

    void setting(int k, int v)
    {
        if (k == kSort && filter == 3)
            return; // RECENT always follows load order
        if (k > kFilterType && k < kSettings)
            values[static_cast<std::size_t>(k)] = static_cast<float>(v);
        switch (k)
        {
        case kFilterType:
            if (v == 0 && filter != 0) // back to FOLDERS: the tree again
            {
                restore(folderTree);
            }
            break;
        case kSort:
            values[kSort] = static_cast<float>(base::fileOrder(v));
            if (sort != base::fileOrder(v))
            {
                sort = base::fileOrder(v);
                reorder();
            }
            break;
        case kPreview:
            host()->preview().setEnabled(v != 0);
            if (sh.ctx.settings != nullptr)
                sh.ctx.settings->set("browse.preview", 0, static_cast<float>(v != 0));
            break;
        case kPreviewVolume:
            gainPending = true;
            postPreviewControls();
            if (sh.ctx.settings != nullptr)
                sh.ctx.settings->set("browse.previewVolume", 0, static_cast<float>(v));
            break;
        case kPreviewMonitor: // FILES' preview too: the engine's one preview voice
            monitorPending = true;
            postPreviewControls();
            if (sh.ctx.settings != nullptr)
                sh.ctx.settings->set("browse.previewMonitor", 0, static_cast<float>(v != 0));
            break;
        case kLoadTo:
            loadTo = std::clamp(v, 0, 2);
            break;
        default:
            break;
        }
    }

    void fail(const std::string& name, const std::string& why) const
    {
        if (sh.ctx.host == nullptr)
            return;
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Error;
        m.title = "Can't load";
        m.lines = {name, why};
        m.buttons = {{"OK", gui::ButtonStyle::Primary}};
        sh.ctx.host->showMessage(std::move(m));
    }

    // One file onto one track: decode on the workers, then the model edit (undoable).
    void loadOne(int scene, int track, const fs::path& file, bool slices)
    {
        auto& tracks = host()->tracks();
        auto roots = library().roots();
        roots.bundle = tracks.roots().bundle;
        tracks.setRoots(std::move(roots));
        auto ticket = std::make_shared<LoadTicket>();
        ticket->owner = weak_from_this();
        ++pendingLoads;
        tracks.loadFile(base::SceneIndex {scene}, base::TrackIndex {track}, file, base::kEngineRate,
                        [ticket, slices, name = file.filename().string(), generation = sh.bus().generation()](
                            base::SceneIndex s, base::TrackIndex t, base::Result<lib::SampleHandle> r,
                            const lib::LoadInfo& loaded) {
                            auto part = ticket->owner.lock();
                            if (! part || part->sh.bus().generation() != generation)
                                return;
                            if (! r)
                            {
                                part->fail(name, r.error().message);
                                return;
                            }
                            domain::SampleLoad load;
                            load.ref = part->host()->tracks().refFor(loaded.file, loaded, &part->sh.project());
                            load.frames = r.value() ? r.value()->frames : 0;
                            load.loopStart = loaded.loopStart;
                            const auto& current = part->sh.project().scenes[static_cast<std::size_t>(s.value())]
                                                      .tracks[static_cast<std::size_t>(t.value())].playback;
                            // Cuts belong to the audio. A normal reload of the same content keeps manual edits.
                            const bool changed = current.sample != load.ref.id;
                            load.resetSlices = changed || slices;
                            if ((changed || slices) && current.stretch == model::StretchMode::Off &&
                                syncOnLoad(loaded, load.frames, slices))
                                load.stretch = model::StretchMode::MasterTempo;
                            domain::assignSample(part->sh.bus(), s.value(), t.value(), load);
                            if (auto alias = part->library().aliasPathOf(loaded.file))
                                part->remember(*alias);
                        });
    }

    // ---- choosing a file for a plug-in ----
    void showPick(bool shown)
    {
        pickShown = shown;
        if (! shown)
            sh.endPick();
        refreshPick();
    }
    void selectFiles()
    {
        lib::BrowseFiles next;
        if (picking)
        {
            for (const auto& type : sh.pick->types)
            {
                next.sf2 |= type == "sf2";
                next.sfz |= type == "sfz";
            }
            if (next.sf2 || next.sfz)
                next.audio = std::ranges::any_of(sh.pick->types, [](const auto& type) {
                    return type != "sf2" && type != "sfz";
                });
        }
        if (next.sf2 || next.sfz)
        {
            cancelScan();
            audioBrowser.emplace(AudioBrowser {std::move(nodes), std::move(folderTree), std::move(query),
                                                std::move(title), filter, focus, visited});
            nodes.clear();
            filter = 0;
            query.clear();
            title.clear();
            focus = -1;
            visited = false;
        }
        else if (audioBrowser)
        {
            cancelScan();
            nodes = std::move(audioBrowser->nodes);
            folderTree = std::move(audioBrowser->tree);
            query = std::move(audioBrowser->query);
            title = std::move(audioBrowser->title);
            filter = audioBrowser->filter;
            focus = audioBrowser->focus;
            visited = audioBrowser->visited;
            audioBrowser.reset();
        }
        files = next;
        values[kFilterType] = static_cast<float>(filter);
    }

    // The rows, title and assigned mark follow sh.pick.
    void refreshPick()
    {
        const bool now = sh.pick.has_value() && pickShown;
        if (now != picking)
        {
            picking = now;
            selectFiles();
            rowsDirty = true;
            pickTitle.clear();
            pickOnly.clear();
            if (picking)
            {
                assignPick(sh.pick->current);
                if (! sh.pick->label.empty())
                    pickTitle = "LOAD TO " + upper(sh.pick->label);
                for (const auto& type : sh.pick->types)
                    pickOnly += (pickOnly.empty() ? "" : ", ") + upper(type);
                if (! pickOnly.empty())
                    pickOnly = "Only " + pickOnly + " files load here";
            }
        }
    }
    // Each frame: a choice whose screen never opened ends, and one that ended takes its screen along.
    void followPick()
    {
        refreshPick();
        if (! sh.pick || pickShown)
            pickWait = 0;
        else if (++pickWait > kPickFrames)
            sh.endPick();
        if (! sh.pick && pickShown && sh.ctx.host != nullptr && sh.ctx.host->current().id == "plugin.browse")
            sh.ctx.host->open("track.plugin");
    }
    void assignPick(const fs::path& file)
    {
        sh.pick->current = file;
        pickAssigned = file.empty() || host() == nullptr ? std::string {} : library().aliasPathOf(file).value_or("");
    }
    static std::string upper(std::string text)
    {
        for (auto& c : text)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return text;
    }
    bool takes(const Node& n) const
    {
        if (! picking || ! sh.pick || sh.pick->types.empty())
            return true;
        const auto type = upper(n.file.extension().string());
        return std::ranges::any_of(sh.pick->types, [&](const auto& t) { return type == "." + upper(t); });
    }
    bool loadPick(int row)
    {
        if (! picking || ! sh.pick || ! validRow(row))
            return false;
        const auto& n = nodes[static_cast<std::size_t>(row)];
        if (n.folder || n.message || ! n.readable || ! takes(n))
            return false;
        host()->preview().stop();
        const auto file = n.file;
        std::string why;
        if (sh.pick->load(file, why))
            assignPick(file);
        else
            fail(file.filename().string(), why.empty() ? "The plug-in cannot use this file." : why);
        return true;
    }

    bool load(int track, int row, int to)
    {
        if (picking || ! validRow(row))
            return false;
        const auto& n = nodes[static_cast<std::size_t>(row)];
        if (n.folder || n.message || ! n.readable)
            return false;
        const int scene = sh.scene(), t0 = track & (base::kTracks - 1);
        host()->preview().stop(); // loading silences the preview (PreviewService)
        if (sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t0)].type ==
            model::TrackType::Deck) // one song, whatever LOAD TO says
        {
            if (sh.ctx.decks == nullptr)
                return false;
            sh.ctx.decks->load(scene, t0, n.file,
                               [owner = weak_from_this(), name = n.file.filename().string()](const base::Error& why) {
                                   if (const auto part = owner.lock())
                                       part->fail(name, why.message);
                               });
            return true;
        }
        loadingRow = row;
        loadingScene = scene;
        loadingTrack = t0;
        if (to != kFolderToTracks)
        {
            loadOne(scene, t0, n.file, to == kToSlices);
            return true;
        }
        // FOLDER → TRACKS: the row's folder's loadable files onto this track and the ones after it.
        int first = row;
        while (first > 0 && nodes[static_cast<std::size_t>(first - 1)].level >= n.level)
            --first;
        int t = t0;
        for (int i = first; i < static_cast<int>(nodes.size()) && t < base::kTracks; ++i)
        {
            const auto& m = nodes[static_cast<std::size_t>(i)];
            if (m.level < n.level)
                break;
            if (m.level == n.level && ! m.folder && ! m.message && m.readable &&
                (query.empty() || m.file.parent_path() == n.file.parent_path()))
                loadOne(scene, t++, m.file, false);
        }
        return true;
    }

    bool rename(int row)
    {
        if (! validRow(row) || pendingLoads != 0 || ! sh.ctx.nameSample)
            return false;
        const auto& node = nodes[static_cast<std::size_t>(row)];
        if (node.folder || node.message || node.instrument)
            return false;
        host()->preview().stop();
        return sh.ctx.nameSample({node.file, false, {}, {}});
    }

    void moved(const fs::path& source, const fs::path& target)
    {
        if (std::string why; picking && sh.pick && sh.pick->current == source && sh.pick->load(target, why))
            assignPick(target);
        const auto alias = library().aliasPathOf(target);
        for (auto& node : nodes)
            if (! node.folder && node.file == source)
            {
                updateBookmarks(node.alias, alias.value_or(""));
                if (! query.empty())
                {
                    search(query, filter, alias.value_or(""));
                }
                else if (alias && source.parent_path() == target.parent_path())
                {
                    node.file = target;
                    node.alias = *alias;
                    node.name = target.filename().string();
                    // Renaming a file in place preserves its modification time.
                    reorder();
                }
                else
                    restore(treeState(), focus);
                return;
            }
    }

    bool trash(int row)
    {
        if (! validRow(row) || pendingLoads != 0 || ! sh.ctx.trashSample)
            return false;
        const auto& node = nodes[static_cast<std::size_t>(row)];
        if (node.folder || node.message || node.instrument)
            return false;
        const auto file = node.file;
        host()->preview().stop();
        if (picking && sh.pick && sh.pick->current == file)
        {
            sh.toast("The plug-in uses this file");
            return false;
        }
        return sh.ctx.trashSample(file, [weak = weak_from_this(), file, alias = node.alias] {
            if (auto part = weak.lock())
            {
                part->updateBookmarks(alias, {});
                if (! part->query.empty())
                    part->search(part->query, part->filter);
                else
                {
                    part->rowsDirty = true;
                    std::erase_if(part->nodes, [&file](const Node& item) { return ! item.folder && item.file == file; });
                    for (auto& folder : part->nodes)
                        if (folder.folder && folder.file == file.parent_path())
                            folder.count.reset();
                    part->focusRow(-1);
                    part->view.focusRow = -1;
                    ++part->view.focusSerial;
                }
            }
        });
    }

    bool chop(int row)
    {
        if (! validRow(row) || ! sh.ctx.openChop)
            return false;
        const auto& node = nodes[static_cast<std::size_t>(row)];
        if (node.folder || node.message || node.instrument || ! node.readable)
            return false;
        host()->preview().stop();
        return sh.ctx.openChop(node.file);
    }

    void rebuildRows(const std::string& assigned)
    {
        auto stars = sh.ctx.settings ? sh.ctx.settings->list(favorites) : std::vector<std::string> {};
        std::ranges::sort(stars);
        rows.resize(nodes.size());
        info.resize(nodes.size());
        for (std::size_t i = 0; i < nodes.size(); ++i)
        {
            const auto& n = nodes[i];
            auto& r = rows[i];
            r = {};
            r.level = n.level;
            r.kind = n.message ? Row::Kind::Message
                     : n.folder ? (n.open ? Row::Kind::OpenFolder : Row::Kind::ClosedFolder)
                                : Row::Kind::File;
            r.name = n.name;
            if (! query.empty() && ! n.message)
                r.value = std::string_view(n.alias).substr(0, n.alias.rfind('/'));
            const bool internal = n.alias.starts_with(kInternalAlias); // the unit's disk: not a USB volume
            r.usb = n.removable && ! internal;
            // The tree root's locations carry v1's badge: "Samples [INTERNAL]", "Samples [USB]" (addendum p.80).
            if (n.level == 0 && n.folder && ! n.message)
                r.badge = internal ? std::string_view("INTERNAL") : n.removable ? std::string_view("USB") : std::string_view {};
            if (!n.folder && std::ranges::binary_search(stars, n.alias))
                r.badge = "FAV";
            r.assigned = ! n.folder && ! assigned.empty() && n.alias == assigned;
            const bool file = ! n.folder && ! n.message;
            const bool otherType = file && ! takes(n);
            r.disabled = ! n.readable || otherType;
            info[i] = {file && ! r.disabled, n.seconds, otherType, n.instrument};
        }
        view.rows = rows;
        view.info = info;
        rowAssignment = assigned;
        rowsDirty = false;
    }

    const gui::screens::BrowseView* fill()
    {
        if (host() == nullptr)
            return nullptr;
        if (nodes.empty())
            roots();
        const auto assigned = assignedPath(sh.scene(), sh.track());
        if (rowsDirty || assigned != rowAssignment)
            rebuildRows(assigned);
        view.title = picking && title.empty() ? pickTitle : title;
        view.onlyTypes = pickOnly;
        view.instrumentsOnly = ! files.audio;
        view.freeSpace = freeSpace;
        view.assignedEmpty = assigned.empty();
        view.canRename = static_cast<bool>(sh.ctx.nameSample) && pendingLoads == 0;
        view.canTrash = static_cast<bool>(sh.ctx.trashSample) && pendingLoads == 0;
        const auto& pv = host()->preview();
        view.previewing = pv.enabled() && validRow(focus) && ! pv.playing().empty() &&
                          pv.playing() == nodes[static_cast<std::size_t>(focus)].file;
        view.loading = -1;
        view.loadingRow = -1;
        if (loadingTrack >= 0)
        {
            view.loading = host()->tracks().progress(base::SceneIndex {loadingScene}, base::TrackIndex {loadingTrack});
            view.loadingRow = loadingRow;
        }
        return &view;
    }
};
} // namespace

namespace
{
// The browse.* preferences as a parameter layer (project scope; the values live in the part).
class BrowseKeys final : public gui::ParamSource
{
public:
    explicit BrowseKeys(BrowsePart& p) noexcept : part_(p) {}
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        const int k = index(key);
        return k < 0 ? nullptr : &kColumns[static_cast<std::size_t>(k)];
    }
    float get(std::string_view key, std::uint16_t) const override
    {
        const int k = index(key);
        return k < 0 ? 0.0f : part_.values[static_cast<std::size_t>(k)];
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        const int k = index(key);
        if (k >= 0 && k != kInfo && part_.host() != nullptr)
            part_.setting(k, static_cast<int>(std::lround(kColumns[static_cast<std::size_t>(k)].clamp(value))));
    }

private:
    static int index(std::string_view key) noexcept
    {
        for (int k = 0; k < kSettings; ++k)
            if (kKeys[static_cast<std::size_t>(k)] == key)
                return k;
        return -1;
    }
    BrowsePart& part_;
};

struct BrowseHolder
{
    explicit BrowseHolder(Shared& sh) : part(std::make_shared<BrowsePart>(sh)), keys(*part) {}
    std::shared_ptr<BrowsePart> part;
    BrowseKeys keys;
};
} // namespace

void registerBrowse(UiRouter& r, Shared& sh)
{
    // The layer must outlive the router: the holder is kept alive by the router's own handlers.
    auto holder = std::make_shared<BrowseHolder>(sh);
    r.addValues(&holder->keys);
    auto part = holder->part;
    sh.ctx.sampleMoved = [weak = std::weak_ptr<BrowsePart>(part)](const auto& from, const auto& to) {
        if (auto browse = weak.lock(); browse && browse->host())
            browse->moved(from, to);
    };
    r.addFrame([holder](double) {
        holder->part->postPreviewControls();
        holder->part->followPick();
    });
    r.addView("browse", [part] { return static_cast<const void*>(part->fill()); });
    auto on = [&r, part](std::string_view id, auto fn) {
        r.addCommand(id, [part, fn](const gui::UiCommand& c) {
            if (part->host() == nullptr)
                return false; // no library: the screen shows "Library not available"
            return fn(*part, c);
        });
    };
    on("browse.resume",
       [](BrowsePart& p, const gui::UiCommand& c)
       {
           p.resume(c.a);
           return true;
       });
    on("browse.open", [](BrowsePart& p, const gui::UiCommand& c) {
        p.open(c.a);
        return true;
    });
    on("browse.focus", [](BrowsePart& p, const gui::UiCommand& c) {
        p.focusRow(c.a);
        return true;
    });
    on("browse.preview", [](BrowsePart& p, const gui::UiCommand& c) {
        p.preview(c.a);
        return true;
    });
    on("browse.toggle", [](BrowsePart& p, const gui::UiCommand& c) {
        if (! p.validRow(c.a))
            return false;
        if (p.nodes[static_cast<std::size_t>(c.a)].open)
            p.collapse(c.a);
        else
            p.expand(c.a);
        return true;
    });
    on("browse.load", [](BrowsePart& p, const gui::UiCommand& c) { return p.load(c.a, c.b, c.c); });
    on("browse.pick", [](BrowsePart& p, const gui::UiCommand& c) {
        p.showPick(c.a != 0);
        return true;
    });
    on("browse.loadPick", [](BrowsePart& p, const gui::UiCommand& c) { return p.loadPick(c.a); });
    on("browse.rename", [](BrowsePart& p, const gui::UiCommand& c) { return p.rename(c.a); });
    on("browse.trash", [](BrowsePart& p, const gui::UiCommand& c) { return p.trash(c.a); });
    on("browse.chop", [](BrowsePart& p, const gui::UiCommand& c) { return p.chop(c.a); });
    on("browse.unload", [](BrowsePart& p, const gui::UiCommand& c) {
        return domain::unloadSample(p.sh.bus(), p.sh.scene(), c.a & (base::kTracks - 1));
    });
    on("browse.favorite", [](BrowsePart& p, const gui::UiCommand& c) { return p.favorite(c.a); });
    on("browse.collection", [](BrowsePart& p, const gui::UiCommand& c) {
        p.collection(c.a);
        return true;
    });
    on("browse.setting", [](BrowsePart& p, const gui::UiCommand& c) {
        p.setting(c.a, c.b);
        return true;
    });
    // The search dialog's GO: the text is the id's tail ("browse.search.kick"); empty = back to FOLDERS.
    on("browse.search.", [](BrowsePart& p, const gui::UiCommand& c) {
        const auto text = c.id.substr(std::string_view("browse.search.").size());
        if (text.empty())
        {
            p.setting(kFilterType, 0);
            return true;
        }
        p.search(std::string(text));
        return true;
    });
}
} // namespace app::track
