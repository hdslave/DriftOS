// UTILITY › SYSTEM › SONG DATA: one row for each song DriftOS keeps something of (SongDataView.h) with its length, BPM,
// hot cues and what it takes on the disk; a song whose file is not there now says so. A tap or the rotary's push selects
// rows; under the list SELECT ALL / NONE, SELECT NOT FOUND and DELETE, which asks first. SHIFT + turn = a screenful on,
// stopping at those keys (gui/core/FastScroll.h).
#include "gui/core/FastScroll.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SongDataView.h"
#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/FileListTouch.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Scrollbar.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kTitle {16, 152, 1248, 48};
constexpr float kRowH = 44;
constexpr int kRows = 8;
constexpr RectF kList {16, 200, 1240, kRowH * kRows};
constexpr RectF songRow(int place, int total)
{
    const float width = total > kRows ? kTitle.w - 16 : kTitle.w;
    return {kList.x, kList.y + static_cast<float>(place) * kRowH, width, kRowH};
}
constexpr float kKeysY = 564, kKeysH = 60, kKeyGap = 12;
constexpr float kNameX = 72, kLengthX = 684, kBpmX = 804, kCuesX = 944, kSizeX = 1064, kStateX = 1232; // right edges

enum Key : int
{
    kAllKey,
    kNotFoundKey,
    kDeleteKey,
    kKeys
};
constexpr RectF keyRect(int i) noexcept
{
    constexpr int n = kKeys;
    constexpr float w = (1248 - (n - 1) * kKeyGap) / n;
    return {16 + static_cast<float>(i) * (w + kKeyGap), kKeysY, w, kKeysH};
}

void size(double bytes, FixedText<16>& out) // lint-ok: text size
{
    if (bytes >= 1e6)
        out.format("%.1f MB", bytes / 1e6);
    else
        out.format("%.0f KB", std::ceil(bytes / 1e3));
}

class SongDataBody final : public Widget
{
public:
    explicit SongDataBody(const BodyArgs& a) : host_(a.host)
    {
        if (host_ != nullptr)
            host_->command({kSongDataRead});
    }
    RectF bounds() const noexcept override { return {16, 152, 1248, 480}; }

