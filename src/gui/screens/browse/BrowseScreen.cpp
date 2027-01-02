// BROWSE (07-ui-design/screens/browse.md; UI-310…315, UI-346, UID-675…686; v1 ui/screens/browse). Template
// rail+content with the compact five-item rail, context bar trackContext. ListTable tree of the library's locations
// (virtualised, 9 rows); push on a folder expands / collapses, push on a file loads it onto the selected track (inline
// progress, never blocking, UID-686); SHIFT + turn jumps folder to folder, a screenful of them at a time where they
// follow each other (LIB-017, gui/core/FastScroll.h); PREVIEW on plays the focused file (UI-313); the assigned file is
// accent with ✓; USB marks removable files; UNLOAD acts at once with a toast, undoable (UID-683). BROWSE BY › SEARCH
// opens the search dialog. The BACK key goes up a folder (closes the focused row's folder, or the open folder under
// the focus; a search goes back to FOLDERS) and leaves the screen only from the closed roots; the context bar's BACK
// button leaves to the TRACK MENU at once.
// The compact rail is the shell's; every item runs this screen's action (RailOwner: BROWSE BY list, PREVIEW,
// SETTING popup, ASSIGNED SAMPLE, UNLOAD) and its state (value, on, disabled).
// The same body is "plugin.browse": the selected track's plug-in asked for a file (org.sixteen.sample-menu/1). A push
// loads the file into the plug-in, LOAD TO and UNLOAD TRACK are gone, pads keep the selected track, and BACK returns
// to the PLUGIN page.
// v1 drove the library itself (m1::BrowseSource, async lists); here the domain's library adapter keeps the tree in the
// "browse" view (BrowseView.h) and the screen asks with UiCommands (browse/Commands.md).
// The browse.* preferences (BROWSE BY, SORT, PREVIEW, PREVIEW VOLUME, LOAD TO; INFO read-only) have no catalogue
// row: screen-local columns, read through the ParamSource when it knows the key, else kept here with v1's defaults.
#include "gui/screens/browse/BrowseView.h"

#include "base/FileOrder.h"
#include "gui/core/FastScroll.h"
#include "gui/core/Layout.h"
#include "gui/widgets/FileListTouch.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/LoadingWave.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/RailItem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

// The strip's settings (v1 core/params/catalogue/library.cpp).
enum Setting : int
{
    kFilterType,
    kSort,
    kPreview,
    kPreviewVolume,
    kLoadTo,
    kInfo,
    kSettings
};
constexpr std::array<std::string_view, kSettings> kSettingKeys = {
    {"browse.filterType", "browse.sort", "browse.preview", "browse.previewVolume", "browse.loadTo", "browse.info"}};
constexpr std::array<float, kSettings> kSettingDefaults = {{0, 0, 1, 50, 0, 0}};

constexpr std::string_view kOffOnLabels[] = {"OFF", "ON"};
constexpr std::string_view kLoadToLabels[] = {"TRACK", "SLICES", "FOLDER \xE2\x86\x92 TRACKS"};

template <std::size_t N> int formatLabel(const std::string_view (&labels)[N], float v, char* buf, int n) noexcept
{
    const auto i = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(N) - 1));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(labels[i].size()),
                         labels[i].data());
}
int formatFilter(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kBrowseShort, v, buf, n);
}
int formatSort(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(base::kFileOrderLabels, v, buf, n);
}
int formatOffOn(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kOffOnLabels, v, buf, n);
}
int formatLoadTo(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kLoadToLabels, v, buf, n);
}
int formatInteger(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}
// INFO: the focused file's length in seconds (v1 formatLength).
int formatLength(const void*, float seconds, char* buf, int n) noexcept
{
    const auto size = static_cast<std::size_t>(n > 0 ? n : 0);
    if (seconds <= 0)
        return std::snprintf(buf, size, "-");
    if (seconds < 60)
        return std::snprintf(buf, size, "%.2f s", static_cast<double>(seconds));
    const int whole = static_cast<int>(seconds);
    return std::snprintf(buf, size, "%d:%02d", whole / 60, whole % 60);
}

