// SCENE MANAGER (07-ui-design/screens/scene-manager.md; UI-280, UI-284…288, UID-600…612). Template rail+content,
// context bar menu with the SCENE | PATTERN item lit (the shell does that for the id `sceneManager`; a tap on it
// closes the screen, UID-612). One screen whose rail items PATTERN · SEQ. · TRACK are the shell's (RailOwner: the
// body draws them as RailTabs and switches the tab; slot 4 stays free); the selected tab, the clipboard and INCLUDE
// SEQUENCE are remembered for the session.
//   PATTERN: 16 SceneKeys of the scenes over 16 of the focused scene's patterns; two-level selection (turn over scenes,
//     push into the patterns, turn and push to commit; a tap on a scene focuses it and a tap on a pattern commits, as
//     on stock 1.60, UID-603); the commit posts `scene.queue` (scene × 16 + pattern) — queued to the switch boundary
//     while playing (pending key blinking at 2 Hz from the PlayheadFeed until the engine switches), immediate when
//     stopped. Closing before a commit changes nothing. COPY / PASTE / DELETE act on the focused scene or pattern
//     (PASTE disabled for an empty clipboard or the other kind, UI-286; the copied key carries the copy glyph);
//     deleting a scene or the playing pattern asks (UI-287); results are toasts (UID-611). SCENE BPM (set, OFF, USE
//     CURRENT) and FILE (EXPORT / IMPORT SCENE) apply to the focused scene.
//     Strip `SCENE nn`: NAME (turning opens the name dialog) and COLOR of the focused scene (UID-609).
//     FOLLOW ACTIONS (ported from tristantinus's SP-16 APP, its layout): SHIFT held shows `FOLLOW`, knobs 3–6 FOLLOW ·
//     COUNT · CHANCE · GOTO of the focused scene while the scene row is focused (COUNT 1–64 PLAYS, then on to 1–64
//     BARS) and of the focused pattern once you push into the patterns (command `follow.set`).
//   SEQ.: select the pattern and range to edit with the knobs, touch grid or rotary selector. Press the selector
//     to switch between moving across bars and moving down tracks. COPY / PASTE / DELETE use the selected range.
//     A line down the 16 tracks marks the step being played while the pattern shown is the one the engine is on. It
//     rests on step 1 when stopped.
//   TRACK: 2 × 8 scene keys and a 4 × 4 track map in pad order; a tap (or a pad) chooses the track; COPY / PASTE /
//     DELETE disabled until one is chosen; INCLUDE SEQUENCE toggle; strip TRACK (1 TRACK / ALL), then knobs 3–6 the
//     chosen track's FOLLOW ACTION in the focused scene's pattern of the playing pattern's number.
// v2: the project data (names, content, pattern lengths, trigger steps, the queued switch) comes from the
// "sceneManager" view (SceneManagerView.h); scene colour and scene BPM are the scene.colour / scene.bpm parameters of
// the focused scene; the switch, COPY / PASTE / DELETE (and SHIFT + PASTE = swap) are UiCommands (Commands.md) the
// domain applies through the project's clipboard, one undo step each. BACK closes the screen. NAME / COLOR are
// StripOwner columns of the focused scene.
#include "gui/screens/scenemanager/SceneManagerColumns.h"
#include "gui/screens/scenemanager/SceneManagerView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/widgets/Progress.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/SceneKey.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kLastScene = base::kScenes - 1, kLastPattern = base::kPatterns - 1;
constexpr int kStepsPerBar = base::kStepsPerBar;
constexpr int kNameColumn = 4, kColourColumn = 5; // strip columns of NAME / COLOR on the PATTERN tab

// --- descriptors ------------------------------------------------------------------------------------------------
constexpr std::string_view kSceneTabs[] = {"SCENE 01", "SCENE 02", "SCENE 03", "SCENE 04", "SCENE 05", "SCENE 06",
                                             "SCENE 07", "SCENE 08", "SCENE 09", "SCENE 10", "SCENE 11", "SCENE 12",
                                             "SCENE 13", "SCENE 14", "SCENE 15", "SCENE 16"};
constexpr StripSpec patternStrip(int i) noexcept
{
    return {kSceneTabs[i],
            {"", "", "", "", "scene.name", "scene.colour"},
            0,
            {"", "", "follow.action", "follow.count", "follow.chance", "follow.goto"},
            "FOLLOW"};
}

// FOLLOW ACTIONS' columns (screen-owned: the rules live in the scenes and patterns, which have no parameter scope).
// `field` = the domain's FollowField (Commands.md `follow.set`).
constexpr const char* kFollowNames[] = {"OFF", "NEXT", "PREV", "FIRST", "LAST", "RANDOM", "OTHER", "GOTO", "STOP"};
constexpr int kFollowActions = 9, kFollowGoto = 7, kFollowMaxCount = 64, kFollowTargets = 16;
enum FollowField : int { kFieldAction, kFieldCount, kFieldChance, kFieldTarget, kFieldUnit };
constexpr int kFieldShift = 8; // follow.set packs field << 8 | value
ColumnSpec followColumn(std::string_view label, ColumnSpec::Kind kind, float minValue, float maxValue)
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = minValue;
    c.maxValue = maxValue;
    return c;
}
const ColumnSpec kFollowColumns[] = {
    followColumn("FOLLOW", ColumnSpec::Kind::Enum, 0, kFollowActions - 1),
    followColumn("COUNT", ColumnSpec::Kind::Integer, 1, kFollowMaxCount),
    followColumn("CHANCE", ColumnSpec::Kind::Integer, 1, 100), // lint-ok: %
    followColumn("GOTO", ColumnSpec::Kind::Integer, 1, kFollowTargets),
};
const ColumnSpec kTrackFollowColumns[] = {
    followColumn("TRACK FOLLOW", ColumnSpec::Kind::Enum, 0, kFollowGoto), // a track has no STOP
    followColumn("COUNT", ColumnSpec::Kind::Integer, 1, kFollowMaxCount),
    followColumn("CHANCE", ColumnSpec::Kind::Integer, 1, 100), // lint-ok: %
    followColumn("GOTO", ColumnSpec::Kind::Integer, 1, kFollowTargets),
};
constexpr std::string_view kFollowKeys[] = {"follow.action", "follow.count", "follow.chance", "follow.goto"};
constexpr std::string_view kTrackFollowKeys[] = {"follow.trackAction", "follow.trackCount", "follow.trackChance",
                                                 "follow.trackGoto"};
constexpr StripSpec kPatternStrips[] = {patternStrip(0),  patternStrip(1),  patternStrip(2),  patternStrip(3),
                                          patternStrip(4),  patternStrip(5),  patternStrip(6),  patternStrip(7),
                                          patternStrip(8),  patternStrip(9),  patternStrip(10), patternStrip(11),
                                          patternStrip(12), patternStrip(13), patternStrip(14), patternStrip(15)};
constexpr StripSpec kSeqStrip{"SEQ.",
                              {"sceneManager.seq.scene", "sceneManager.seq.pattern", "sceneManager.seq.trackMode",
                               "sceneManager.seq.track", "sceneManager.seq.barLength", ""},
                              0};
constexpr StripSpec kTrackStrip{"TRACK",
                                {"sceneManager.track.mode", "", "follow.trackAction", "follow.trackCount",
                                 "follow.trackChance", "follow.trackGoto"},
                                0};

// --- geometry (scene-manager.md "Layout") --------------------------------------------------------------------------
constexpr RectF kTab(int i) noexcept
{
    return {16, 152 + 118 * static_cast<float>(i), 192, 102};
}
constexpr RectF kCopy{224, 528, 192, 80}, kPaste{432, 528, 192, 80}, kDelete{640, 528, 192, 80},
    kSlot4{864, 528, 192, 80}, kSlot5{1072, 528, 192, 80};
