// XY FX: a live effect played on an X/Y pad. The destination is the master, a stereo output pair or a single jack.
//   - left, the effects (the view "xyfx", XyFxView.h); a tap, or a rotary turn, picks one (its X / Y knobs back to
//     the effect's own pair);
//   - centre, the pad (600 × 480, an 8 × 8 grid): a finger on it plays the effect, X right and Y up; the crosshair, a
//     ring and a fading trail follow it, the values ride next to the finger; lifted, the effect fades out unless
//     HOLD keeps the last position. With MARBLE a flick rolls through RELEASE. GRAVITY also lets a tap drop the ball;
//   - right, the output picker, track assignment and the effect's X / Y knobs and their values (the Master FX texts:
//     "2.4 kHz"), the effect's options (FILTER TYPE LPF / HPF / BPF and SLOPE 12 / 24 dB/Oct, DELAY SYNC; kept per
//     effect), DRY / WET and RELEASE (how long the effect rings out after the release, global; tap or drag the bars),
//     HOLD, LIMIT (the safety limiter on the wet signal, on by default; a runaway effect cannot blow out the bus)
//     and STRIP (OFF / XY: the touch strip plays X and Y together along the diagonal, from any screen; tap to
//     toggle).
//   - LOOPER: a REVERSE button in the options' place plays the loop backwards.
//   - two boxes take the rotary, framed in accent like the pad under a finger: EFFECT (the default: turn = the
//     effect, push = HOLD; turning on past the last effect moves to the other box) and the settings (turn = its rows,
//     starting at OUTPUT, push = set: a toggle flips,
//     a value is edited by the turn until the next push, a long option list opens as a list; turning back
//     before its first row returns to EFFECT). A tap on a box takes the focus there.
//   - knob strip: X, Y (each with its knob's name under the value), DRY / WET, RELEASE | X PARAM, Y PARAM (OFF,
//     then the effect's knobs — a pair's second effect's too — walked by the encoder). A knob turn on X or Y plays
//     the effect for a moment (the engine's nudge).
// The xy.* values are the app's (app/views/frame/XyFxViews.cpp): preferences, the pad's position for the session.
#include "gui/screens/xyfx/XyFxView.h"

#include "base/Limits.h"
#include "base/XyTracks.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/xfader/XfaderView.h"
#include "gui/widgets/TrackTile.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kList{16, L::contentTop, 232, L::contentH}, kPad{264, L::contentTop, 600, L::contentH},
    kInfo{880, L::contentTop, 280, L::contentH};
// Let the rim meet the wall at the full parameter range. Use the same
// travel for the finger, launch velocity, trail and crosshair.
constexpr float kBall = 15;
constexpr RectF kTravel{kPad.x + kBall, kPad.y + kBall, kPad.w - 2 * kBall, kPad.h - 2 * kBall};
constexpr RectF kOutputRow{896, 160, 248, 38}, kTracksRow{896, 204, 248, 36};
constexpr int kChoices[] = {base::xy::kOutput, base::xy::kGroupA, base::xy::kGroupB, 0};
constexpr int kFirstTrack = static_cast<int>(std::size(kChoices)), kDone = kFirstTrack + base::kTracks;

RectF assignRect(int item) noexcept
{
    if (item == kDone)
        return {712, 560, 136, 56};
    if (item < kFirstTrack)
        return {280 + 144 * static_cast<float>(item), 200, 136, 48};
    const int t = item - kFirstTrack;
    return {280 + 144 * static_cast<float>(t % 4), 264 + 72 * static_cast<float>(3 - t / 4), 136, 64};
}

constexpr RectF kHoldRow{896, 522, 80, 48}, kLimitRow{980, 522, 80, 48}, kStripRow{1064, 522, 80, 48};
constexpr RectF kMarbleRow{896, 576, 248, 48}, kMarbleHalf{896, 576, 120, 48}, kGravity{1024, 576, 120, 48};
// The info column's rows: X / Y (one line each), up to three options (segments, or ‹ value › past 4 values or when
// the labels do not fit; the same three places for every effect, so nothing moves when the effect changes), the
// DRY / WET and RELEASE bars (a tap or a drag sets them), HOLD, LIMIT and TOUCH STRIP above MARBLE.
constexpr float kXRowY = 260, kYRowY = 290;
constexpr int kOptRows = 3;
constexpr RectF kOptRow[kOptRows] = {{896, 312, 248, 36}, {896, 354, 248, 36}, {896, 396, 248, 36}};
constexpr float kOptSegX = 972; // the segments / the list's arrows from here to 1144
constexpr float kOptArrowW = 40; // a long list: ‹ [value] › — the arrows, the value between opens it
constexpr float kOptLineY = 438;
constexpr RectF kMixBar{896, 446, 248, 32}, kReleaseBar{896, 484, 248, 32}; // caption + bar
// The touch target includes space for the cursor outside the label and both ends of the slider.
constexpr RectF barTarget(RectF bar) noexcept
{
    return {bar.x - 6, bar.y - 5, bar.w + 12, bar.h + 6};
}
// Fit whole rows above the box's bottom. A drag scrolls the list, the rotary keeps the current effect visible, and
// ▲ / ▼ mark further rows.
constexpr float kRowY0 = 184, kRowPitch = 48, kRowH = 44;
constexpr int kListRows = 1 + static_cast<int>((L::contentBottom - 12 - kRowY0 - kRowH) / kRowPitch);
// A finger on the SP-16's resistive panel wanders while it rests and as it lifts: on a unit, two taps in five moved 8 px
// or more up or down and a few more than 20. A touch in the list stays a tap on the row it went down on until it has
// moved kTapSlop up or down; only then does it scroll the list. A lift more than kTapSlop beside the row picks nothing:
// the finger slid away.
constexpr float kScrollStep = kRowPitch, kTapSlop = 40; // canvas units, 25 touchscreen pixels
constexpr double kTrailMs = 450;
constexpr std::uint64_t kPadTickMs = 40, kPulseTicks = 40;

RectF listRow(int i) noexcept // the i-th visible row
{
    return {24, kRowY0 + kRowPitch * static_cast<float>(i), 216, kRowH};
}

class XyFxPanel final : public Widget, public StripOwner, public LeaveGuard
{
public:
    explicit XyFxPanel(const BodyArgs& a) noexcept : host_(a.host) {}

    RectF bounds() const noexcept override { return {16, L::contentTop, 1144, L::contentH}; }