ColumnSpec column(std::string_view label, ColumnSpec::Kind kind, float maxValue,
                  int (*format)(const void*, float, char*, int) noexcept)
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = 0;
    c.maxValue = maxValue;
    c.format = format;
    return c;
}
const std::array<ColumnSpec, kSettings> kColumns = {{
    column(kBrowseBy, ColumnSpec::Kind::Enum, kLastFilter, &formatFilter),
    column("SORT", ColumnSpec::Kind::Enum, static_cast<float>(base::FileOrder::Sequence), &formatSort),
    column("PREVIEW", ColumnSpec::Kind::Enum, 1, &formatOffOn),
    column("PREVIEW VOLUME", ColumnSpec::Kind::Integer, 127, &formatInteger),
    column("LOAD TO", ColumnSpec::Kind::Enum, 2, &formatLoadTo),
    column("INFO", ColumnSpec::Kind::Continuous, 86400, &formatLength),
}};

constexpr int kRailFilter = 0, kRailPreview = 1, kRailSetting = 2, kRailAssigned = 3, kRailUnload = 4;

constexpr std::string_view kPluginBrowse = "plugin.browse";

class BrowseBody final : public Widget, public RailOwner, public StripOwner, public LeaveGuard, public SelectionKeeper
{
public:
    BrowseBody(const BodyArgs& a, bool forPlugin) : host_(a.host), forPlugin_(forPlugin)
    {
        settings_ = kSettingDefaults;
        if (host_ != nullptr && forPlugin_)
            host_->command({"browse.pick", 1, 0, 0});
        if (host_ != nullptr)
            host_->command({"browse.resume", host_->state().selectedTrack - 1, 0, 0}); // the roots, LIB-018 on entry
    }
    ~BrowseBody() override
    {
        if (host_ != nullptr && previewRow_ >= 0)
            host_->command({"browse.preview", -1, 0, 0}); // leaving stops the preview
        if (host_ != nullptr && forPlugin_)
            host_->command({"browse.pick", 0, 0, 0});
    }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        const_cast<BrowseBody*>(this)->sync();
        const auto* v = view();
        ListTableModel m;
        m.title = v != nullptr && ! v->title.empty() ? v->title : kBrowseFolders;
        if (filterIndex() != 3) // RECENT always follows load order, including the read-only heading.
        {
            const auto sort = base::fileOrder(static_cast<int>(std::lround(setting(kSort))));
            m.sortable = v != nullptr;
            m.sort = base::kFileOrderLabels[static_cast<std::size_t>(sort)];
        }
        m.freeSpace = v != nullptr ? v->freeSpace : std::string_view {};
        m.rows = v != nullptr ? v->rows : std::span<const TreeRowModel>(&kUnavailable, 1);
        m.first = first_;
        m.focused = focus_;
        m.previewing = v != nullptr && v->previewing;
        m.loading = v != nullptr ? v->loading : -1.0f;
        m.loadingRow = v != nullptr ? v->loadingRow : -1;
        drawnProgress_ = m.loading;
        if (v != nullptr)
            m.folderCount = v->folderCount;
        if (m.loading >= 0)
            m.freeSpace = "LOADING";
        ListTable::draw(dl, ctx, m);
        if (m.loading >= 0)
            wave_.draw(dl, ctx.palette, ctx.nowMs, host_->state().reduceMotion, {ListTable::kSort.x - 100, 157, 84, 38});
    }

    bool dirty(double nowMs) const override
    {
        const auto* v = view();
        return v != nullptr && (v->focusSerial != focusSerial_ || v->loading != drawnProgress_ ||
                                (v->loading >= 0 && wave_.dirty(nowMs)));
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        sync();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (host_->state().shift)
                moveFast(e.value);
            else
                setFocus(focus_ + e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (host_->state().shift)
            {
                if (! canFavorite())
                    return false;
                host_->command({"browse.favorite", focus_});
            }
            else
                activate(focus_);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown && view() && filterIndex() != 3 && contains(ListTable::kSort, x, y))
        {
            touch_.cancel();
            ListRequest request;
            request.title = "SORT SAMPLES";
            request.current = static_cast<int>(std::lround(setting(kSort)));
            for (const auto label : base::kFileOrderChoices)
                request.items.push_back({label, {}, {}, static_cast<int>(request.items.size())});
            request.onChoose = [this](int index, const ListItem&) {
                setSetting(kSort, static_cast<float>(index));
                sync();
            };
            host_->showList(std::move(request));
            return true;
        }
        if (touch_.handle(e, {ListTable::kPanel.x, ListTable::kRowY0, ListTable::kPanel.w,
                              ListTable::kRowH * ListTable::kVisible},
                          ListTable::kRowH, ListTable::kVisible, rowCount(), first_, [this](int row) {
                if (row == focus_)
                    activate(row);
                else
                    setFocus(row);
            }))
            return true;
        return contains(bounds(), x, y);
    }

    // --- RailOwner: every item is this screen's action ---
    // Claim SHIFT + push only on samples. Other rows keep the normal rail shortcut.
    bool ownsShiftPush() const override { return canFavorite(); }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return false;
        railAction(index);
        return true;
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ == nullptr)
            return;
        const auto* v = view();
        const bool empty = v == nullptr || v->assignedEmpty;
        switch (index)
        {
        case kRailFilter:
            st.value = kBrowseShort[filterIndex()];
            break;
        case kRailPreview:
            st.disabled = v && v->instrumentsOnly;
            st.on = ! st.disabled && setting(kPreview) >= 0.5f;
            break;
        case kRailSetting:
            st.disabled = v && v->instrumentsOnly;
            break;
        case kRailAssigned:
            st.disabled = empty || filtered();
            break;
        case kRailUnload:
            st.disabled = instrument(focus_) || (empty && ! loadable(focus_) && ! canTrash(v) && ! canRename(v));
            break;
        default:
            break;
        }
    }

    // --- StripOwner: the browse.* columns ---
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        if (key == "browse.sort" && filterIndex() == 3)
            return nullptr;
        if (forPlugin_ && (key == "browse.preview" || key == "browse.previewVolume"))
            if (const auto* v = view(); v && v->instrumentsOnly)
                return nullptr;
        for (int k = 0; k < kSettings; ++k)
            if (key == kSettingKeys[static_cast<std::size_t>(k)])
                return &kColumns[static_cast<std::size_t>(k)];
        return nullptr;
    }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (column0 < 0 || column0 >= kSettings || c.spec != &kColumns[static_cast<std::size_t>(column0)])
            return;
        c.value = column0 == kInfo ? info() : setting(column0);
        auto& text = columnText_[static_cast<std::size_t>(column0)];
        const int len = c.spec->formatValue(c.value, text.data(), static_cast<int>(text.size()));
        c.valueText = {text.data(), static_cast<std::size_t>(std::max(0, len))};
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (column0 < 0 || column0 >= kSettings || &spec != &kColumns[static_cast<std::size_t>(column0)])
            return false;
        if (column0 == kFilterType)
        {
            if (detents < 0 && filtered())
                setSetting(kFilterType, 0);
            else if (detents != 0)
                host_->open("browse.filterType");
            return true;
        }
        if (column0 != kInfo) // INFO: the focused file's length, never stored (no detents)
            setSetting(column0, spec.step(setting(column0), detents, fine));
        return true;
    }

    // --- LeaveGuard: the BACK key goes up a folder before it leaves; the BACK button always opens the TRACK MENU ---
    bool mayLeave(std::string_view target) override { return ! target.empty() || host_ == nullptr || ! goUp(); }
    std::string_view backButtonTarget() const override { return forPlugin_ ? "track.plugin" : "track.menu"; }

    // The file goes to this track's plug-in: a pad plays and leaves the selection here.
    bool keepsSelection(int) const override { return forPlugin_; }