constexpr RectF patternKey(int row, int n) noexcept // row 0 scenes, 1 patterns; n 1–16
{
    return {236 + 64 * static_cast<float>(n - 1), row == 0 ? 184.0f : 320.0f, 56, 88};
}
constexpr RectF trackTabScene(int n) noexcept
{
    return {224 + 64 * static_cast<float>((n - 1) % 8), 328 + 88 * static_cast<float>((n - 1) / 8), 56, 80};
}
constexpr RectF trackCell(int t) noexcept // pad order: 13–16 on top
{
    return {744 + 132 * static_cast<float>((t - 1) % 4), 184 + 80 * static_cast<float>(3 - (t - 1) / 4), 124, 72};
}
constexpr float kGx = 288, kGridW = 960, kRowY0 = 212, kRowH = 18;
constexpr int kMinGridBars = 4, kBeatsPerBar = 4;
constexpr const char* kNumbers[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                    "9", "10", "11", "12", "13", "14", "15", "16"};
constexpr std::string_view kBeatLabels[][kBeatsPerBar] = {
    {"1.1", "1.2", "1.3", "1.4"}, {"2.1", "2.2", "2.3", "2.4"}, {"3.1", "3.2", "3.3", "3.4"},
    {"4.1", "4.2", "4.3", "4.4"}, {"5.1", "5.2", "5.3", "5.4"}, {"6.1", "6.2", "6.3", "6.4"},
    {"7.1", "7.2", "7.3", "7.4"}, {"8.1", "8.2", "8.3", "8.4"},
};
static_assert(std::size(kBeatLabels) == base::kBarsPerPattern);
constexpr RailItemSpec kTabs[] = {{RailItemSpec::Kind::Button, "PATTERN"},
                                  {RailItemSpec::Kind::Button, "SEQ."},
                                  {RailItemSpec::Kind::Button, "TRACK"}};

// --- session state (remembered while the app runs, UID-600 "remembered per project session") ----------------------
using ClipKind = SceneClipboard::Kind;
struct Memory
{
    int tab = 0;
    bool includeSequence = true;
};
Memory& memory()
{
    static Memory m;
    return m;
}

void toast(ScreenHost& shell, std::string_view text)
{
    ToastRequest t;
    t.text.assign(text);
    shell.showToast(std::move(t));
}

std::uint16_t sceneScope(int scene0) noexcept
{
    return static_cast<std::uint16_t>((scene0 & kLastScene) << 4); // the scene bits of a ParamSource scope
}
// The scene's colour index 0–15: scene.colour, its default (-1) = the scene's own number.
int sceneColourIndex(ScreenHost& host, int scene0)
{
    const float c = host.values().spec("scene.colour") != nullptr ? host.values().get("scene.colour", sceneScope(scene0))
                                                                  : -1.0f;
    return c < 0 ? (scene0 & kLastScene) : static_cast<int>(std::lround(c)) & kLastScene;
}
std::uint32_t sceneColour(ScreenHost& host, int scene0)
{
    return theme::trackColour(theme::palette(host.state().skin), sceneColourIndex(host, scene0) + 1);
}

// SCENE BPM popup (scene-manager.md "Popups"): a Message-sized panel 640 × 320, centred: the value in `display`
// (`124.0`, or `---` for no scene BPM) with the stepper's + / − marks, the rotary ±1 BPM (SHIFT ±0.1, SYN-002), a
// vertical drag on the value turns it (8 lpx per detent); OFF clears the field, USE CURRENT takes the project tempo,
// OK (primary, also push) commits, CANCEL / BACK close without a change.
class SceneBpmPopup final : public PopupWidget
{
public:
    static constexpr RectF kPanel{320, 224, 640, 320};
    using Commit = std::function<void(std::optional<double>)>;
    SceneBpmPopup(std::optional<double> bpm, double current, Commit commit)
        : PopupWidget(PopupSpec::Kind::Modal), value_(bpm), current_(current), commit_(std::move(commit))
    {
    }
    RectF bounds() const noexcept override { return place(kPanel); }
    std::optional<double> value() const noexcept { return value_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto b = bounds();
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, 48, "SCENE BPM", true, true, true);
        const RectF field = valueRect();
        dl.fill(field, p.surface2, tk::radiusM);
        if (value_)
            text_.format("%.1f", *value_);
        else
            text_.set("---");
        dl.text(field.x + field.w / 2, CapMid{field.y + field.h / 2}, Align::Centre, TextStyleId::Display,
                value_ ? p.text1 : p.text2, text_.view());
        dl.text(field.x + field.w - 32, field.y + 24, Align::Centre, TextStyleId::Title, p.text2, "+");
        dl.text(field.x + field.w - 32, field.y + field.h - 24, Align::Centre, TextStyleId::Title, p.text2,
                "\xE2\x88\x92");
        draw::focusRing(dl, p, field, tk::radiusM); // the value has the focus (default focus)
        static constexpr std::string_view labels[4] = {"OFF", "USE CURRENT", "CANCEL", "OK"};
        for (int i = 0; i < 4; ++i)
            Button::draw(dl, ctx, button(i),
                         {labels[i], i == 3 ? ButtonStyle::Primary : ButtonStyle::Plain, false, pressed_ == i});
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        const bool fine = state != nullptr && state->shift;
        if (e.control == hal::Control::Selector && e.kind == hal::ControlEvent::Kind::Turn)
        {
            step(e.value, fine);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == hal::ControlEvent::Kind::Press)
        {
            finish(3);
            return true;
        }
        if (e.control == hal::Control::Back && e.kind == hal::ControlEvent::Kind::Press)
        {
            cancel();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDrag && dragging_) // a vertical drag on the value turns it
        {
            const int detents = static_cast<int>((dragY_ - y) / (8 * touch::kToCanvas));
            if (detents != 0)
            {
                step(detents, fine);
                dragY_ -= static_cast<float>(detents) * 8 * touch::kToCanvas;
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            dragging_ = false;
            pressed_ = -1;
            return true;
        }
        if (e.value != touch::kDown)
            return true;
        const auto b = bounds();
        if (y < b.y + 48 && x >= b.x + b.w - 56)
        {
            cancel(); // ✕
            return true;
        }
        const RectF field = valueRect();
        if (contains(field, x, y))
        {
            if (x >= field.x + field.w - 64) // the stepper's + / − halves
                step(y < field.y + field.h / 2 ? 1 : -1, fine);
            dragging_ = true;
            dragY_ = y;
            return true;
        }
        for (int i = 0; i < 4; ++i)
            if (contains(button(i), x, y))
            {
                pressed_ = i;
                finish(i);
            }
        return true; // a tap outside: ignored (modal)
    }

private:
    RectF valueRect() const noexcept
    {
        const auto b = bounds();
        return {b.x + 24, b.y + 72, b.w - 48, 144};
    }
    RectF button(int i) const noexcept
    {
        const auto b = bounds();
        const float w = (b.w - 48 - 3 * 8) / 4;
        return {b.x + 24 + (w + 8) * static_cast<float>(i), b.y + b.h - 72, w, 48};
    }
    void step(int detents, bool fine)
    {
        const double base = value_ ? *value_ : current_;
        const double v = std::clamp(base + detents * (fine ? 0.1 : 1.0), 20.0, 300.0);
        value_ = std::round(v * 10.0) / 10.0;
    }
    void finish(int i)
    {
        switch (i)
        {
        case 0:
            value_.reset(); // OFF
            return;
        case 1:
            value_ = std::round(current_ * 10.0) / 10.0; // USE CURRENT
            return;
        case 2:
            cancel();
            return;
        default:
            closed = true;
            if (commit_)
                commit_(value_);
            return;
        }
    }

    std::optional<double> value_;
    double current_;
    Commit commit_;
    int pressed_ = -1;
    bool dragging_ = false;
    float dragY_ = 0;
    mutable FixedText<12> text_;
};