    bool mayLeave(std::string_view target) override
    {
        releasePad();
        if (editing_)
        {
            editing_ = false;
            return ! target.empty();
        }
        if (target.empty() && assigning_)
        {
            assigning_ = false;
            return false;
        }
        return true;
    }
    void cancelInlineEdit() override { editing_ = false; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        drawList(dl, ctx);
        if (assigning_)
            drawAssignment(dl, ctx);
        else
            drawPad(dl, ctx);
        drawInfo(dl, ctx);
    }

    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        if (assigning_ != drawnAssigning_ || selection() != drawnSelection_ || first_ != drawnFirst_ ||
            outputAvailable() != drawnOutputAvailable_)
            return true;
        if (assigning_)
            return trackMask() != drawnMask_ || assignmentRow_ != drawnAssignmentRow_;
        return get("xy.x") != drawnX_ || get("xy.y") != drawnY_ || pulse(nowMs) != drawnPulse_ ||
               trailTick(nowMs) != drawnTrailTick_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (assigning_)
                assignmentRow_ = std::clamp(assignmentRow_ + e.value, 0, kDone);
            else
                turn(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (assigning_)
                choose(assignmentRow_);
            else
                push();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (! barKey_.empty() && (e.value == touch::kDrag || e.value == touch::kUp))
        {
            barTo(x);
            if (e.value == touch::kUp)
                barKey_ = {};
            return true;
        }
        if (listPress_ && (e.value == touch::kDrag || e.value == touch::kUp)) // the list: scroll or pick
        {
            const float dy = y - pressY_;
            if (std::abs(dy) > kTapSlop)
                scrolled_ = true;
            if (scrolled_)
                first_ = clampFirst(pressFirst_ - static_cast<int>(std::lround(dy / kScrollStep)));
            if (e.value == touch::kUp)
            {
                listPress_ = false;
                if (! scrolled_)
                    for (int i = 0; i < kListRows; ++i)
                    {
                        const RectF row = listRow(i);
                        if (contains(row, pressX_, pressY_) && first_ + i < count()) // the row it went down on
                        {
                            if (x >= row.x - kTapSlop && x < row.x + row.w + kTapSlop)
                                selectEffect(first_ + i);
                            break;
                        }
                    }
            }
            return true;
        }
        const double ms = e.timeNs > 0 ? static_cast<double>(e.timeNs) / 1e6 : ctx.nowMs;
        if (e.value == touch::kUp)
        {
            releasePad(ms);
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (touching_)
                moveTo(x, y, ctx.nowMs, ms);
            return touching_;
        }
        if (e.value != touch::kDown)
            return false;
        if (assigning_ && contains(kPad, x, y))
        {
            for (int i = 0; i <= kDone; ++i)
                if (contains(assignRect(i), x, y))
                {
                    choose(i);
                    break;
                }
            return true;
        }
        if (assigning_ && contains(kTracksRow, x, y))
        {
            assigning_ = false;
            return true;
        }
        assigning_ = false;
        if (contains(kPad, x, y))
        {
            touching_ = true;
            latched_ = false;
            strokePoints_ = 0;
            moveTo(x, y, ctx.nowMs, ms); // the position first: the touch then plays it, not the last one
            set("xy.touch", 1.0f);
            return true;
        }
        if (contains(kList, x, y)) // the list: a tap picks, a drag scrolls (decided on the way)
        {
            focusList();
            listPress_ = true;
            scrolled_ = false;
            pressX_ = x;
            pressY_ = y;
            pressFirst_ = first_;
            return true;
        }
        std::array<Row, kMaxRows> rs{};
        const int n = rows(rs);
        for (int i = 0; i < n; ++i)
            if (contains(rs[static_cast<std::size_t>(i)].r, x, y))
            {
                focusInfo(i);
                const auto& row = rs[static_cast<std::size_t>(i)];
                switch (row.kind)
                {
                case RowKind::Output:
                    openOutputList();
                    break;
                case RowKind::Tracks:
                    openAssignment();
                    break;
                case RowKind::Option:
                    tapOption(row.option, x);
                    break;
                case RowKind::Mix:
                case RowKind::Release:
                    barKey_ = row.kind == RowKind::Mix ? "xy.mix" : "xy.release";
                    barTo(x);
                    break;
                case RowKind::Reverse:
                    toggle("xy.reverse");
                    break;
                case RowKind::Hold:
                    toggle("xy.hold");
                    break;
                case RowKind::Limiter:
                    toggle("xy.limiter");
                    break;
                case RowKind::Strip:
                    toggle("xy.strip");
                    break;
                case RowKind::Marble:
                    toggle("xy.marble");
                    break;
                case RowKind::Gravity:
                    cycleGravity();
                    break;
                }
                return true;
            }
        if (contains(kList, x, y))
        {
            focusList();
            return true;
        }
        if (contains(kInfo, x, y))
        {
            focusInfo(infoFocus_ ? row_ : 0);
            return true;
        }
        return contains(bounds(), x, y);
    }

    // --- StripOwner: X / Y read as the effect's knob texts, X / Y PARAM walk the effect's knobs ---
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (host_ == nullptr || info() == nullptr)
            return;
        if (column0 == 0 || column0 == 1)
        {
            const int k = column0 == 0 ? knobX() : knobY();
            c.valueText = knobText(k, get(column0 == 0 ? "xy.x" : "xy.y"), column0);
            c.subReadout = knobLabel(k);
        }
        else if (column0 == 4 || column0 == 5)
        {
            c.valueText = knobLabel(column0 == 4 ? knobX() : knobY());
            c.stepped = true;
        }
    }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        const auto* e = info();
        if ((column0 != 4 && column0 != 5) || e == nullptr)
            return false;
        // The choices in turn: OFF, then the knobs the effect has (empty ones skipped; 6–11 a pair's second effect).
        const int count = static_cast<int>(e->knobs.size()) + 1; // position 0 = OFF, 1 + k = knob k
        int at = (column0 == 4 ? knobX() : knobY()) + 1;
        at = std::clamp(at, 0, count - 1);
        for (int n = 0; n < std::abs(detents); ++n)
            for (int step = 0; step < count; ++step)
            {
                at = (at + (detents > 0 ? 1 : count - 1)) % count;
                if (at == 0 || ! e->knobs[static_cast<std::size_t>(at - 1)].empty())
                    break;
            }
        const int k = at == 0 ? kXyAxisOff : at - 1;
        set(column0 == 4 ? "xy.xParam" : "xy.yParam", static_cast<float>(k));
        return true;
    }