private:
    bool goUp()
    {
        sync();
        if (filtered())
        {
            setSetting(kFilterType, 0);
            return true;
        }
        if (focus_ < 0 || focus_ >= rowCount())
            return false;
        const auto rows = view()->rows;
        const int level = rows[static_cast<std::size_t>(focus_)].level;
        int folder = focus_; // an open folder under the focus (just opened): that one
        if (rows[static_cast<std::size_t>(focus_)].kind != TreeRowModel::Kind::OpenFolder)
        {
            if (level == 0)
                return false;
            while (folder > 0 && rows[static_cast<std::size_t>(folder)].level >= level)
                --folder;
        }
        host_->command({"browse.toggle", folder, static_cast<int>(std::lround(setting(kSort))), 0});
        setFocus(folder);
        return true;
    }

    static constexpr TreeRowModel kUnavailable {0, TreeRowModel::Kind::Message, "Library not available", {}, {},
                                                false, false, true};

    bool selectionVisible() const { return focus_ >= first_ && focus_ < first_ + ListTable::kVisible; }

    bool canFavorite() const
    {
        const auto* v = view();
        return v && ! v->instrumentsOnly && selectionVisible() && loadable(focus_) && ! instrument(focus_);
    }

    bool canRename(const BrowseView* v) const
    {
        return v && v->canRename && selectionVisible() && loadable(focus_);
    }

    bool canTrash(const BrowseView* v) const
    {
        return v != nullptr && v->canTrash && selectionVisible() && static_cast<std::size_t>(focus_) < v->rows.size() &&
               v->rows[static_cast<std::size_t>(focus_)].kind == TreeRowModel::Kind::File;
    }

    const BrowseView* view() const noexcept { return host_->viewAs<BrowseView>("browse"); }
    int rowCount() const noexcept
    {
        const auto* v = view();
        return v != nullptr ? static_cast<int>(v->rows.size()) : 0;
    }
    bool isFolder(int i) const noexcept
    {
        const auto k = view()->rows[static_cast<std::size_t>(i)].kind;
        return k == TreeRowModel::Kind::ClosedFolder || k == TreeRowModel::Kind::OpenFolder;
    }
    // SHIFT + turn goes from folder to folder, past all the files between them. Folders in a row are passed by the
    // screenful, since a plain turn goes through those one by one. Where no folder is left (the last one's files, the
    // results of a search), it goes through the rows by the screenful.
    void moveFast(int detents)
    {
        const auto* v = view(); // read once: each read brings the whole view up to date
        if (v == nullptr)
            return;
        using RowKind = TreeRowModel::Kind;
        const int n = static_cast<int>(v->rows.size());
        const auto is = [&](int i, RowKind kind)
        { return i >= 0 && i < n && v->rows[static_cast<std::size_t>(i)].kind == kind; };
        const auto folder = [&](int i) { return is(i, RowKind::ClosedFolder) || is(i, RowKind::OpenFolder); };
        const auto besideFiles = [&](int i) { return is(i - 1, RowKind::File) || is(i + 1, RowKind::File); };
        const int dir = detents > 0 ? 1 : -1;
        int at = focus_;
        for (int left = detents * dir; left > 0; --left)
        {
            const int from = at;
            at = fastScroll(from, dir, 0, n, ListTable::kVisible, folder, besideFiles);
            if (at == from) // No folder ahead. Page through files, skipping messages such as "Empty".
                at = fastScroll(from, dir, 0, n, ListTable::kVisible, [&](int i) { return is(i, RowKind::File); },
                                [](int) { return false; });
            if (at == from)
                break;
        }
        setFocus(at);
    }
    bool instrument(int i) const noexcept
    {
        const auto* v = forPlugin_ ? view() : nullptr;
        return v && i >= 0 && i < static_cast<int>(v->info.size()) &&
               v->info[static_cast<std::size_t>(i)].instrument;
    }
    bool loadable(int i) const noexcept
    {
        const auto* v = view();
        return v != nullptr && i >= 0 && i < static_cast<int>(v->info.size()) &&
               v->info[static_cast<std::size_t>(i)].loadable;
    }
    float info() const noexcept
    {
        const auto* v = view();
        return v != nullptr && focus_ >= 0 && focus_ < static_cast<int>(v->info.size())
                   ? v->info[static_cast<std::size_t>(focus_)].seconds
                   : 0.0f;
    }
    float setting(int k) const
    {
        const auto key = kSettingKeys[static_cast<std::size_t>(k)];
        if (host_->values().spec(key) != nullptr)
            return host_->values().get(key, 0);
        return settings_[static_cast<std::size_t>(k)];
    }
    void setSetting(int k, float v)
    {
        settings_[static_cast<std::size_t>(k)] = v;
        const auto key = kSettingKeys[static_cast<std::size_t>(k)];
        if (k != kFilterType && host_->values().spec(key) != nullptr)
            host_->values().set(key, 0, v);
        host_->command({"browse.setting", k, static_cast<int>(std::lround(v)), 0});
        if (k == kPreview)
            previewNow();
    }
    int filterIndex() const { return std::clamp(static_cast<int>(setting(kFilterType)), 0, kLastFilter); }
    bool filtered() const { return filterIndex() != 0; }

    // The domain's focus requests (entry, ASSIGNED SAMPLE) and a list that changed under the focus.
    void sync()
    {
        const auto* v = view();
        if (v == nullptr)
            return;
        if (v->focusSerial != focusSerial_)
        {
            touch_.cancel();
            focusSerial_ = v->focusSerial;
            if (v->focusRow >= 0)
                setFocus(v->focusRow);
        }
        if (focus_ >= rowCount())
            setFocus(rowCount() - 1);
    }

    void setFocus(int i)
    {
        const int n = rowCount();
        if (n == 0)
            return;
        focus_ = std::clamp(i, 0, n - 1);
        first_ = ListTable::scrollFor(focus_, first_, n);
        host_->command({"browse.focus", focus_, 0, 0}); // the free space of its location (LIB-004)
        previewNow();
    }
    // PREVIEW on: the focused file plays; moving away (or a folder) stops it (UI-313). The row is compared by what it
    // shows, not only its index: after a search, a SORT change or ASSIGNED SAMPLE the focus can land on the
    // index that was previewed with another file there, and that file must play too.
    void previewNow()
    {
        const int next = setting(kPreview) >= 0.5f && loadable(focus_) && ! instrument(focus_) ? focus_ : -1;
        std::string key;
        if (next >= 0)
        {
            const auto& row = view()->rows[static_cast<std::size_t>(next)];
            key.append(row.name).append(1, '\x1f').append(row.value).append(1, '\x1f').append(std::to_string(row.level));
        }
        if (next != previewRow_ || key != previewKey_)
        {
            previewRow_ = next;
            previewKey_ = std::move(key);
            host_->command({"browse.preview", next, 0, 0});
        }
    }

    void activate(int i)
    {
        if (i < 0 || i >= rowCount())
            return;
        if (isFolder(i))
        {
            host_->command({"browse.toggle", i, static_cast<int>(std::lround(setting(kSort))), 0});
            return;
        }
        if (forPlugin_)
        {
            const auto* v = view();
            if (loadable(i))
                host_->command({"browse.loadPick", i, 0, 0});
            else if (i < static_cast<int>(v->info.size()) && v->info[static_cast<std::size_t>(i)].otherType)
                host_->showToast(v->onlyTypes);
            return;
        }
        if (loadable(i)) // inline progress in the view; a failure is the domain's "Can't load" message
            host_->command({"browse.load", host_->state().selectedTrack - 1, i,
                            static_cast<int>(std::lround(setting(kLoadTo)))});
    }

    void railAction(int i)
    {
        const auto* v = view();
        const int t0 = host_->state().selectedTrack - 1;
        switch (i)
        {
        case kRailFilter: // BROWSE BY opens the location, search and collection choices
            host_->open("browse.filterType");
            break;
        case kRailPreview:
            setSetting(kPreview, setting(kPreview) >= 0.5f ? 0.0f : 1.0f);
            break;
        case kRailSetting: // PREVIEW MONITOR, PREVIEW VOLUME
            host_->open("browse.setting");
            break;
        case kRailAssigned: // ASSIGNED SAMPLE: collapse to the roots, then open down to it (LIB-018)
            if (v != nullptr && ! v->assignedEmpty && ! filtered())
                host_->command({"browse.open", t0, 0, 0});
            break;
        case kRailUnload:
        {
            if (instrument(focus_))
                break;
            ListRequest request;
            request.title = "SAMPLE ACTIONS";
            request.items = {{"UNLOAD TRACK", {}, {}, 0, v != nullptr && ! v->assignedEmpty},
                             {"RENAME FILE", {}, {}, 3, canRename(v)},
                             {"MOVE TO TRASH", {}, {}, 1, canTrash(v)},
                             {"OPEN IN CHOP", {}, {}, 2, v != nullptr && selectionVisible() &&
                                  focus_ < static_cast<int>(v->info.size()) && v->info[static_cast<std::size_t>(focus_)].loadable}};
            request.items.push_back({"TOGGLE FAVORITE", {}, {}, 4, canFavorite()});
            if (forPlugin_)
                request.items.erase(request.items.begin()); // the track holds no sample to unload
            auto* host = host_;
            const int selected = focus_;
            request.onChoose = [host, t0, selected](int, const ListItem& item) {
                if (item.value == 1)
                    host->command({"browse.trash", selected, 0, 0});
                else if (item.value == 2)
                    host->command({"browse.chop", selected, 0, 0});
                else if (item.value == 3)
                    host->command({"browse.rename", selected, 0, 0});
                else if (item.value == 4)
                    host->command({"browse.favorite", selected});
                else if (host->command({"browse.unload", t0, 0, 0}))
                    host->showToast("Unloaded");
            };
            host_->showList(std::move(request));
            break;
        }
        default:
            break;
        }
    }

    FileListTouch touch_;
    ScreenHost* host_;
    const bool forPlugin_;
    LoadingWave wave_ {52, 24};
    mutable float drawnProgress_ = -1;
    int focus_ = 0, first_ = 0, previewRow_ = -1;
    std::string previewKey_; // name, folder path (SEARCH) and level of the previewed row
    std::uint32_t focusSerial_ = 0;
    std::array<float, kSettings> settings_ {};
    mutable std::array<std::array<char, 32>, kSettings> columnText_ {};
};