    bool dirty(double) const override
    {
        const auto* v = view();
        return v != nullptr && v->changes != drawn_;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto* v = view();
        drawn_ = v != nullptr ? v->changes : 0;
        const auto fill = p.classic && ! p.driftos ? p.accentWeak : p.surface2; // the band of UTILITY's lists
        const int n = count();
        if (p.cloudPop)
        {
            theme::cloud::Panels glass;
            glass.add(theme::cloud::utilityTitle, 16);
            for (int i = 0; i < std::min(n, kRows); ++i)
                glass.add(theme::cloud::listFace(songRow(i, n)), 14);
            if (! n)
                glass.add({192, kList.y + kList.h / 2 - 52, 896, 104}, 20);
            for (int i = 0; i < kKeys; ++i)
                glass.add(keyRect(i), draw::cloudRadius(keyRect(i), tk::radiusS));
            glass.draw(dl, p.onAccent);
        }
        else
        {
            dl.fill(kTitle, fill, p.classic ? 1 : tk::radiusM);
            dl.fill({kTitle.x, kTitle.bottom() - 8, kTitle.w, 8}, fill);
            draw::hline(dl, kTitle.x, kTitle.right(), kTitle.bottom(), p.border);
        }
        const CapMid centre{p.cloudPop ? 174.0f : 176.0f};
        dl.text(kTitle.x + 24, centre, Align::Left, p.cloudPop ? TextStyleId::Title : TextStyleId::Value, p.text1,
                "SONG DATA");
        if (v != nullptr && v->ready && n > 0)
        {
            double all = 0;
            for (const auto& s : v->songs)
                all += static_cast<double>(s.bytes);
            FixedText<16> bytes; // lint-ok: text size
            size(all, bytes);
            FixedText<48> note;
            note.format("%d song%s \xC2\xB7 %.*s", n, n == 1 ? "" : "s", static_cast<int>(bytes.view().size()),
                        bytes.view().data());
            dl.text(kTitle.right() - 24, centre, Align::Right, TextStyleId::Body, p.text2, note.view());
        }
        if (n == 0)
        {
            const bool reads = v != nullptr && ! v->ready;
            const float mid = kList.y + kList.h / 2;
            dl.text(640, CapMid {mid - 14}, Align::Centre, TextStyleId::Title, p.text2, reads ? "READING" : "NO SONG DATA");
            if (! reads)
                dl.text(640, CapMid {mid + 16}, Align::Centre, TextStyleId::Body, p.text3,
                        "A song's waveform, beats and hot cues are kept here once a DECK track has loaded it");
        }
        const int first = shownFirst();
        for (int i = first; i < std::min(n, first + kRows); ++i)
            row(dl, ctx, v->songs[static_cast<std::size_t>(i)], i, i - first);
        Scrollbar::draw(dl, ctx, {p.cloudPop ? kTitle.right() - 4 : 1256, kList.y + 4, 4, kList.h - 8},
                        {static_cast<float>(n), static_cast<float>(kRows), static_cast<float>(first)});
        keys(dl, ctx);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        settle();
        const int n = count();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (host_->state().shift)
                focus_ = fastScroll(focus_, e.value, 0, n + kKeys, kRows, [](int) { return true; },
                                    [n](int i) { return i == n; }); // the keys
            else
                focus_ = std::clamp(focus_ + e.value, 0, n + kKeys - 1);
            if (focus_ < n)
                first_ = std::clamp(first_, std::max(0, focus_ - kRows + 1), focus_);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            focus_ < n ? toggle(focus_) : press(focus_ - n);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        if (touch_.handle(e, kList, kRowH, kRows, n, first_, [&](int i) {
                focus_ = i;
                toggle(i);
            }))
            return true;
        if (e.value == touch::kDown)
            for (int i = 0; i < kKeys; ++i)
                if (contains(keyRect(i), touch::x(e), touch::y(e)))
                {
                    focus_ = n + i;
                    press(i);
                    return true;
                }
        return false;
    }

private:
    const SongDataView* view() const { return host_ != nullptr ? host_->viewAs<SongDataView>(kSongDataView) : nullptr; }
    int count() const
    {
        const auto* v = view();
        return v != nullptr ? static_cast<int>(v->songs.size()) : 0;
    }
    int marked() const
    {
        const auto* v = view();
        return v != nullptr ? static_cast<int>(std::ranges::count_if(v->songs, &SongDataView::Song::marked)) : 0;
    }
    int notFound() const
    {
        const auto* v = view();
        return v != nullptr ? static_cast<int>(std::ranges::count_if(v->songs, [](const auto& s) { return ! s.found; }))
                            : 0;
    }
    // The list may have become shorter since the last touch.
    int shownFocus() const { return std::clamp(focus_, 0, count() + kKeys - 1); }
    int shownFirst() const { return std::clamp(first_, 0, std::max(0, count() - kRows)); }
    void settle() // the list became shorter
    {
        first_ = shownFirst();
        focus_ = shownFocus();
    }
    bool usable(int key) const
    {
        const auto* v = view();
        if (v == nullptr || ! v->ready)
            return false;
        return key == kAllKey ? count() > 0 : key == kNotFoundKey ? notFound() > 0 : marked() > 0;
    }