private:
    // The settings rows the rotary walks (and a tap hits), top to bottom.
    enum class RowKind : std::uint8_t
    {
        Output,
        Tracks,
        Option,
        Reverse,
        Mix,
        Release,
        Hold,
        Limiter,
        Strip,
        Marble,
        Gravity
    };
    struct Row
    {
        RowKind kind = RowKind::Mix;
        int option = 0;
        RectF r{};
    };
    static constexpr int kMaxRows = 2 + kOptRows + 7;
    int rows(std::array<Row, kMaxRows>& out) const
    {
        int n = 0;
        out[static_cast<std::size_t>(n++)] = {RowKind::Output, 0, kOutputRow};
        out[static_cast<std::size_t>(n++)] = {RowKind::Tracks, 0, kTracksRow};
        const auto* e = info();
        if (e != nullptr && e->hasReverse)
            out[static_cast<std::size_t>(n++)] = {RowKind::Reverse, 0, kOptRow[0]};
        else if (e != nullptr)
            for (int i = 0; i < e->optionCount && i < kOptRows; ++i)
                out[static_cast<std::size_t>(n++)] = {RowKind::Option, i, kOptRow[i]};
        out[static_cast<std::size_t>(n++)] = {RowKind::Mix, 0, barTarget(kMixBar)};
        out[static_cast<std::size_t>(n++)] = {RowKind::Release, 0, barTarget(kReleaseBar)};
        out[static_cast<std::size_t>(n++)] = {RowKind::Hold, 0, kHoldRow};
        out[static_cast<std::size_t>(n++)] = {RowKind::Limiter, 0, kLimitRow};
        out[static_cast<std::size_t>(n++)] = {RowKind::Strip, 0, kStripRow};
        const bool marble = get("xy.marble") >= 0.5f;
        out[static_cast<std::size_t>(n++)] = {RowKind::Marble, 0, marble ? kMarbleHalf : kMarbleRow};
        if (marble)
            out[static_cast<std::size_t>(n++)] = {RowKind::Gravity, 0, kGravity};
        return n;
    }
    void focusList()
    {
        infoFocus_ = false;
        editing_ = false;
    }
    void focusInfo(int row)
    {
        if (! infoFocus_ || row != row_)
            editing_ = false;
        infoFocus_ = true;
        row_ = std::max(0, row);
    }
    void turn(int detents)
    {
        if (! infoFocus_)
        {
            const int next = effect() + detents;
            if (next >= count() && count() > 0) // on past the last effect: the settings
            {
                selectEffect(count() - 1);
                focusInfo(0);
                return;
            }
            selectEffect(std::clamp(next, 0, std::max(0, count() - 1)));
            return;
        }
        std::array<Row, kMaxRows> rs{};
        const int n = rows(rs);
        row_ = std::clamp(row_, 0, n - 1);
        if (editing_)
        {
            edit(rs[static_cast<std::size_t>(row_)], detents);
            return;
        }
        const int next = row_ + detents;
        if (next < 0) // back before the first row: EFFECT again
        {
            focusList();
            return;
        }
        row_ = std::min(next, n - 1);
    }
    void push()
    {
        if (! infoFocus_)
        {
            toggle("xy.hold");
            return;
        }
        std::array<Row, kMaxRows> rs{};
        const int n = rows(rs);
        row_ = std::clamp(row_, 0, n - 1);
        const auto& row = rs[static_cast<std::size_t>(row_)];
        switch (row.kind)
        {
        case RowKind::Output:
            openOutputList();
            break;
        case RowKind::Tracks:
            openAssignment();
            break;
        case RowKind::Reverse:
            toggle("xy.reverse");
            break;
        case RowKind::Hold:
            toggle("xy.hold");
            break;
        case RowKind::Limiter:
            toggle("xy.limiter");
            break;
        case RowKind::Strip:
            toggle("xy.strip");
            break;
        case RowKind::Marble:
            toggle("xy.marble");
            break;
        case RowKind::Gravity:
            cycleGravity();
            break;
        case RowKind::Option:
            if (asList(row.option))
            {
                openOptionList(row.option);
                break;
            }
            editing_ = ! editing_;
            break;
        case RowKind::Mix:
        case RowKind::Release:
            editing_ = ! editing_;
            break;
        }
    }
    // A turn on the row being edited: an option steps its values, DRY / WET 1 %, RELEASE along its bar (1 / 100).
    void edit(const Row& row, int detents)
    {
        if (row.kind == RowKind::Option)
        {
            const auto* v = view();
            const int n = optionCount(row.option);
            if (v == nullptr || n <= 0 || ! v->setOption)
                return;
            v->setOption(effect(), row.option, std::clamp(v->option(effect(), row.option) + detents, 0, n - 1));
        }
        else if (row.kind == RowKind::Mix)
            set("xy.mix", std::clamp(std::round(get("xy.mix")) + static_cast<float>(detents), 0.0f, 100.0f));
        else if (row.kind == RowKind::Release)
        {
            const float f = std::sqrt(std::clamp((get("xy.release") - 10.0f) / 3990.0f, 0.0f, 1.0f));
            const float g = std::clamp(f + static_cast<float>(detents) / 100.0f, 0.0f, 1.0f);
            set("xy.release", std::round(10.0f + g * g * 3990.0f));
        }
    }
    int optionCount(int i) const
    {
        const auto* e = info();
        if (e == nullptr || i < 0 || i >= e->optionCount)
            return 0;
        return static_cast<int>(e->options[static_cast<std::size_t>(i)].values.size());
    }
    // A long option (more than four values): its values as a list, the current one marked.
    void openOptionList(int i)
    {
        const auto* e = info();
        const auto* v = view();
        if (e == nullptr || v == nullptr || ! v->option || ! v->setOption || optionCount(i) <= 0)
            return;
        const auto& o = e->options[static_cast<std::size_t>(i)];
        ListRequest req;
        req.title = o.label;
        for (int k = 0; k < static_cast<int>(o.values.size()); ++k)
            req.items.push_back({o.values[static_cast<std::size_t>(k)], {}, {}, k});
        req.current = v->option(effect(), i);
        const int fx = effect();
        req.onChoose = [v, fx, i](int, const ListItem& it) { v->setOption(fx, i, it.value); };
        releasePad();
        host_->showList(std::move(req));
    }

    int selection() const
    {
        return get("xy.bypass") >= 0.5f ? 0 : static_cast<int>(std::lround(get("xy.tracks")));
    }
    int trackMask() const
    {
        const auto* xf = host_->viewAs<XfaderView>(kXfaderView);
        return base::xy::resolve(selection(), xf != nullptr ? xf->groupB : 0);
    }
    void openAssignment()
    {
        releasePad();
        assigning_ = true;
        assignmentRow_ = kFirstTrack + std::clamp(host_->state().selectedTrack - 1, 0, base::kTracks - 1);
    }
    void choose(int item)
    {
        assignmentRow_ = item;
        if (item == kDone)
        {
            assigning_ = false;
            return;
        }
        if (item < kFirstTrack && kChoices[item] == 0)
        {
            if (get("xy.tracks") == 0.0f) // a previously saved empty assignment
            {
                set("xy.tracks", static_cast<float>(base::xy::kOutput));
                if (get("xy.bypass") >= 0.5f)
                    set("xy.bypass", 0.0f);
            }
            else
                toggle("xy.bypass");
            return;
        }
        // From FULL MIX the first tap isolates one track. Editing a group starts from its current members.
        const int mask = trackMask();
        const int next = item < kFirstTrack ? kChoices[item]
                         : (mask == base::xy::kOutput ? 0 : mask) ^ (1 << (item - kFirstTrack));
        if (next == 0) // removing the last track also leaves something to resume
            set("xy.bypass", 1.0f);
        else
        {
            set("xy.tracks", static_cast<float>(next));
            if (get("xy.bypass") >= 0.5f)
                set("xy.bypass", 0.0f);
        }
    }

    int output() const
    {
        return std::clamp(static_cast<int>(std::lround(get("xy.output"))), 0,
                          static_cast<int>(kXyOutputLabels.size()) - 1);
    }
    bool outputAvailable() const { return host_->feeds().xyAvailable(output()); }
    void openOutputList()
    {
        ListRequest req;
        req.title = "XY FX OUTPUT";
        req.grouped = true;
        const int selected = output();
        for (int i = 0; i < static_cast<int>(kXyOutputLabels.size()); ++i)
        {
            const bool available = host_->feeds().xyAvailable(i);
            if (! available && i != selected)
                continue;
            if (i == selected)
                req.current = static_cast<int>(req.items.size());
            const auto label = i == 0 && available ? std::string_view("MASTER (OUT 1-2)") : kXyOutputLabels[i];
            req.items.push_back({label, i <= 4 ? "STEREO" : "SINGLE JACK", {}, i, available});
        }
        req.onChoose = [host = host_](int, const ListItem& it) {
            if (host->feeds().xyAvailable(it.value))
                host->values().set("xy.output", 0, static_cast<float>(it.value));
        };
        releasePad();
        host_->showList(std::move(req));
    }

    const XyFxView* view() const { return host_->viewAs<XyFxView>(kXyFxView); }
    int count() const
    {
        const auto* v = view();
        return v != nullptr ? static_cast<int>(v->effects.size()) : 0;
    }
    const XyFxEffectInfo* info() const
    {
        const auto* v = view();
        const int e = effect();
        return v != nullptr && e < static_cast<int>(v->effects.size()) ? &v->effects[static_cast<std::size_t>(e)]
                                                                       : nullptr;
    }
    float get(std::string_view key) const { return host_->values().get(key, 0); }
    void set(std::string_view key, float v) { host_->values().set(key, 0, v); }
    void cycleGravity()
    {
        const auto mode = base::xy::gravity(get("xy.gravity"));
        set("xy.gravity", mode == base::xy::Gravity::Zero ? 0.0f : static_cast<float>(mode) + 1.0f);
    }
    void toggle(std::string_view key)
    {
        const bool on = get(key) < 0.5f;
        set(key, on ? 1.0f : 0.0f);
        if (key == "xy.hold" && ! on)
            latched_ = false;
    }
    int effect() const { return std::max(0, static_cast<int>(std::lround(get("xy.effect")))); }
    void selectEffect(int i)
    {
        if (i == effect() || i < 0)
            return;
        set("xy.effect", static_cast<float>(i));
        editing_ = false;
        keepInView(i);
        set("xy.xParam", -1.0f); // the effect's own pair
        set("xy.yParam", -1.0f);
    }
    int clampFirst(int f) const { return std::clamp(f, 0, std::max(0, count() - kListRows)); }
    void keepInView(int i) const // the selected effect stays in the list's view
    {
        if (i < first_)
            first_ = i;
        else if (i >= first_ + kListRows)
            first_ = i - kListRows + 1;
        first_ = clampFirst(first_);
    }
    int knobX() const
    {
        const int k = static_cast<int>(std::lround(get("xy.xParam")));
        const auto* e = info();
        return k == -1 ? (e != nullptr ? e->kx : 0) : std::max(k, kXyAxisOff); // kXyAxisOff: OFF
    }
    int knobY() const
    {
        const int k = static_cast<int>(std::lround(get("xy.yParam")));
        const auto* e = info();
        return k == -1 ? (e != nullptr ? e->ky : 1) : std::max(k, kXyAxisOff);
    }
    // An option row: segments pick their value; ‹ value › steps (the left half back, the right half on).
    void tapOption(int i, float x)
    {
        const auto* e = info();
        const auto* v = view();
        if (e == nullptr || v == nullptr || i >= e->optionCount || ! v->option || ! v->setOption)
            return;
        const int n = static_cast<int>(e->options[static_cast<std::size_t>(i)].values.size());
        if (n <= 0 || x < kOptSegX)
            return;
        const float w = kOptRow[i].x + kOptRow[i].w - kOptSegX;
        const int cur = v->option(effect(), i);
        if (asList(i))
        {
            if (x < kOptSegX + kOptArrowW)
                v->setOption(effect(), i, (cur + n - 1) % n);
            else if (x >= kOptSegX + w - kOptArrowW)
                v->setOption(effect(), i, (cur + 1) % n);
            else
                openOptionList(i); // the value itself: the list
            return;
        }
        v->setOption(effect(), i, std::clamp(static_cast<int>((x - kOptSegX) / (w / static_cast<float>(n))), 0, n - 1));
    }
    // DRY / WET (0–100 %) or RELEASE (10 ms … 4 s, the square of the position: fine at short times) from x.
    void barTo(float x)
    {
        const float f = std::clamp((x - kMixBar.x) / kMixBar.w, 0.0f, 1.0f);
        if (barKey_ == "xy.mix")
            set(barKey_, std::round(f * 100.0f));
        else
            set(barKey_, std::round(10.0f + f * f * 3990.0f));
    }
    void addTrail(float x, float y, double nowMs, double sampleMs) const
    {
        trail_[trailAt_] = {x, y, nowMs, sampleMs};
        trailAt_ = (trailAt_ + 1) % trail_.size();
        lastMoveMs_ = nowMs;
    }
    void moveTo(float x, float y, double nowMs, double sampleMs)
    {
        const auto area = get("xy.marble") >= 0.5f ? kTravel : kPad;
        const float fx = std::clamp((x - area.x) / area.w, 0.0f, 1.0f);
        const float fy = std::clamp(1.0f - (y - area.y) / area.h, 0.0f, 1.0f);
        set("xy.x", fx);
        set("xy.y", fy);
        addTrail(fx, fy, nowMs, sampleMs);
        strokePoints_ = std::min(strokePoints_ + 1, trail_.size());
    }
    void releasePad(double liftMs = -1)
    {
        if (! touching_)
            return;
        touching_ = false;
        set("xy.touch", 0.0f);
        latched_ = get("xy.hold") >= 0.5f;
        // A navigation or popup release has no lift sample and never throws.
        if (liftMs < 0 || get("xy.marble") < 0.5f)
            return;
        const auto* v = view();
        if (v == nullptr || ! v->fling)
            return;
        // Measure just the end of this stroke, using input timestamps even
        // when several samples arrive in one UI frame. A pause catches it.
        const auto recent = [&](std::size_t n) -> const TrailPoint& {
            return trail_[(trailAt_ + trail_.size() - n) % trail_.size()];
        };
        const auto& end = recent(1);
        std::size_t n = 1;
        while (n < strokePoints_ && end.sampleMs - recent(n + 1).sampleMs <= 85.0)
            ++n;
        const auto& start = recent(n);
        const float dx = end.x - start.x, dy = end.y - start.y;
        const float distance = std::hypot(dx * kTravel.w, dy * kTravel.h);
        const double pause = liftMs - end.sampleMs;
        if (pause < 0.0)
            return;
        if (distance <= kTapSlop || pause >= 95.0)
        {
            if (base::xy::gravity(get("xy.gravity")) == base::xy::Gravity::On)
                v->fling(0, 0); // drop from rest, ignoring lift wobble
            return;
        }
        // Cap the vector in screen space so even a fast diagonal keeps its angle.
        // Ease into a gentle roll just beyond the panel's tap slop.
        const float rate = 1000.0f / static_cast<float>(std::max(16.0, end.sampleMs - start.sampleMs));
        const float coast = static_cast<float>(std::min(1.0, (95.0 - pause) / 70.0));
        const float strength = std::min(1.0f, (distance - kTapSlop) / kTapSlop);
        const float scale = std::min(rate, 2000.0f / distance) * coast * strength;
        v->fling(dx * scale, dy * scale);
    }
    std::string_view knobLabel(int k) const
    {
        if (k == kXyAxisOff)
            return "OFF";
        const auto* e = info();
        const bool has = e != nullptr && k >= 0 && k < static_cast<int>(e->knobs.size());
        const auto l = has ? e->knobs[static_cast<std::size_t>(k)] : std::string_view{};
        return l.empty() ? std::string_view("--") : l;
    }
    // The knob's own text at step fraction v (as the Master FX page shows it); `slot` picks the buffer.
    std::string_view knobText(int k, float v, int slot) const
    {
        if (k == kXyAxisOff)
            return "--"; // the axis moves nothing
        auto& buf = text_[static_cast<std::size_t>(slot & 1)];
        const auto* vw = view();
        int n = 0;
        if (vw != nullptr && vw->format)
            n = vw->format(effect(), k, v, buf.data(), static_cast<int>(buf.size()));
        else
            n = std::snprintf(buf.data(), buf.size(), "%ld %%", std::lround(v * 100.0f));
        return {buf.data(), static_cast<std::size_t>(std::clamp(n, 0, static_cast<int>(buf.size()) - 1))};
    }
    bool active() const
    {
        if (! outputAvailable())
            return false;
        const auto& f = host_->feeds();
        return f.live() ? f.xyOutput() == output() && f.xyActive()
                        : touching_ || (latched_ && get("xy.hold") >= 0.5f);
    }

    static std::uint64_t padTick(double nowMs)
    {
        return static_cast<std::uint64_t>(std::max(0.0, nowMs)) / kPadTickMs;
    }
    int pulse(double nowMs) const
    {
        if (! active())
            return 0;
        if (host_->state().reduceMotion)
            return 6;
        const auto step = padTick(nowMs) % kPulseTicks;
        return 1 + static_cast<int>(std::min(step, kPulseTicks - step) / 2);
    }
    std::uint64_t trailTick(double nowMs) const
    {
        return nowMs - lastMoveMs_ < kTrailMs ? padTick(nowMs) : noTrail;
    }

    void drawList(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        dl.fill(kList, p.surface1, tk::radiusM);
        if (! infoFocus_) // the rotary's box: framed as the pad under a finger
            dl.stroke(kList, p.accent, 1, tk::radiusM);
        dl.text(32, 168, Align::Left, TextStyleId::Caption, p.text2, "EFFECT");
        const int cur = effect();
        const auto* v = view();
        if (cur != drawnEffect_ && ! listPress_) // a new effect (the rotary, a preference): into view
            keepInView(cur);
        drawnEffect_ = cur;
        drawnFirst_ = first_;
        if (first_ > 0) // more above / below
            dl.text(232, 168, Align::Right, TextStyleId::Caption, p.accent, "\xE2\x96\xB2");
        if (first_ + kListRows < count())
            dl.text(232, kList.y + kList.h - 10, Align::Right, TextStyleId::Caption, p.accent, "\xE2\x96\xBC");
        for (int i = first_; i < count() && i < first_ + kListRows; ++i)
        {
            const auto r = listRow(i - first_);
            const bool sel = i == cur;
            dl.fill(r, sel ? p.surface3 : p.surface2, tk::radiusS);
            if (sel)
                dl.fill({r.x, r.y + 8, 3, r.h - 16}, p.accent, 1.5f);
            dl.text(r.x + 16, CapMid{r.y + r.h / 2}, Align::Left, TextStyleId::Label, sel ? p.text1 : p.text2,
                    v->effects[static_cast<std::size_t>(i)].label);
            if (sel && active())
                dl.text(r.x + r.w - 14, CapMid{r.y + r.h / 2}, Align::Right, TextStyleId::Caption, p.accent, "ON");
        }
    }

    void drawPad(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const float x = get("xy.x"), y = get("xy.y");
        const bool marble = get("xy.marble") >= 0.5f;
        if (marble && ! touching_ && drawnX_ >= 0 && (drawnX_ != x || drawnY_ != y) && ! host_->state().reduceMotion)
            addTrail(x, y, ctx.nowMs, 0.0);
        drawnX_ = x;
        drawnY_ = y;
        drawnPulse_ = pulse(ctx.nowMs);
        drawnTrailTick_ = trailTick(ctx.nowMs);
        const bool on = drawnPulse_ != 0;
        const float glow = static_cast<float>(drawnPulse_) * 0.01f;
        dl.fill(kPad, p.surface1, tk::radiusM);
        dl.stroke(kPad, on ? p.accent : p.border, 1, tk::radiusM);
        for (int i = 1; i < 8; ++i)
        {
            const float gx = kPad.x + kPad.w * static_cast<float>(i) / 8;
            const float gy = kPad.y + kPad.h * static_cast<float>(i) / 8;
            const auto c = i == 4 ? p.borderStrong : p.border;
            draw::vline(dl, gx, kPad.y + 1, kPad.y + kPad.h - 1, c);
            draw::hline(dl, kPad.x + 1, kPad.x + kPad.w - 1, gy, c);
        }
        char yName[48], xName[48];
        const auto ly = knobLabel(knobY()), lx = knobLabel(knobX());
        std::snprintf(yName, sizeof yName, "Y \xC2\xB7 %.*s", static_cast<int>(ly.size()), ly.data());
        std::snprintf(xName, sizeof xName, "X \xC2\xB7 %.*s", static_cast<int>(lx.size()), lx.data());
        dl.text(kPad.x + 16, kPad.y + 22, Align::Left, TextStyleId::Caption, p.text2, yName);
        dl.text(kPad.x + kPad.w - 16, kPad.y + kPad.h - 20, Align::Right, TextStyleId::Caption, p.text2, xName);
        if (const auto* e = info(); e != nullptr && e->hasReverse && knobY() == 1) // LOOPER: Y on DIRECTION
        {
            const float cy = kPad.y + kPad.h / 2;
            dl.text(kPad.x + kPad.w - 16, cy - 14, Align::Right, TextStyleId::Caption, p.warn, "\xE2\x86\x91 REVERSE");
            dl.text(kPad.x + kPad.w - 16, cy + 14, Align::Right, TextStyleId::Caption, p.text3, "\xE2\x86\x93 FORWARD");
        }

        const auto area = marble ? kTravel : kPad;
        for (const auto& t : trail_) // the fading trail of the finger
        {
            const double age = ctx.nowMs - t.ms;
            if (t.ms < 0 || age < 0 || age > kTrailMs)
                continue;
            const float a = 1.0f - static_cast<float>(age / kTrailMs), r = 3 + 6 * a;
            const float tx = area.x + t.x * area.w, ty = area.y + (1 - t.y) * area.h;
            dl.fill({tx - r, ty - r, 2 * r, 2 * r}, theme::withOpacity(p.accent, 0.5f * a), r);
        }
        const float fx = area.x + x * area.w, fy = area.y + (1 - y) * area.h;
        const auto ink = on ? p.accent : p.text3;
        dl.fill({kPad.x + 1, fy - 0.5f, kPad.w - 2, 1}, theme::withOpacity(ink, 0.35f));
        dl.fill({fx - 0.5f, kPad.y + 1, 1, kPad.h - 2}, theme::withOpacity(ink, 0.35f));
        if (on)
        {
            // Pulse only this small fill. Changing the outline would invalidate the whole pad on each tick.
            const float r = marble ? 26.0f : 44.0f;
            const float cx = std::clamp(fx, kPad.x + r, kPad.x + kPad.w - r);
            const float cy = std::clamp(fy, kPad.y + r, kPad.y + kPad.h - r);
            dl.fill({cx - r, cy - r, 2 * r, 2 * r}, theme::withOpacity(p.accent, 0.07f + glow), r);
        }
        if (marble)
        {
            dl.fill({fx - kBall, fy - kBall, 2 * kBall, 2 * kBall}, ink, kBall);
            dl.fill({fx - 14, fy - 14, 25, 25}, theme::withOpacity(p.playhead, 0.22f), 12.5f);
            dl.fill({fx - 9, fy - 10, 9, 9}, theme::withOpacity(p.playhead, 0.85f), 4.5f);
        }
        else
        {
            dl.stroke({fx - 30, fy - 30, 60, 60}, ink, 2, 30);
            dl.fill({fx - 9, fy - 9, 18, 18}, ink, 9);
        }
        // Leave a free throw unobstructed. Both fixed readouts follow it.
        if (on && (! marble || touching_))
        {
            char tag[48];
            const auto a = knobText(knobX(), x, 0), b = knobText(knobY(), y, 1);
            std::snprintf(tag, sizeof tag, "%.*s \xC2\xB7 %.*s", static_cast<int>(a.size()), a.data(),
                          static_cast<int>(b.size()), b.data());
            const float w = ctx.measure ? ctx.measure(TextStyleId::Label, tag) + 24 : 148;
            float tx = fx + 40, ty = fy - 52;
            if (tx + w > kPad.x + kPad.w - 8)
                tx = fx - 40 - w;
            if (ty < kPad.y + 8)
                ty = fy + 22;
            dl.fill({tx, ty, w, 30}, p.surface3, tk::radiusS);
            dl.text(tx + w / 2, CapMid{ty + 15}, Align::Centre, TextStyleId::Label, p.text1, tag);
        }
    }

    void drawAssignment(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        drawnAssignmentRow_ = assignmentRow_;
        drawnMask_ = trackMask();
        dl.fill(kPad, p.surface1, tk::radiusM);
        dl.text(280, CapMid{176}, Align::Left, TextStyleId::Label, p.text1, "XY FX ASSIGN");
        dl.text(848, CapMid{176}, Align::Right, TextStyleId::Caption, p.text2, kXyOutputLabels[output()]);
        constexpr std::string_view labels[] = {"FULL MIX", "XFADER A", "XFADER B", "BYPASS"};
        for (int i = 0; i < kFirstTrack; ++i)
        {
            const auto r = assignRect(i);
            const bool on = selection() == kChoices[i];
            const auto ink = kChoices[i] == base::xy::kGroupB ? p.warn : p.accent;
            dl.fill(r, on ? ink : p.surface3, tk::radiusS);
            dl.text(r.x + r.w / 2, CapMid{r.y + r.h / 2}, Align::Centre, TextStyleId::Label,
                    on ? p.onAccent : p.text1, labels[i]);
        }
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto r = assignRect(kFirstTrack + t);
            const bool on = (drawnMask_ & (1 << t)) != 0;
            const auto ink = selection() == base::xy::kGroupB ? p.warn : p.accent;
            dl.fill(r, on ? theme::withOpacity(ink, 0.17f) : p.surface2, tk::radiusS);
            if (on)
                dl.stroke(r, ink, 1, tk::radiusS);
            const RectF num{r.x + 8, r.y + 6, 32, 24};
            dl.fill(num, theme::trackIndicator(p, padColour(*host_, t + 1)), tk::radiusXs);
            char number[4];
            std::snprintf(number, sizeof number, "%d", t + 1);
            dl.text(num.x + 16, CapMid{num.y + 12}, Align::Centre, TextStyleId::Label, theme::trackLabelInk(p), number);
            dl.text(r.x + r.w - 8, CapMid{r.y + 18}, Align::Right, TextStyleId::Caption, on ? ink : p.text3,
                    on ? "FX" : "DRY");
            const auto name = host_->state().tracks[static_cast<std::size_t>(t)].name;
            TrackTile::drawName(dl, ctx, r.x + 8, r.y + 51, r.w - 16, TextStyleId::Caption,
                                on ? p.text1 : p.text2, name.empty() ? "--" : name);
        }
        dl.text(280, CapMid{588}, Align::Left, TextStyleId::Caption, p.text2,
                selection() == 0 ? "TAP BYPASS AGAIN TO RESUME" :
                selection() == base::xy::kOutput ? "TAP A TRACK TO ISOLATE IT" : "TAP TRACKS TO TOGGLE FX");
        const auto done = assignRect(kDone);
        dl.fill(done, p.surface3, tk::radiusS);
        dl.text(done.x + done.w / 2, CapMid{588}, Align::Centre, TextStyleId::Label, p.accent, "DONE");
        draw::focusRing(dl, p, assignRect(assignmentRow_), tk::radiusS);
    }

    void drawInfo(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        dl.fill(kInfo, p.surface1, tk::radiusM);
        if (infoFocus_)
            dl.stroke(kInfo, p.accent, 1, tk::radiusM);
        drawnOutputAvailable_ = outputAvailable();
        draw::controlFace(dl, p, kOutputRow, p.surface3, tk::radiusS);
        dl.text(908, CapMid{179}, Align::Left, TextStyleId::Caption, drawnOutputAvailable_ ? p.text2 : p.warn,
                drawnOutputAvailable_ ? "OUTPUT" : "UNAVAILABLE");
        dl.text(1114, CapMid{179}, Align::Right, TextStyleId::Label, drawnOutputAvailable_ ? p.text1 : p.warn,
                kXyOutputLabels[output()]);
        dl.text(1133, CapMid{179}, Align::Right, TextStyleId::Caption, p.accent, "\xE2\x96\xBE");
        drawnSelection_ = selection();
        drawnAssigning_ = assigning_;
        draw::controlFace(dl, p, kTracksRow, p.surface3, tk::radiusS);
        dl.text(908, CapMid{222}, Align::Left, TextStyleId::Caption, p.text2, "TRACKS");
        char countText[20];
        std::snprintf(countText, sizeof countText, "%d / %d", std::popcount(static_cast<unsigned>(drawnSelection_)),
                      base::kTracks);
        const auto label = drawnSelection_ == base::xy::kOutput ? "FULL MIX" :
                           drawnSelection_ == base::xy::kGroupA ? "XFADER A" :
                           drawnSelection_ == base::xy::kGroupB ? "XFADER B" :
                           drawnSelection_ == 0 ? "BYPASS" : countText;
        dl.text(1114, CapMid{222}, Align::Right, TextStyleId::Label, drawnSelection_ == 0 ? p.warn : p.text1, label);
        dl.text(1133, CapMid{222}, Align::Right, TextStyleId::Caption, p.accent, "\xE2\x96\xBE");
        const struct
        {
            std::string_view axis;
            int k;
            float v, y;
        } axes[] = {{"X", knobX(), get("xy.x"), kXRowY}, {"Y", knobY(), get("xy.y"), kYRowY}};
        for (int i = 0; i < 2; ++i)
        {
            const auto& a = axes[i];
            dl.fill({896, a.y - 12, 24, 24}, p.surface3, tk::radiusXs);
            dl.text(908, CapMid{a.y}, Align::Centre, TextStyleId::Caption, p.accent, a.axis);
            dl.text(930, CapMid{a.y}, Align::Left, TextStyleId::Caption, p.text2, knobLabel(a.k));
            dl.text(1144, CapMid{a.y}, Align::Right, TextStyleId::Label, p.text1, knobText(a.k, a.v, i));
        }
        drawOptions(dl, ctx);
        draw::hline(dl, 896, 1144, kOptLineY, p.border);
        const float mix = get("xy.mix"), release = get("xy.release");
        char text[24]; // lint-ok: a text buffer
        std::snprintf(text, sizeof text, "%ld %%", std::lround(mix));
        bar(dl, ctx, kMixBar, "DRY / WET", text, mix / 100.0f);
        if (release < 1000.0f)
            std::snprintf(text, sizeof text, "%ld ms", std::lround(release));
        else
            std::snprintf(text, sizeof text, "%.2f s", static_cast<double>(release) / 1000.0);
        bar(dl, ctx, kReleaseBar, "RELEASE", text, std::sqrt(std::clamp((release - 10.0f) / 3990.0f, 0.0f, 1.0f)));
        const bool hold = get("xy.hold") >= 0.5f, strip = get("xy.strip") >= 0.5f;
        const bool limit = get("xy.limiter") >= 0.5f;
        const struct
        {
            RectF r;
            std::string_view name, value;
            bool lit;
        } toggles[] = {{kHoldRow, "HOLD", hold ? "ON" : "OFF", hold},
                       {kLimitRow, "LIMIT", limit ? "ON" : "OFF", limit},
                       {kStripRow, "STRIP", strip ? "XY" : "OFF", strip}};
        for (const auto& r : toggles)
        {
            dl.fill(r.r, r.lit ? theme::withOpacity(p.accent, 0.18f) : p.surface2, tk::radiusS);
            // The name over the value, as far from the key's top as the value from its foot.
            dl.text(r.r.x + r.r.w / 2, CapMid{r.r.y + 15}, Align::Centre, TextStyleId::Caption, p.text2, r.name);
            dl.text(r.r.x + r.r.w / 2, CapMid{r.r.y + 33}, Align::Centre, TextStyleId::Label,
                    r.lit ? p.accent : p.text1, r.value);
        }
        const bool marble = get("xy.marble") >= 0.5f;
        const auto marbleButton = marble ? kMarbleHalf : kMarbleRow;
        const auto ink = marble ? p.onAccent : p.text2;
        const float cy = kMarbleRow.y + kMarbleRow.h / 2;
        dl.fill(marbleButton, marble ? p.accent : p.surface2, tk::radiusS);
        dl.fill({908, cy - 9, 18, 18}, ink, 9);
        dl.fill({911, cy - 6, 6, 6}, marble ? p.accent : p.surface2, 3);
        dl.text(936, CapMid{cy}, Align::Left, TextStyleId::Label, ink, "MARBLE");
        if (marble)
        {
            const float mode = get("xy.gravity");
            const bool gravity = base::xy::gravity(mode) != base::xy::Gravity::Off;
            dl.fill(kGravity, gravity ? p.accent : p.surface2, tk::radiusS);
            dl.text(kGravity.x + kGravity.w / 2, CapMid{cy - 9}, Align::Centre, TextStyleId::Caption,
                    gravity ? p.onAccent : p.text2, "GRAVITY");
            dl.text(kGravity.x + kGravity.w / 2, CapMid{cy + 9}, Align::Centre, TextStyleId::Label,
                    gravity ? p.onAccent : p.text1, gravityLabel(mode));
        }
        else
            dl.text(1132, CapMid{cy}, Align::Right, TextStyleId::Label, ink, "OFF");
        // The rotary's row in this box: a focus ring (an accent frame while its value is edited).
        if (infoFocus_)
        {
            std::array<Row, kMaxRows> rs{};
            const int n = rows(rs);
            const auto rr = rs[static_cast<std::size_t>(std::clamp(row_, 0, n - 1))].r;
            const RectF ring{rr.x - 4, rr.y - 4, rr.w + 8, rr.h + 8};
            if (editing_)
                dl.stroke(ring, p.accent, 2, tk::radiusS);
            else
                draw::focusRing(dl, p, rr, tk::radiusS);
        }
    }

    // A caption, its value on the right, the bar under them (fraction f lit).
    static void bar(DrawList& dl, const UiContext& ctx, RectF r, std::string_view caption, std::string_view value,
                    float f)
    {
        const auto& p = ctx.palette;
        dl.text(r.x, r.y + 8, Align::Left, TextStyleId::Caption, p.text2, caption);
        dl.text(r.x + r.w, r.y + 8, Align::Right, TextStyleId::Label, p.text1, value);
        dl.fill({r.x, r.y + 20, r.w, 6}, p.surface3, 3);
        dl.fill({r.x, r.y + 20, std::max(6.0f, r.w * std::clamp(f, 0.0f, 1.0f)), 6}, p.accent, 3);
    }

    // An option as segments: up to four values whose labels fit their segment (SUPERSAW does not); else ‹ value ›.
    static bool fitsSegments(const XyFxOptionInfo& o, const UiContext& ctx)
    {
        const std::size_t n = o.values.size();
        if (n == 0 || n > 4)
            return false;
        const float room = (kOptRow[0].x + kOptRow[0].w - kOptSegX) / static_cast<float>(n) - 10;
        for (const auto label : o.values)
        {
            const float w = ctx.measure ? ctx.measure(TextStyleId::Caption, label)
                                        : 9.0f * static_cast<float>(label.size()); // about a capital's width
            if (w > room)
                return false;
        }
        return true;
    }
    // Whether option i is drawn as ‹ value › (a push or a tap on the value opens its list), as last drawn.
    bool asList(int i) const
    {
        if (i < 0 || i >= kOptRows)
            return false;
        return asList_[static_cast<std::size_t>(i)];
    }
    // The effect's options: segments while their labels fit, else ‹ value ›; "NO OPTIONS" in text-3 without any.
    void drawOptions(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto* e = info();
        const auto* v = view();
        if (e != nullptr && e->hasReverse) // LOOPER: REVERSE in the options' place
        {
            const auto rr = kOptRow[0];
            const bool on = get("xy.reverse") >= 0.5f;
            dl.fill(rr, on ? theme::withOpacity(p.warn, 0.22f) : p.surface2, tk::radiusS);
            if (on)
                dl.stroke(rr, p.warn, 1, tk::radiusS);
            dl.text(rr.x + 16, CapMid{rr.y + rr.h / 2}, Align::Left, TextStyleId::Label, on ? p.warn : p.text1,
                    "REVERSE");
            dl.text(rr.x + rr.w - 16, CapMid{rr.y + rr.h / 2}, Align::Right, TextStyleId::Label, on ? p.warn : p.text2,
                    on ? "ON" : "OFF");
            return;
        }
        if (e == nullptr || v == nullptr || e->optionCount == 0 || ! v->option)
        {
            dl.text(896, CapMid{kOptRow[0].y + kOptRow[0].h / 2}, Align::Left, TextStyleId::Caption, p.text3,
                    "NO OPTIONS");
            return;
        }
        for (int i = 0; i < e->optionCount && i < kOptRows; ++i)
        {
            const auto& o = e->options[static_cast<std::size_t>(i)];
            const auto r = kOptRow[i];
            const float cy = r.y + r.h / 2, w = r.x + r.w - kOptSegX;
            dl.text(r.x, CapMid{cy}, Align::Left, TextStyleId::Caption, p.text2, o.label);
            const int n = static_cast<int>(o.values.size()), cur = v->option(effect(), i);
            if (n <= 0)
                continue;
            asList_[static_cast<std::size_t>(i)] = ! fitsSegments(o, ctx);
            if (! asList_[static_cast<std::size_t>(i)])
            {
                const float sw = w / static_cast<float>(n);
                dl.fill({kOptSegX, r.y, w, r.h}, p.surface2, tk::radiusS);
                for (int k = 0; k < n; ++k)
                {
                    const float sx = kOptSegX + sw * static_cast<float>(k);
                    if (k == cur)
                        dl.fill({sx + 2, r.y + 2, sw - 4, r.h - 4}, p.accent, tk::radiusXs);
                    const auto label = o.values[static_cast<std::size_t>(k)];
                    dl.text(sx + sw / 2, CapMid{cy}, Align::Centre, TextStyleId::Caption,
                            k == cur ? p.onAccent : p.text1, label);
                }
            }
            else // ‹ [value] ›: the arrows step, the value opens the list
            {
                const RectF left{kOptSegX, r.y, kOptArrowW, r.h},
                    right{kOptSegX + w - kOptArrowW, r.y, kOptArrowW, r.h};
                const RectF mid{left.x + left.w + 4, r.y, w - 2 * kOptArrowW - 8, r.h};
                dl.fill(left, p.surface2, tk::radiusS);
                dl.fill(right, p.surface2, tk::radiusS);
                dl.fill(mid, p.surface3, tk::radiusS);
                dl.text(left.x + left.w / 2, cy, Align::Centre, TextStyleId::Title, p.text1, "\xE2\x80\xB9");
                dl.text(right.x + right.w / 2, cy, Align::Centre, TextStyleId::Title, p.text1, "\xE2\x80\xBA");
                dl.text(mid.x + mid.w / 2, CapMid{cy}, Align::Centre, TextStyleId::Caption, p.text1,
                        o.values[static_cast<std::size_t>(std::clamp(cur, 0, n - 1))]);
            }
        }
    }

    struct TrailPoint
    {
        float x = 0, y = 0;
        double ms = -1, sampleMs = 0;
    };
    ScreenHost* host_;
    std::string_view barKey_{}; // the bar a finger drags (xy.mix / xy.release)
    bool touching_ = false, latched_ = false;
    // The effect list's scroll: the first visible row, a press in the list (a tap or a drag, decided on the way).
    mutable int first_ = 0, drawnFirst_ = 0, drawnEffect_ = -1;
    bool listPress_ = false, scrolled_ = false;
    float pressX_ = 0, pressY_ = 0;
    int pressFirst_ = 0;
    mutable std::array<bool, kOptRows> asList_ {}; // the options drawn as ‹ value › (drawOptions decides)
    bool assigning_ = false;
    int assignmentRow_ = 0;
    mutable int drawnAssignmentRow_ = 0;
    mutable bool drawnAssigning_ = false;
    mutable int drawnSelection_ = base::xy::kOutput, drawnMask_ = 0;
    bool infoFocus_ = false, editing_ = false; // the rotary's box (EFFECT by default), a value being edited
    int row_ = 0;                              // the settings row the rotary is on
    static constexpr auto noTrail = static_cast<std::uint64_t>(-1);
    mutable std::uint64_t drawnTrailTick_ = noTrail;
    mutable int drawnPulse_ = 0;
    mutable bool drawnOutputAvailable_ = true;
    mutable std::array<TrailPoint, 16> trail_{};
    mutable std::size_t trailAt_ = 0;
    std::size_t strokePoints_ = 0;
    mutable double lastMoveMs_ = -1e9;
    mutable float drawnX_ = -1.0f, drawnY_ = -1.0f;
    mutable std::array<std::array<char, 32>, 2> text_{};
};

std::unique_ptr<Widget> makeXyFxPanel(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<XyFxPanel>(a);
}
} // namespace

void registerXyFx(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("XyFxPanel", &makeXyFxPanel);
    screens.add(ScreenSpec{.id = "xyfx",
                           .title = "XY FX",
                           .parent = "home",
                           .body = BodyTemplate::ContentMeter,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "XyFxPanel",
                           .strip = {"XY FX",
                                     {"xy.x", "xy.y", "xy.mix", "xy.release", "xy.xParam", "xy.yParam"},
                                     static_cast<std::uint8_t>(1u << 4)},
                           .meter = "xy"});
}
} // namespace gui::screens