std::unique_ptr<Widget> makeListTable(const ScreenSpec& spec, const BodyArgs& a)
{
    return std::make_unique<BrowseBody>(a, spec.id == kPluginBrowse);
}

constexpr RailItemSpec kBrowseRail[] = {{RailItemSpec::Kind::Option, kBrowseBy},
                                        {RailItemSpec::Kind::Toggle, "PREVIEW"},
                                        {RailItemSpec::Kind::Button, "SETTING"},
                                        {RailItemSpec::Kind::Button, "ASSIGNED SAMPLE"},
                                        {RailItemSpec::Kind::Button, "SAMPLE ACTIONS"}};
} // namespace

void registerBrowse(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ListTable", &makeListTable);
    screens.add(ScreenSpec {.id = "track.browse",
                            .title = "BROWSE",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kBrowseRail,
                            .bodyComponent = "ListTable",
                            .strip = {"BROWSE",
                                      {"browse.filterType", "browse.sort", "browse.preview", "browse.previewVolume",
                                       "browse.loadTo", "browse.info"}}});
    screens.add(ScreenSpec {.id = kPluginBrowse,
                            .title = "BROWSE",
                            .parent = "track.plugin",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kBrowseRail,
                            .bodyComponent = "ListTable",
                            .strip = {"BROWSE",
                                      {"browse.filterType", "browse.sort", "browse.preview", "browse.previewVolume",
                                       "", "browse.info"}},
                            .transient = true});
}
} // namespace gui::screens