class SceneManagerBody final : public Widget, public RailOwner, public StripOwner, public LeaveGuard
{
public:
    explicit SceneManagerBody(const BodyArgs& a)
        : shell_(a.host), state_(a.host != nullptr ? &a.host->state() : nullptr)
    {
        if (state_ != nullptr)
        {
            focusScene_ = state_->scene;
            focusPattern_ = state_->pattern;
            seqScene_ = focusScene_ - 1;
            seqPattern_ = focusPattern_ - 1;
            seqTrack_ = state_->selectedTrack - 1;
        }
        seqOpened_ = memory().tab == 1;
    }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    bool mayLeave(std::string_view target) override
    {
        if (! target.empty())
            return true;
        if (memory().tab == 0 && level_ == 1)
        {
            level_ = 0;
            return false;
        }
        if (memory().tab == 2 && trackFocus_)
        {
            trackFocus_ = false;
            return false;
        }
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& data = view();
        switch (memory().tab)
        {
        case 0: drawPatternTab(dl, ctx, data); break;
        case 1: drawSeqTab(dl, ctx, data); break;
        default: drawTrackTab(dl, ctx, data); break;
        }
    }
    bool dirty(double nowMs) const override
    {
        const int tab = memory().tab;
        if (tab == 0)
            return pendingSwitch(view(), nowMs) != drawnSwitch_;
        return tab == 1 && shownPlayStep(view()) != drawnPlayStep_;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr || state_ == nullptr)
            return false;
        auto& mem = memory();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (state_->shift) // SHIFT + rotary changes the tab (our choice)
            {
                const int target = std::clamp(mem.tab + e.value, 0, 2);
                // Visiting SEQ initializes its selection, even when the same turn continues to TRACK.
                const int step = target > mem.tab ? 1 : -1;
                while (mem.tab != target)
                    setTab(mem.tab + step);
                return true;
            }
            if (mem.tab == 0)
            {
                if (level_ == 0)
                    focusScene(std::clamp(focusScene_ + e.value, 1, base::kScenes));
                else
                    focusPattern_ = std::clamp(focusPattern_ + e.value, 1, base::kPatterns);
                return true;
            }
            if (mem.tab == 2)
            {
                if (trackFocus_ && ! trackAll_)
                    chosenTrack_ = std::clamp(chosenTrack_ + e.value, 1, base::kTracks);
                else
                    focusScene(std::clamp(focusScene_ + e.value, 1, base::kScenes));
                return true;
            }
            if (mem.tab == 1)
            {
                if (seqMoveTrack_ && ! seqAll_)
                    seqTrack_ = std::clamp(seqTrack_ + e.value, 0, base::kTracks - 1);
                else
                {
                    const int bars = seqGridBars();
                    const auto [start, length] = seqSelection(bars);
                    seqStartBar_ = std::clamp(start + e.value, 0, bars - length);
                }
                return true;
            }
            return false;
        }
        // COPY / PASTE / DELETE from the keyboard (UI-102: ext.copy, ext.paste, ext.clear = Cmd+C, Cmd+V, Delete), as
        // the buttons: disabled buttons do nothing; SHIFT + PASTE swaps.
        if (e.kind == Kind::Press
            && (e.control == hal::Control::ExtCopy || e.control == hal::Control::ExtPaste || e.control == hal::Control::ExtClear))
        {
            const auto b = buttons(view().clipboard);
            if (e.control == hal::Control::ExtCopy && b[0])
                copy();
            else if (e.control == hal::Control::ExtPaste && b[1])
                paste();
            else if (e.control == hal::Control::ExtClear && b[2])
                remove();
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (mem.tab == 0)
                enter();
            else if (mem.tab == 1 && ! seqAll_)
                seqMoveTrack_ = ! seqMoveTrack_;
            else if (mem.tab == 2 && ! trackAll_)
            {
                trackFocus_ = ! trackFocus_;
                if (trackFocus_ && chosenTrack_ == 0)
                    chosenTrack_ = state_->selectedTrack;
            }
            return true;
        }
        if (hal::isPad(e.control) && e.kind == Kind::Press)
        {
            if (mem.tab == 1 && ! seqAll_)
                seqTrack_ = hal::indexOf(e.control) - 1;
            else if (mem.tab == 2 && ! trackAll_)
            {
                trackFocus_ = true;
                chosenTrack_ = hal::indexOf(e.control);
            }
            return true; // the tabs' own track only: the selection is the pad mode's (surface/PadModes, TRACK mode)
        }
        if (touch::isTouch(e))
        {
            if (e.value == touch::kDown)
            {
                draggingSelection_ = false;
                return tap(touch::x(e), touch::y(e));
            }
            if (e.value == touch::kDrag && draggingSelection_)
            {
                selectSeqCell(touch::x(e), touch::y(e));
                return true;
            }
            draggingSelection_ = false; // up
            return true;
        }
        return false;
    }