    void toggle(int i)
    {
        if (const auto* v = view(); v != nullptr && v->ready)
            host_->command({kSongDataMark, i, v->songs[static_cast<std::size_t>(i)].marked ? 0 : 1});
    }
    void press(int key)
    {
        if (! usable(key))
            return;
        if (key == kAllKey)
            host_->command({kSongDataMarkAll, marked() == count() ? SongDataView::None : SongDataView::All});
        else if (key == kNotFoundKey)
            host_->command({kSongDataMarkAll, SongDataView::NotFound});
        else
            ask();
    }
    void ask()
    {
        int n = 0;
        bool lost = false; // one of them is NOT FOUND
        std::string_view name;
        if (const auto* v = view())
            for (const auto& s : v->songs)
                if (s.marked)
                {
                    ++n;
                    name = s.name;
                    lost = lost || ! s.found;
                }
        MessageRequest r;
        r.icon = glyph::Kind::Caution;
        r.title = "DELETE SONG DATA";
        if (n == 1)
            r.lines.push_back("Delete the data of " + std::string(name) + "?");
        else
            r.lines.push_back("Delete the data of " + std::to_string(n) + " songs?");
        r.lines.emplace_back("The waveforms, beats and hot cues kept here are forgotten.");
        r.lines.emplace_back("The songs stay, and so do the hot cues saved in projects.");
        if (lost)
            r.lines.emplace_back("A song on a stick that is not plugged in is also NOT FOUND.");
        r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"DELETE", ButtonStyle::Destructive}};
        r.onResult = [host = host_](int button) {
            if (button == 1)
                host->command({kSongDataDelete});
        };
        host_->showMessage(std::move(r));
    }

    void row(DrawList& dl, const UiContext& ctx, const SongDataView::Song& s, int i, int place) const
    {
        const auto& p = ctx.palette;
        auto r = songRow(place, count());
        if (! p.cloudPop)
            r.w = kList.w;
        const bool focused = i == shownFocus();
        ListRowModel m;
        m.glassBacking = p.cloudPop;
        m.zebra = i;
        m.focused = focused;
        ListRow::draw(dl, ctx, r, m);
        const float mid = r.y + r.h / 2;
        const RectF box {r.x + 18, mid - 12, 24, 24};
        if (s.marked)
        {
            dl.fill(box, p.accent, tk::radiusXs);
            glyph::draw(dl, glyph::Kind::Check, box.x + 3, box.y + 3, 18, p.onAccent);
        }
        else
            dl.stroke(box, p.borderStrong, 1, tk::radiusXs);
        TrackTile::drawName(dl, ctx, kNameX, mid, kLengthX - 100 - kNameX, ListRow::labelStyle(ctx, focused), p.text1,
                            s.name);
        const auto put = [&](float right, std::string_view text, std::uint32_t ink) {
            dl.text(right, CapMid {mid}, Align::Right, TextStyleId::Body, ink, text);
        };
        FixedText<16> length, bpm, cues, bytes; // lint-ok: text size
        const auto seconds = static_cast<int>(std::lround(s.seconds));
        length.format("%d:%02d", seconds / 60, seconds % 60);
        put(kLengthX, length.view(), p.text2);
        if (s.bpm > 0)
            bpm.format("%.1f BPM", s.bpm);
        put(kBpmX, bpm.view(), p.text2);
        if (s.hotCues > 0)
            cues.format("%d CUE%s", s.hotCues, s.hotCues == 1 ? "" : "S");
        put(kCuesX, cues.view(), p.text2);
        size(static_cast<double>(s.bytes), bytes);
        put(kSizeX, bytes.view(), p.text2);
        if (! s.found || s.loaded)
            put(kStateX, s.loaded ? "LOADED" : "NOT FOUND", s.loaded ? p.accent : p.warn);
    }
    void keys(DrawList& dl, const UiContext& ctx) const
    {
        const int n = count(), chosen = marked(), lost = notFound();
        FixedText<32> name;
        for (int i = 0; i < kKeys; ++i)
        {
            if (i == kAllKey)
                name.set(n > 0 && chosen == n ? "SELECT NONE" : "SELECT ALL");
            else if (i == kNotFoundKey)
                lost > 0 ? name.format("SELECT NOT FOUND (%d)", lost) : name.set("SELECT NOT FOUND");
            else
                chosen > 0 ? name.format("DELETE (%d)", chosen) : name.set("DELETE");
            Button::draw(dl, ctx, keyRect(i),
                         {name.view(), i == kDeleteKey ? ButtonStyle::Destructive : ButtonStyle::Plain, ! usable(i), false,
                          shownFocus() == n + i});
        }
    }

    ScreenHost* host_;
    FileListTouch touch_;
    int focus_ = 0, first_ = 0; // a row, then the keys
    mutable std::uint64_t drawn_ = 0;
};

std::unique_ptr<Widget> makeSongData(const ScreenSpec&, const BodyArgs& a) { return std::make_unique<SongDataBody>(a); }
} // namespace

void registerSongData(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SongData", &makeSongData);
    screens.add(ScreenSpec {.id = kSongDataScreen,
                            .title = "SONG DATA",
                            .parent = "utility.system",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "SongData",
                            .strip = {"SONG DATA", {}}});
}
} // namespace gui::screens