private:
    // ---- state ----
    const SceneManagerView& view() const
    {
        static const SceneManagerView empty;
        const auto* data = shell_ != nullptr ? shell_->viewAs<SceneManagerView>("sceneManager") : nullptr;
        return data != nullptr ? *data : empty;
    }
    static const SceneSlot* slot(const SceneManagerView& data, int scene0)
    {
        return scene0 >= 0 && scene0 < static_cast<int>(data.scenes.size())
                   ? &data.scenes[static_cast<std::size_t>(scene0)]
                   : nullptr;
    }
    static const ScenePattern* patternOf(const SceneSlot* scene, int pattern0)
    {
        return scene != nullptr ? &scene->patterns[static_cast<std::size_t>(pattern0 & kLastPattern)] : nullptr;
    }
    static int patternLength(const ScenePattern* pattern) { return pattern != nullptr ? pattern->length : kStepsPerBar; }
    std::string_view sceneName(int scene0) const
    {
        const auto* sc = slot(view(), scene0);
        return sc != nullptr ? sc->name : std::string_view {};
    }
    struct PendingSwitch
    {
        int scene = 0, pattern = 0; // 1-based, zero when there is no switch queued
        bool lit = false;
        bool operator==(const PendingSwitch&) const = default;
    };

    PendingSwitch pendingSwitch(const SceneManagerView& data, double nowMs) const
    {
        if (data.pendingPattern < 0)
            return {};
        return {data.pendingScene >= 0 ? data.pendingScene + 1 : state_->scene, data.pendingPattern + 1,
                std::fmod(nowMs, 500.0) < 250.0}; // 2 Hz (UID-602)
    }

    std::array<bool, 3> buttons(const SceneClipboard& clip) const // COPY, PASTE, DELETE enabled
    {
        switch (memory().tab)
        {
        case 0:
            return {true, clip.kind == (level_ == 0 ? ClipKind::Scene : ClipKind::Pattern), true};
        case 1:
            return {true, clip.kind == ClipKind::Sequence && seqAll_ == (clip.track < 0), true};
        default:
        {
            const bool selected = trackAll_ || chosenTrack_ > 0;
            return {selected, selected && clip.kind == ClipKind::Track && trackAll_ == (clip.track < 0), selected};
        }
        }
    }
    // Runs `c` and toasts `text` when the domain took it (EDT-004).
    void apply(const UiCommand& c, std::string_view text)
    {
        if (shell_->command(c))
            toast(*shell_, text);
    }
    static int at(int scene0, int pattern0) noexcept { return scene0 * base::kPatterns + pattern0; }
    int seqGridBars() const
    {
        return std::max(kMinGridBars, base::barCount(patternLength(patternOf(slot(view(), seqScene_), seqPattern_))));
    }
    int seqEditTrack() const { return seqAll_ ? -1 : seqTrack_; }

    std::pair<int, int> seqSelection(int bars) const // 0-based first bar, number of bars
    {
        const int length = std::min(seqBars_, bars);
        return {std::clamp(seqStartBar_, 0, bars - length), length};
    }

    void selectSeqCell(float x, float y)
    {
        const int bars = seqGridBars();
        const auto length = seqSelection(bars).second;
        const float barWidth = kGridW / static_cast<float>(bars);
        seqStartBar_ = std::clamp(static_cast<int>((x - kGx) / barWidth), 0, bars - length);
        if (! seqAll_ && y >= kRowY0)
            seqTrack_ = std::clamp(static_cast<int>((y - kRowY0) / kRowH), 0, base::kTracks - 1);
    }

    const StripSpec* contextualStrip() const override
    {
        switch (memory().tab)
        {
        case 0: return &kPatternStrips[(focusScene_ - 1) & kLastScene];
        case 1: return &kSeqStrip;
        default: return &kTrackStrip;
        }
    }

    // --- StripOwner: FOLLOW ACTIONS of the focused scene / pattern, the chosen track ------------------------------
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        for (std::size_t i = 0; i < std::size(kFollowKeys); ++i)
        {
            if (key == kFollowKeys[i])
                return &kFollowColumns[i];
            if (key == kTrackFollowKeys[i])
                return &kTrackFollowColumns[i];
        }
        return sceneManagerColumn(key);
    }
    // What a FOLLOW column edits: the rule (−2 the focused scene's, −1 the focused pattern's, 0–15 the chosen track's,
    // −3 none: no track chosen), the field (−1 = not a FOLLOW column) and the pattern (`at`) of the command.
    struct FollowTarget
    {
        int rule = -3, field = -1, at = 0;
    };
    FollowTarget followTarget(const ColumnSpec* spec) const
    {
        FollowTarget f;
        if (state_ == nullptr)
            return f;
        for (int i = 0; i < static_cast<int>(std::size(kFollowColumns)); ++i)
            if (spec == &kFollowColumns[i])
            {
                f.field = i;
                f.rule = level_ == 0 ? -2 : -1;
                f.at = at(focusScene_ - 1, focusPattern_ - 1);
            }
            else if (spec == &kTrackFollowColumns[i])
            {
                f.field = i;
                f.rule = ! trackAll_ && chosenTrack_ > 0 ? chosenTrack_ - 1 : -3;
                f.at = at(focusScene_ - 1, (state_->pattern - 1) & kLastPattern);
            }
        return f;
    }
    FollowRuleView followRule(const FollowTarget& f) const
    {
        if (f.rule == -2)
        {
            const auto* sc = slot(view(), focusScene_ - 1);
            return sc != nullptr ? sc->follow : FollowRuleView {};
        }
        const auto* pt = patternOf(slot(view(), f.at / base::kPatterns), f.at & kLastPattern);
        if (pt == nullptr || f.rule < -2)
            return {};
        return f.rule < 0 ? pt->follow : pt->trackFollow[static_cast<std::size_t>(f.rule)];
    }
    bool followColumnModel(ParamColumnModel& c) const
    {
        const auto f = followTarget(c.spec);
        if (f.field < 0)
            return false;
        auto& text = followText_[static_cast<std::size_t>(f.field)];
        if (f.rule < -2)
        {
            text.set("--"); // no track chosen
            c.valueText = text.view();
            c.disabled = true;
            return true;
        }
        const auto r = followRule(f);
        switch (f.field)
        {
        case kFieldAction:
            text.set(kFollowNames[std::clamp(static_cast<int>(r.action), 0, kFollowActions - 1)]);
            c.value = r.action;
            break;
        case kFieldCount:
            if (f.rule == -2) // a scene counts plays or bars
                text.format("%d %s%s", r.count, r.bars ? "BAR" : "PLAY", r.count == 1 ? "" : "S");
            else
                text.format("x%d", r.count);
            c.value = r.count;
            break;
        case kFieldChance:
            text.format("%d%%", r.chance);
            c.value = r.chance;
            break;
        default:
            text.format("%02d", r.target + 1);
            c.value = static_cast<float>(r.target + 1);
            break;
        }
        c.valueText = text.view();
        c.stepped = true;
        c.disabled = f.field != kFieldAction && (r.action == 0 || (f.field == kFieldTarget && r.action != kFollowGoto));
        return true;
    }
    bool followTurn(const ColumnSpec& spec, int detents)
    {
        const auto f = followTarget(&spec);
        if (f.field < 0)
            return false;
        if (f.rule < -2)
            return true; // no track chosen
        const auto r = followRule(f);
        const auto send = [&](int field, int value) {
            shell_->command({"follow.set", f.at, f.rule, field << kFieldShift | value});
        };
        switch (f.field)
        {
        case kFieldAction:
            send(kFieldAction, static_cast<int>(spec.clamp(static_cast<float>(r.action + detents))));
            break;
        case kFieldCount:
            if (f.rule == -2)
            {
                // One knob: 1–64 PLAYS, then on to 1–64 BARS.
                const int v = std::clamp((r.bars ? kFollowMaxCount : 0) + r.count - 1 + detents, 0,
                                         2 * kFollowMaxCount - 1);
                if ((v >= kFollowMaxCount) != r.bars)
                    send(kFieldUnit, v >= kFollowMaxCount ? 1 : 0);
                send(kFieldCount, v % kFollowMaxCount + 1);
            }
            else
                send(kFieldCount, std::clamp(r.count + detents, 1, kFollowMaxCount));
            break;
        case kFieldChance: send(kFieldChance, std::clamp(r.chance + detents, 1, 100)); break; // lint-ok: %
        default: send(kFieldTarget, std::clamp(r.target + detents, 0, kFollowTargets - 1)); break;
        }
        return true;
    }

    // --- StripOwner: NAME / COLOR of the focused scene (UID-609) -------------------------------------------------
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (c.spec == nullptr || shell_ == nullptr || followColumnModel(c))
            return;
        if (memory().tab == 1)
        {
            const int selected[] = {seqScene_, seqPattern_, seqAll_ ? 1 : 0, seqTrack_};
            c.value = static_cast<float>(column0 == 4 ? seqSelection(seqGridBars()).second - 1 : selected[column0]);
            c.stepped = true;
            if (column0 == 3 && seqAll_)
                c.disabled = true;
            return;
        }
        if (memory().tab == 2)
        {
            c.value = trackAll_ ? 1.0f : 0.0f;
            c.stepped = true;
            return;
        }
        if (column0 == kNameColumn)
        {
            const auto name = sceneName(focusScene_ - 1);
            c.valueText = name.empty() ? std::string_view("---") : name;
            c.value = 0;
        }
        else if (column0 == kColourColumn)
        {
            const int colour = sceneColourIndex(*shell_, focusScene_ - 1);
            colourText_.format("#%02d", colour + 1);
            c.valueText = colourText_.view();
            c.value = static_cast<float>(colour);
            c.stepped = true;
        }
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool) override
    {
        if (shell_ == nullptr)
            return false;
        if (followTurn(spec, detents))
            return true;
        if (memory().tab == 1)
        {
            switch (column0)
            {
            case 0: seqScene_ = std::clamp(seqScene_ + detents, 0, kLastScene); break;
            case 1: seqPattern_ = std::clamp(seqPattern_ + detents, 0, kLastPattern); break;
            case 2:
                seqAll_ = detents > 0;
                if (seqAll_)
                    seqMoveTrack_ = false;
                break;
            case 3: seqTrack_ = std::clamp(seqTrack_ + detents, 0, base::kTracks - 1); break;
            case 4: // one bar a click, up to the bars the grid shows
            {
                const int bars = seqGridBars();
                seqBars_ = std::clamp(seqSelection(bars).second + detents, 1, bars);
                break;
            }
            default: return false;
            }
            seqStartBar_ = seqSelection(seqGridBars()).first;
            return true;
        }
        if (memory().tab == 2)
        {
            trackAll_ = detents > 0;
            return true;
        }
        if (column0 == kNameColumn)
        {
            askName(); // turning NAME opens the name dialog
            return true;
        }
        if (column0 != kColourColumn)
            return false;
        if (shell_->values().spec("scene.colour") != nullptr)
            shell_->values().set("scene.colour", sceneScope(focusScene_ - 1),
                                 static_cast<float>(std::clamp(sceneColourIndex(*shell_, focusScene_ - 1) + detents, 0,
                                                               kLastScene)));
        return true;
    }

    void setTab(int t)
    {
        if (t == 1 && ! seqOpened_)
        {
            seqScene_ = focusScene_ - 1;
            seqPattern_ = focusPattern_ - 1;
            seqTrack_ = state_->selectedTrack - 1;
            seqOpened_ = true;
        }
        if (memory().tab != t)
        {
            memory().tab = t;
            level_ = 0;
            trackFocus_ = false;
        }
    }

    void focusScene(int scene)
    {
        if (scene == focusScene_)
            return;
        focusScene_ = scene;
        focusPattern_ = scene == state_->scene ? state_->pattern : 1;
    }

    // ---- PATTERN tab actions ----
    void enter()
    {
        if (level_ == 0)
        {
            level_ = 1;
            focusPattern_ = focusScene_ == state_->scene ? state_->pattern : 1;
            return;
        }
        commit(focusScene_, focusPattern_);
    }
    void commit(int scene, int pattern)
    {
        if (! shell_->command({"scene.queue", scene - 1, pattern - 1}))
        {
            toast(*shell_, "Scene or pattern switch unavailable");
            return;
        }
        if (! state_->playing || ! view().queueHandled)
        {
            state_->scene = scene;
            state_->pattern = pattern;
        }
    }

    void copy()
    {
        char text[64];
        switch (memory().tab)
        {
        case 0:
            if (level_ == 0)
            {
                std::snprintf(text, sizeof text, "Scene %d copied", focusScene_);
                apply({"scene.copy", focusScene_ - 1}, text);
            }
            else
            {
                std::snprintf(text, sizeof text, "Pattern %d copied", focusPattern_);
                apply({"pattern.copy", focusScene_ - 1, focusPattern_ - 1}, text);
            }
            return;
        case 1:
        {
            const auto [start, len] = seqSelection(seqGridBars());
            std::snprintf(text, sizeof text, "%d bar%s copied", len, len == 1 ? "" : "s");
            apply({"steps.copy", at(seqScene_, seqPattern_), seqEditTrack(),
                   (start * kStepsPerBar << 8) | len * kStepsPerBar}, text);
            return;
        }
        default:
            if (trackAll_)
                std::snprintf(text, sizeof text, "All tracks copied");
            else
                std::snprintf(text, sizeof text, "Track %d copied", chosenTrack_);
            apply({"track.copy", focusScene_ - 1, trackAll_ ? -1 : chosenTrack_ - 1, memory().includeSequence ? 1 : 0},
                  text);
            return;
        }
    }

    void pasteSlot(int scene, int pattern, std::string feedback)
    {
        const auto& data = view();
        const auto* dst = slot(data, scene);
        const bool whole = pattern < 0;
        const auto go = [h = shell_, scene, pattern, whole, copy = data.copyNumber,
                         revision = dst ? dst->revision : 0, feedback = std::move(feedback)] {
            const auto* now = h->viewAs<SceneManagerView>("sceneManager");
            const auto* current = now ? slot(*now, scene) : nullptr;
            if (! current || current->revision != revision || now->copyNumber != copy ||
                now->clipboard.kind != (whole ? ClipKind::Scene : ClipKind::Pattern))
                return toast(*h, "Data changed. Paste again.");
            const bool ok = whole ? h->command({"scene.paste", scene})
                                  : h->command({"pattern.paste", scene, pattern});
            if (ok)
                toast(*h, feedback);
            else
                toast(*h, whole ? "Scene unchanged" : "Pattern unchanged");
        };
        if (data.occupied && ! data.occupied(scene, pattern))
            return go();
        const auto target = whole ? "Scene " + std::to_string(scene + 1)
                                  : "Pattern " + std::to_string(pattern + 1) + " in scene " + std::to_string(scene + 1);
        confirm(*shell_, whole ? "PASTE SCENE" : "PASTE PATTERN",
                target + " already has data. Overwrite it?", "OVERWRITE", go);
    }

    void paste()
    {
        const auto clip = view().clipboard;
        char text[64];
        switch (clip.kind)
        {
        case ClipKind::Scene:
            if (state_->shift && clip.scene != focusScene_ - 1) // SHIFT + PASTE swaps (EDT-002; our choice)
            {
                std::snprintf(text, sizeof text, "Scene %d swapped with scene %d", clip.scene + 1, focusScene_);
                apply({"scene.swap", clip.scene, focusScene_ - 1}, text);
                return;
            }
            std::snprintf(text, sizeof text, "Scene %d pasted to scene %d", clip.scene + 1, focusScene_);
            pasteSlot(focusScene_ - 1, -1, text);
            return;
        case ClipKind::Pattern:
            if (state_->shift)
            {
                std::snprintf(text, sizeof text, "Pattern %d swapped", focusPattern_);
                apply({"pattern.swap", at(clip.scene, clip.pattern), at(focusScene_ - 1, focusPattern_ - 1)}, text);
                return;
            }
            std::snprintf(text, sizeof text, "Pattern %d pasted to scene %d", focusPattern_, focusScene_);
            pasteSlot(focusScene_ - 1, focusPattern_ - 1, text);
            return;
        case ClipKind::Sequence:
        {
            const auto start = seqSelection(seqGridBars()).first;
            // One track onto another (the SEQ. track), all tracks onto all; wraps at the pattern length (EDT-005).
            std::snprintf(text, sizeof text, "Sequence pasted to scene %d, pattern %d", seqScene_ + 1,
                          seqPattern_ + 1);
            apply({"steps.paste", at(seqScene_, seqPattern_), seqEditTrack(), start * kStepsPerBar},
                  text);
            return;
        }
        case ClipKind::Track:
        {
            const int scene = focusScene_ - 1, track = trackAll_ ? -1 : chosenTrack_ - 1;
            auto go = [this, scene, track]
            {
                // Paste uses the copy's INCLUDE SEQUENCE setting.
                apply({"track.paste", scene, track, 1},
                      track < 0 ? "All tracks pasted" : "Track pasted");
            };
            if (track < 0 || trackHasContent(slot(view(), scene), track))
            {
                char line[64];
                if (track < 0)
                    std::snprintf(line, sizeof line, "Replace all tracks of scene %d?", scene + 1);
                else
                    std::snprintf(line, sizeof line, "Replace track %d of scene %d?", track + 1, scene + 1);
                confirm(*shell_, "PASTE TRACK", line, "REPLACE", go);
            }
            else
                go();
            return;
        }
        case ClipKind::None:
            return;
        }
    }

    void remove() // EDT-012: delete = reset the slot to its default, undoable
    {
        switch (memory().tab)
        {
        case 0:
            if (level_ == 0)
            {
                const int scene = focusScene_ - 1;
                char line[64];
                std::snprintf(line, sizeof line, "Delete scene %d and its %d patterns?", focusScene_,
                              base::kPatterns);
                confirm(*shell_, "DELETE SCENE", line, "DELETE",
                        [this, scene]
                        {
                            char t[48];
                            std::snprintf(t, sizeof t, "Scene %d deleted", scene + 1);
                            apply({"scene.delete", scene}, t);
                        });
                return;
            }
            {
                const int scene = focusScene_ - 1, pattern = focusPattern_ - 1;
                auto go = [this, scene, pattern]
                {
                    char t[48];
                    std::snprintf(t, sizeof t, "Pattern %d deleted", pattern + 1);
                    apply({"pattern.delete", scene, pattern}, t);
                };
                if (state_->playing && focusScene_ == state_->scene && focusPattern_ == state_->pattern)
                {
                    char line[64];
                    std::snprintf(line, sizeof line, "Delete pattern %d? It is playing.", focusPattern_);
                    confirm(*shell_, "DELETE PATTERN", line, "DELETE", go); // UI-287
                }
                else
                    go(); // undoable at once (UID-605)
            }
            return;
        case 1:
        {
            const auto [start, len] = seqSelection(seqGridBars());
            apply({"steps.delete", at(seqScene_, seqPattern_), seqEditTrack(),
                   (start * kStepsPerBar << 8) | len * kStepsPerBar},
                  "Sequence deleted");
            return;
        }
        default:
        {
            const int scene = focusScene_ - 1, track = trackAll_ ? -1 : chosenTrack_ - 1;
            const bool withSequence = memory().includeSequence;
            char line[64];
            if (track < 0)
                std::snprintf(line, sizeof line, "Reset all tracks of scene %d?", scene + 1);
            else
                std::snprintf(line, sizeof line, "Reset track %d of scene %d to defaults?", track + 1, scene + 1);
            confirm(*shell_, "DELETE TRACK", line, "RESET",
                    [this, scene, track, withSequence]
                    {
                        apply({"track.delete", scene, track, withSequence ? 1 : 0},
                              track < 0 ? "All tracks reset" : "Track reset");
                    });
            return;
        }
        }
    }

    static void confirm(ScreenHost& host, std::string_view title, std::string_view line, std::string_view action,
                        std::function<void()> run)
    {
        MessageRequest r;
        r.icon = glyph::Kind::Caution;
        r.title.assign(title);
        r.lines = {std::string(line)};
        r.buttons = {{"CANCEL", ButtonStyle::Plain}, {std::string(action), ButtonStyle::Destructive}};
        r.defaultButton = 0; // destructive: CANCEL first (popups-and-feedback.md)
        r.onResult = [run = std::move(run)](int button)
        {
            if (button == 1)
                run();
        };
        host.showMessage(std::move(r));
    }

    void sceneBpm()
    {
        const int scene = focusScene_ - 1;
        const bool has = shell_->values().spec("scene.bpm") != nullptr;
        const float b = has ? shell_->values().get("scene.bpm", sceneScope(scene)) : 0.0f;
        const std::optional<double> bpm = b > 0 ? std::optional<double>(static_cast<double>(b)) : std::nullopt;
        const double current = shell_->values().spec("project.tempo") != nullptr
                                   ? static_cast<double>(shell_->values().get("project.tempo", 0))
                                   : 120.0;
        shell_->showPopup(std::make_unique<SceneBpmPopup>(bpm, current,
                                                          [h = shell_, scene](std::optional<double> v)
                                                          {
                                                              if (h->values().spec("scene.bpm") != nullptr)
                                                                  h->values().set("scene.bpm", sceneScope(scene),
                                                                                  v ? static_cast<float>(*v) : 0.0f);
                                                          }));
    }

    // --- RailOwner: the three tabs are the shell's rail items, drawn as RailTabs (scene-manager.md) ---
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        setTab(std::clamp(index, 0, 2)); // tabs act on the first tap
        return true;
    }
    bool railRect(int index, const RailItemSpec&, RectF& rect) const override
    {
        rect = kTab(index);
        return true;
    }
    bool railActivationKeepsFocus() const override { return false; }
    bool railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto r = kTab(index);
        const bool sel = index == memory().tab;
        dl.fill(r, sel ? p.accentWeak : p.surface2, tk::radiusM);
        if (sel)
            dl.fill({r.x, r.y + 16, 3, 70}, p.accent, 1);
        dl.text(r.x + r.w / 2, r.y + 52, Align::Centre, TextStyleId::Label, sel ? p.text1 : p.text2, item.label);
        if (st.focused)
            draw::focusRing(dl, p, r, tk::radiusM);
        return true;
    }
    bool railFocusEnter() override { return true; } // past the last tab: the keys get the rotary again

    void file()
    {
        const auto* project = shell_->viewAs<ProjectView>("project");
        if (project == nullptr || project->source == nullptr)
        {
            toast(*shell_, "Scene storage unavailable");
            return;
        }
        const int scene = focusScene_ - 1;
        auto& source = *project->source;
        ListRequest r;
        r.title = "FILE";
        r.items = {{"EXPORT SCENE", {}, {}, 0}, {"IMPORT SCENE", {}, {}, 1}};
        r.onChoose = [this, &source, scene](int, const ListItem& item)
        {
            if (item.value == 0)
                exportScene(source, scene);
            else
                importScene(source, scene);
        };
        shell_->showList(std::move(r));
    }

    void exportScene(ProjectSource& source, int scene)
    {
        DialogRequest r;
        r.title = "EXPORT SCENE";
        r.prompt = "Save scene " + std::to_string(scene + 1) + " as:";
        r.text = source.sceneExportName(scene);
        r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"EXPORT", ButtonStyle::Primary}};
        r.validate = [&source](std::string_view name) { return source.validateName(name); };
        r.onResult = [host = shell_, scene](int button, std::string_view name)
        {
            if (button == 1)
                exportSceneWithProgress(*host, std::string(name), scene);
        };
        shell_->showDialog(std::move(r));
    }

    void importScene(ProjectSource& source, int scene)
    {
        if (const auto why = source.importBlocked(scene); ! why.empty()) // before the list and its question
            return toast(*shell_, why);
        auto cancelled = std::make_shared<bool>(false);
        auto* progress = shell_->showProgress({"FINDING SCENES", {}, true, [cancelled] { *cancelled = true; }});
        if (progress)
            progress->setIndeterminate();
        source.requestList(ProjectSort::Sequence, true, [host = shell_, scene, progress, cancelled](auto rows) {
            if (*cancelled)
                return;
            if (progress)
                progress->done();
            chooseScene(*host, scene, std::move(rows));
        });
    }

    static void chooseScene(ScreenHost& host, int scene, std::vector<ProjectEntry> entries)
    {
        if (entries.empty())
        {
            toast(host, "No scene file to import");
            return;
        }
        ListRequest r;
        r.title = "IMPORT SCENE";
        for (int i = 0; i < static_cast<int>(entries.size()); ++i)
        {
            const auto& entry = entries[static_cast<std::size_t>(i)];
            r.items.push_back({.label = entry.name, .value = i, .detail = entry.location});
        }
        r.onChoose = [&host, scene, entries = std::move(entries)](int, const ListItem& item)
        {
            const auto entry = entries[static_cast<std::size_t>(item.value)];
            const std::string prompt = "Replace scene " + std::to_string(scene + 1) + " with " + entry.name + "?";
            confirm(host, "IMPORT SCENE", prompt, "IMPORT",
                    [&host, scene, entry] { importSceneWithProgress(host, entry, scene); });
        };
        host.showList(std::move(r));
    }

    void askName()
    {
        const int scene = focusScene_ - 1;
        DialogRequest r;
        r.title = "SCENE NAME";
        char prompt[32];
        std::snprintf(prompt, sizeof prompt, "Name of scene %02d:", focusScene_);
        r.prompt = prompt;
        r.text = std::string(sceneName(scene));
        r.hint = "1\xE2\x80\x93"
                 "32 characters";
        r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"OK", ButtonStyle::Primary}};
        r.validate = [](std::string_view t) -> std::string
        { return t.size() > 32 ? "At most 32 characters" : std::string(); };
        r.onResult = [h = shell_, scene](int button, std::string_view text)
        {
            const auto* v = h->viewAs<SceneManagerView>("sceneManager");
            if (button == 1 && v != nullptr && v->setName)
                v->setName(scene, text);
        };
        shell_->showDialog(std::move(r));
    }

    bool tap(float x, float y)
    {
        auto& mem = memory();
        if (contains(kCopy, x, y))
        {
            if (buttons(view().clipboard)[0])
                copy();
            return true;
        }
        if (contains(kPaste, x, y))
        {
            if (buttons(view().clipboard)[1])
                paste();
            return true;
        }
        if (contains(kDelete, x, y))
        {
            if (buttons(view().clipboard)[2])
                remove();
            return true;
        }
        if (mem.tab == 0)
        {
            if (contains(kSlot4, x, y))
                sceneBpm();
            else if (contains(kSlot5, x, y))
                file();
            for (int row = 0; row < 2; ++row)
                for (int n = 1; n <= base::kScenes; ++n)
                    if (contains(patternKey(row, n), x, y))
                    {
                        const bool enters = row == 0 && level_ == 0 && focusScene_ == n; // the focused scene (UI-284)
                        level_ = row;
                        if (enters)
                            enter();
                        else if (row == 0)
                            focusScene(n);
                        else // one tap switches, as on stock 1.60
                        {
                            focusPattern_ = n;
                            commit(focusScene_, n);
                        }
                        return true;
                    }
            return true;
        }
        if (mem.tab == 1)
        {
            if (x >= kGx && x < kGx + kGridW && y >= 180 && y < kRowY0 + base::kTracks * kRowH)
            {
                selectSeqCell(x, y);
                draggingSelection_ = true;
            }
            else if (! seqAll_ && x >= 232 && x < kGx && y >= kRowY0 && y < kRowY0 + base::kTracks * kRowH)
                seqTrack_ = static_cast<int>((y - kRowY0) / kRowH);
            return true;
        }
        if (contains(kSlot5, x, y))
        {
            mem.includeSequence = ! mem.includeSequence;
            return true;
        }
        for (int n = 1; n <= base::kScenes; ++n)
            if (contains(trackTabScene(n), x, y))
            {
                focusScene(n);
                trackFocus_ = false;
                return true;
            }
        for (int t = 1; t <= base::kTracks; ++t)
            if (contains(trackCell(t), x, y))
            {
                if (! trackAll_)
                {
                    chosenTrack_ = t;
                    trackFocus_ = true;
                }
                return true;
            }
        return true;
    }

    // ---- drawing ----
    void caption(DrawList& dl, const UiContext& ctx, float x, float y, float w, std::string_view text) const
    {
        const float cw = ctx.measure ? ctx.measure(TextStyleId::Caption, text) : 8.0f * static_cast<float>(text.size());
        draw::captionLine(dl, ctx.palette, x, y, w, text, cw, ctx.palette.bg);
    }

    void drawButtons(DrawList& dl, const UiContext& ctx, const SceneClipboard& clip) const
    {
        const auto b = buttons(clip);
        Button::draw(dl, ctx, kCopy, {"COPY", ButtonStyle::Plain, ! b[0]});
        Button::draw(dl, ctx, kPaste, {"PASTE", ButtonStyle::Plain, ! b[1]});
        Button::draw(dl, ctx, kDelete, {"DELETE", ButtonStyle::Plain, ! b[2]});
    }

    SceneKeyModel sceneKeyModel(int n, bool trackTab, const SceneManagerView& data) const
    {
        const auto* scene = slot(data, n - 1);
        const auto& clip = data.clipboard;
        SceneKeyModel k;
        k.index = n;
        k.colour = sceneColour(*shell_, n - 1);
        k.current = n == (trackTab ? focusScene_ : state_->scene);
        k.hasContent = scene != nullptr && scene->hasContent;
        k.pending = ! trackTab && drawnSwitch_.lit && drawnSwitch_.scene == n && n != state_->scene;
        k.copied = clip.kind == ClipKind::Scene && clip.scene == n - 1;
        k.focused = n == focusScene_ && (trackTab ? ! trackFocus_ : level_ == 0);
        k.trail = ! trackTab && level_ == 1 && n == focusScene_;
        return k;
    }
    SceneKeyModel patternKeyModel(int n, const SceneSlot* scene, std::uint32_t colour,
                                  const SceneManagerView& data) const
    {
        const auto* pattern = patternOf(scene, n - 1);
        const auto& clip = data.clipboard;
        SceneKeyModel k;
        k.index = n;
        k.colour = colour;
        k.current = focusScene_ == state_->scene && n == state_->pattern;
        k.hasContent = pattern != nullptr && pattern->hasContent;
        k.pending = drawnSwitch_.lit && drawnSwitch_.scene == focusScene_ && drawnSwitch_.pattern == n;
        k.copied = clip.kind == ClipKind::Pattern && clip.scene == focusScene_ - 1 && clip.pattern == n - 1;
        k.focused = level_ == 1 && n == focusPattern_;
        return k;
    }

    void drawPatternTab(DrawList& dl, const UiContext& ctx, const SceneManagerView& data) const
    {
        drawnSwitch_ = pendingSwitch(data, ctx.nowMs);
        const auto& p = ctx.palette;
        const auto* scene = slot(data, focusScene_ - 1);
        const auto colour = sceneColour(*shell_, focusScene_ - 1);
        caption(dl, ctx, 224, 168, 1040, "SCENE");
        for (int n = 1; n <= base::kScenes; ++n)
            SceneKey::draw(dl, ctx, patternKey(0, n), sceneKeyModel(n, false, data));
        line_.format("PATTERN \xC2\xB7 SCENE %02d", focusScene_);
        caption(dl, ctx, 224, 304, 1040, line_.view());
        for (int n = 1; n <= base::kPatterns; ++n)
            SceneKey::draw(dl, ctx, patternKey(1, n), patternKeyModel(n, scene, colour, data));
        // Focus info (UID-608).
        const auto name = scene != nullptr ? scene->name : std::string_view {};
        info1_.format("SCENE %02d  %.*s", focusScene_, static_cast<int>(name.size()), name.data());
        dl.text(236, 448, Align::Left, TextStyleId::BodyStrong, p.text1, info1_.view());
        const int len = patternLength(patternOf(scene, focusPattern_ - 1));
        const int bars = (len + kStepsPerBar - 1) / kStepsPerBar;
        const bool pendingHere = drawnSwitch_.scene == focusScene_ && drawnSwitch_.pattern == focusPattern_;
        const char* when = "";
        if (pendingHere)
        {
            char label[16]; // lint-ok: temporary parameter label
            const auto unit = shell_->values().label("project.patternQuantize", 0, label, sizeof label);
            if (unit == "STEP")
                when = "  \xC2\xB7  switching at the next step";
            else if (unit == "BEAT")
                when = "  \xC2\xB7  switching at the next beat";
            else if (unit == "BAR")
                when = "  \xC2\xB7  switching at the next bar";
            else if (unit == "PATTERN")
                when = "  \xC2\xB7  switching at the end of the pattern";
            else
                when = "  \xC2\xB7  switching";
        }
        info2_.format("PATTERN %02d  \xC2\xB7  %d bar%s \xC2\xB7 %d steps%s", focusPattern_, bars, bars == 1 ? "" : "s",
                      len, when);
        dl.text(236, 476, Align::Left, TextStyleId::Body, p.text2, info2_.view());

        drawButtons(dl, ctx, data.clipboard);
        // SCENE BPM selector and FILE.
        dl.fill(kSlot4, p.surface2, tk::radiusM);
        dl.text(kSlot4.x + 96, kSlot4.y + 18, Align::Centre, TextStyleId::Caption, p.text2, "SCENE BPM");
        dl.fill({kSlot4.x + 12, kSlot4.y + 32, 168, 36}, p.surface1, tk::radiusS);
        const float sceneBpmValue =
            shell_->values().spec("scene.bpm") != nullptr ? shell_->values().get("scene.bpm", sceneScope(focusScene_ - 1))
                                                          : 0.0f;
        if (sceneBpmValue > 0)
            bpm_.format("%.1f", static_cast<double>(sceneBpmValue));
        else
            bpm_.set("---");
        dl.text(kSlot4.x + 96, CapMid{kSlot4.y + 50}, Align::Centre, TextStyleId::BodyStrong, p.text2, bpm_.view());
        Button::draw(dl, ctx, kSlot5, {"FILE"});
    }

    // Each row keeps its trigger geometry until its steps, looping state or the pattern length change.
    struct OverviewRow
    {
        base::StepMask steps;
        std::vector<RectF> hits;
    };
    struct OverviewKey
    {
        const ScenePattern* pattern = nullptr;
        std::uint64_t revision = 0;
        std::uint16_t loopingTracks = 0;
        bool operator==(const OverviewKey&) const = default;
    };

    void rebuildOverview(const SceneSlot* sc, const ScenePattern* pat, float stepWidth) const
    {
        const OverviewKey key {pat, pat != nullptr ? pat->revision : 0,
                               sc != nullptr ? sc->loopingTracks : std::uint16_t {}};
        if (key == overviewKey_)
            return;
        const int length = pat != nullptr ? std::clamp(pat->length, 0, base::kStepsPerPattern) : 0;
        const bool lengthChanged = length != overviewLength_;
        const auto changedLoops = key.loopingTracks ^ overviewKey_.loopingTracks;
        overviewKey_ = key;
        overviewLength_ = length;
        for (std::size_t track = 0; track < overviewRows_.size(); ++track)
        {
            auto& row = overviewRows_[track];
            const auto steps = pat != nullptr ? pat->triggers[track] : base::StepMask {};
            const auto bit = 1u << track;
            if (! lengthChanged && (changedLoops & bit) == 0 && steps == row.steps)
                continue;
            row.steps = steps;
            row.hits.clear();
            if (steps.none())
                continue;
            const bool loop = (key.loopingTracks & bit) != 0;
            const float ry = kRowY0 + static_cast<float>(track) * kRowH;
            for (int st = 0; st < length; ++st)
            {
                if (! steps[st])
                    continue;
                float w = stepWidth - 5;
                if (loop) // loops and long notes span to the next trigger (or the pattern end)
                {
                    int next = st + 1;
                    while (next < length && ! steps[next])
                        ++next;
                    w = static_cast<float>(next - st) * stepWidth - 4;
                }
                row.hits.push_back({kGx + static_cast<float>(st) * stepWidth + 2, ry + 4, w, 10});
            }
        }
    }

    // The step the marker stands on in the pattern the SEQ. tab shows (0-based), -1 while the engine is on another one.
    int shownPlayStep(const SceneManagerView& data) const
    {
        if (data.playScene != seqScene_ || data.playPattern != seqPattern_)
            return -1;
        return data.playStep < patternLength(patternOf(slot(data, seqScene_), seqPattern_)) ? data.playStep : -1;
    }

    void drawSeqTab(DrawList& dl, const UiContext& ctx, const SceneManagerView& data) const
    {
        const auto& p = ctx.palette;
        const int scene = seqScene_, pattern = seqPattern_;
        // Source label: a strip-tab-shaped trapezoid 216 × 24 (sloped right edge drawn in 2 lpx columns).
        dl.fill({224, 152, 200, 24}, p.surface2);
        for (int i = 0; i < 8; ++i)
            dl.fill({424 + 2 * static_cast<float>(i), 152 + 3 * static_cast<float>(i) + 1.5f, 2,
                     24 - 3 * static_cast<float>(i) - 1.5f},
                    p.surface2);
        line_.format("SCENE %02d \xC2\xB7 PATTERN %02d", scene + 1, pattern + 1);
        dl.text(236, 164, Align::Left, TextStyleId::Caption, p.text2, line_.view());
        draw::plotPanel(dl, p, {224, 176, 1040, 336}, tk::radiusM);
        const auto* sc = slot(data, scene);
        const auto* pt = patternOf(sc, pattern);
        const int bars = base::barCount(patternLength(pt)), gridBars = std::max(kMinGridBars, bars);
        const float barWidth = kGridW / static_cast<float>(gridBars), beatWidth = barWidth / kBeatsPerBar;
        for (int bar = 0; bar < gridBars; ++bar)
        {
            const float bx = kGx + barWidth * static_cast<float>(bar);
            const bool lit = bar < bars;
            dl.fill({bx, 180, barWidth, 28}, lit ? p.surface3 : p.surface2);
            for (int beat = 0; beat < kBeatsPerBar; ++beat)
            {
                const float lx = bx + beatWidth * static_cast<float>(beat);
                dl.text(lx + 6, 194, Align::Left, TextStyleId::Caption,
                        lit ? (beat == 0 ? p.text1 : p.text2) : p.text3, kBeatLabels[bar][beat]);
                if (beat == 0)
                    dl.fill({lx - 1, 212, 2, 288}, p.borderStrong);
                else
                    dl.fill({lx - 0.5f, 212, 1, 288}, p.border);
            }
        }
        dl.fill({kGx + kGridW - 1, 212, 2, 288}, p.borderStrong);
        std::array<std::uint32_t, base::kTracks> ink {};
        for (int t = 1; t <= base::kTracks; ++t)
        {
            const auto track = static_cast<std::size_t>(t - 1);
            const float ry = kRowY0 + static_cast<float>(track) * kRowH;
            const bool has = (sc != nullptr && ((sc->loadedTracks >> track) & 1u) != 0)
                             || (pt != nullptr && pt->triggers[track].any());
            ink[track] = trackInk(p, sc, t - 1);
            dl.fill({232, ry + 2, 32, 14}, has ? ink[track] : trackInk(p, sc, t - 1, true), 3);
            dl.text(248, CapMid{ry + 9}, Align::Centre, TextStyleId::Caption, theme::trackLabelInk(p, ! has),
                    kNumbers[t - 1]);
            if (t % 2 == 0)
                dl.fill({kGx, ry, kGridW, kRowH}, theme::withOpacity(p.surface2, 0.35f));
        }
        rebuildOverview(sc, pt, barWidth / kStepsPerBar);
        for (std::size_t track = 0; track < overviewRows_.size(); ++track)
            for (const auto& hit : overviewRows_[track].hits)
                dl.fill(hit, ink[track], 2);
        for (int bar = bars; bar < gridBars; ++bar) // beyond the pattern length: 50 % bg over the rows
            dl.fill({kGx + barWidth * static_cast<float>(bar), 212, barWidth, 288}, theme::withOpacity(p.bg, 0.5f));
        drawnPlayStep_ = shownPlayStep(data);
        if (drawnPlayStep_ >= 0) // on the step's left edge, clear of its triggers
            dl.fill({kGx + static_cast<float>(drawnPlayStep_) * barWidth / kStepsPerBar - 1, kRowY0, 2,
                     base::kTracks * kRowH},
                    p.playhead);
        const auto [start, len] = seqSelection(gridBars);
        const RectF selection = seqRect(static_cast<float>(start), static_cast<float>(len), barWidth, seqEditTrack());
        dl.stroke(selection, p.accent, 2, 3);
        dl.fill({selection.x + selection.w - 30, selection.y - 13, 30, 12}, p.accent, 3);
        dl.text(selection.x + selection.w - 15, selection.y - 7, Align::Centre, TextStyleId::Caption, p.onAccent,
                seqMoveTrack_ ? "\xE2\x86\x95" : "\xE2\x80\xB9 \xE2\x80\xBA");
        const auto& clip = data.clipboard;
        if (clip.kind == ClipKind::Sequence && clip.scene == scene && clip.pattern == pattern)
        {
            const float first = static_cast<float>(clip.firstStep) / kStepsPerBar;
            const float count = std::min(static_cast<float>(clip.steps) / kStepsPerBar, static_cast<float>(gridBars) - first);
            if (count > 0)
                ModuleCard::dashedRect(dl, seqRect(first, count, barWidth, clip.track), p.text1);
        }
        drawButtons(dl, ctx, data.clipboard);
    }

    static RectF seqRect(float start, float length, float width, int track)
    {
        const float y = track < 0 ? kRowY0 : kRowY0 + static_cast<float>(track) * kRowH;
        const float height = track < 0 ? base::kTracks * kRowH : kRowH;
        return {kGx + start * width, y, length * width, height};
    }

    static std::uint32_t trackInk(const tk::Palette& p, const SceneSlot* sc, int track, bool dim = false)
    {
        const auto i = static_cast<std::size_t>(track);
        const int colour = sc == nullptr ? track : sc->trackColours[i];
        return theme::trackColour(p, colour + 1, dim);
    }

    static bool trackHasContent(const SceneSlot* scene, int track)
    {
        return scene != nullptr && ((scene->loadedTracks | scene->tracksWithTriggers) & (1u << track)) != 0;
    }

    void drawTrackTab(DrawList& dl, const UiContext& ctx, const SceneManagerView& data) const
    {
        const auto& p = ctx.palette;
        caption(dl, ctx, 224, 312, 504, "SCENE");
        for (int n = 1; n <= base::kScenes; ++n)
            SceneKey::draw(dl, ctx, trackTabScene(n), sceneKeyModel(n, true, data));
        caption(dl, ctx, 744, 168, 520, "TRACK");
        const auto* sc = slot(data, focusScene_ - 1);
        const auto& clip = data.clipboard;
        for (int t = 1; t <= base::kTracks; ++t)
        {
            const auto r = trackCell(t);
            const bool has = trackHasContent(sc, t - 1);
            dl.fill(r, has ? trackInk(p, sc, t - 1) : p.surface2, tk::radiusS);
            dl.text(r.x + 12, r.y + 16, Align::Left, TextStyleId::BodyStrong, has ? theme::trackLabelInk(p) : p.text2,
                    kNumbers[t - 1]);
            if (clip.kind == ClipKind::Track && clip.scene == focusScene_ - 1 && (clip.track < 0 || clip.track == t - 1))
                ModuleCard::dashedRect(dl, {r.x + 4, r.y + 4, r.w - 8, r.h - 8}, p.text1);
            if (trackAll_ || t == chosenTrack_)
            {
                draw::focusRing(dl, p, r, tk::radiusS);
                dl.fill({r.x + 92, r.y + 44, 22, 20}, p.onAccent, tk::radiusXs);
                glyph::line(dl, r.x + 97, r.y + 54, r.x + 101, r.y + 58, 2, p.text1);
                glyph::line(dl, r.x + 101, r.y + 58, r.x + 109, r.y + 50, 2, p.text1);
            }
        }
        drawButtons(dl, ctx, data.clipboard);
        // INCLUDE SEQUENCE: an LED toggle with a two-line label (kit led_toggle).
        const bool on = memory().includeSequence;
        dl.fill(kSlot5, p.surface2, tk::radiusS);
        draw::toggleLamp(dl, p, {kSlot5.x + 12, kSlot5.y + 7, kSlot5.w - 24, 4}, on, p.accent);
        dl.text(kSlot5.x + kSlot5.w / 2, kSlot5.y + kSlot5.h / 2 - 4, Align::Centre, TextStyleId::Label, p.text1,
                "INCLUDE");
        dl.text(kSlot5.x + kSlot5.w / 2, kSlot5.y + kSlot5.h / 2 + 12, Align::Centre, TextStyleId::Label, p.text1,
                "SEQUENCE");
    }

    ScreenHost* shell_;
    UiState* state_;
    int level_ = 0;
    int focusScene_ = 1, focusPattern_ = 1;
    int chosenTrack_ = 0;
    bool trackAll_ = false, trackFocus_ = false;
    int seqScene_ = 0, seqPattern_ = 0, seqTrack_ = 0;
    int seqStartBar_ = 0;
    int seqBars_ = 1; // BAR LENGTH; a shorter grid shows and uses fewer
    bool seqAll_ = false, seqMoveTrack_ = false, seqOpened_ = false;
    bool draggingSelection_ = false;
    mutable PendingSwitch drawnSwitch_;
    mutable int drawnPlayStep_ = -1; // the SEQ. tab's marker
    mutable OverviewKey overviewKey_;
    mutable int overviewLength_ = 0;
    mutable std::array<OverviewRow, base::kTracks> overviewRows_ {};
    mutable FixedText<96> info1_, info2_, line_;
    mutable FixedText<12> bpm_, colourText_;
    mutable std::array<FixedText<12>, 4> followText_ {}; // FOLLOW ACTIONS' value texts, per field ("64 PLAYS")
};

std::unique_ptr<Widget> makeSceneManager(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SceneManagerBody>(a);
}
} // namespace

void registerSceneManager(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SceneManager", &makeSceneManager);
    screens.add(ScreenSpec {.id = "sceneManager",
                            .title = "SCENE MANAGER",
                            .parent = "home",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::Menu,
                            .rail = kTabs,
                            .bodyComponent = "SceneManager",
                            .strip = kPatternStrips[0]});
}
} // namespace gui::screens
