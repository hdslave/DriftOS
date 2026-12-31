// DECK: the full page of a DECK track. The song runs through a playhead that stands still, with its beats, CUE and hot
// cues in it, over the whole song; below them its time, tempo, key and place in the bar, the deck's keys, its sixteen hot
// cues and its own XY pad. Hold a step to assign a hot cue. SEQUENCE shows those steps.
//
// A finger that moves on the song or stays on it scratches here, or nudges it (JOG); a tap leaves the song alone. One on
// the whole song jumps. CUE plays as long as it is held. A tap on a hot cue sets it or jumps to it, SHIFT and a tap takes
// it off, as the pads do in SLICE. STRIP hands the touch strip to this deck: SEARCH moves through the song, SCRATCH or
// NUDGE does what a finger on the song does. The rotary goes from key to key and presses them; the knobs are the deck's
// (DeckKnobs.h), the pad's own while its name is selected.
#include "gui/core/Owners.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/MasterMeterParts.h"
#include "gui/screens/trackmenu/DeckDisplay.h"
#include "gui/screens/trackmenu/DeckKnobs.h"
#include "gui/screens/trackmenu/DeckPadCard.h"
#include "gui/screens/trackmenu/DeckView.h"
#include "gui/screens/trackmenu/DeckWave.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string_view>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kBody {16, 152, 1248, 480};
constexpr RectF kHead {16, 152, 1248, 40};
constexpr RectF kOther {956, 152, 308, 40}; // the scene's other deck
constexpr RectF sequenceKey(bool other) noexcept
{
    constexpr float width = 164;
    return {(other ? kOther.x - 12 : kHead.right()) - width, kHead.y, width, kHead.h};
}
constexpr float kWaveX = 35.2f, kWaveY = 198.4f;
constexpr int kWaveW = 756, kWaveRows = 96;
constexpr RectF kPad {924, 412, 340, 220};
constexpr float kLeft = 16, kRight = 908; // of what is beside the pad

constexpr RectF kInfo {kLeft, 412, kRight - kLeft, 48};
constexpr float kKeysY = 466, kKeysH = 58, kKeyGap = 8;
constexpr float kCuesY = 530, kCueH = 47, kCueGap = 8;
constexpr int kCuesAcross = base::kPads / 2;

enum Key : int
{
    kCueKey,
    kPlayKey,
    kRestartKey,
    kSyncItem,
    kQuantizeItem,
    kJogItem,
    kStripItem,
    kKeys
};
constexpr std::string_view kLabels[kKeys] = {"CUE", "PLAY", "RESTART", "SYNC", "QUANTIZE", "JOG", "STRIP"};
constexpr int kHotCue0 = kKeys, kPadItem = kHotCue0 + base::kPads, kSequenceItem = kPadItem + 1,
              kOtherItem = kSequenceItem + 1, kItems = kOtherItem + 1;

constexpr RectF keyRect(int i) noexcept
{
    constexpr int n = kKeys;
    constexpr float w = (kRight - kLeft - (n - 1) * kKeyGap) / n;
    return {kLeft + static_cast<float>(i) * (w + kKeyGap), kKeysY, w, kKeysH};
}
constexpr RectF hotCueRect(int i) noexcept
{
    constexpr float w = (kRight - kLeft - (kCuesAcross - 1) * kCueGap) / kCuesAcross;
    return {kLeft + static_cast<float>(i % kCuesAcross) * (w + kCueGap),
            kCuesY + static_cast<float>(i / kCuesAcross) * (kCueH + kCueGap), w, kCueH};
}
static_assert(hotCueRect(base::kPads - 1).y + kCueH <= kBody.y + kBody.h);

class DeckPanel final : public Widget, public StripOwner, public HoldOwner, public LeaveGuard
{
public:
    explicit DeckPanel(const BodyArgs& a) noexcept
        : host_(a.host), knobs_(a.host), wave_(a.host, kWaveX, kWaveY, kWaveW, kWaveRows), pad_(a.host, kPad)
    {
    }
    RectF bounds() const noexcept override { return kBody; }

    // ---- the strip ----

    const StripSpec* contextualStrip() const override
    {
        return focus_ == kPadItem ? &DeckPadCard::kStrip : &DeckKnobs::kStrip;
    }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        return focus_ == kPadItem ? nullptr : DeckKnobs::spec(key);
    }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        focus_ == kPadItem ? pad_.column(column0, c) : knobs_.column(column0, c);
    }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool fine) override
    {
        return focus_ != kPadItem && knobs_.turn(column0, detents, fine);
    }
    bool stripReset(int, std::string_view key) override { return focus_ != kPadItem && knobs_.reset(key); }

    // ---- what is pressed ----

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            turn(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            press(focus_);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Release && cueHeld_)
        {
            endCue();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        const double ms = e.timeNs > 0 ? static_cast<double>(e.timeNs) / 1e6 : ctx.nowMs;
        const auto* v = view();
        if (e.value == touch::kDown)
            return down(v, x, y, ctx.nowMs, ms);
        const bool lifted = e.value == touch::kUp;
        if (cueHeld_)
        {
            if (lifted)
                endCue();
            return true;
        }
        if (lifted ? pad_.lift(ms) : pad_.drag(x, y, ctx.nowMs, ms))
            return true;
        if (wave_.grip() == DeckWave::Grip::None)
            return false;
        if (lifted)
            wave_.lift();
        else if (v != nullptr)
            wave_.drag(*v, x, y, ctx.nowMs);
        return true;
    }
    void releaseHold() override { drop(); }
    bool holdsTrack() const override { return true; }
    bool mayLeave(std::string_view) override
    {
        drop();
        return true;
    }

    // ---- the picture ----

    bool dirty(double nowMs) const override
    {
        const auto* v = view();
        return shownOf(v) != shown_ || (v != nullptr && v->ready() && wave_.dirty(*v, nowMs)) || pad_.dirty(v, nowMs);
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        wave_.tick(ctx.nowMs);
        const auto* v = view();
        shown_ = shownOf(v);
        const auto colour = trackColour();
        head(dl, ctx, v);
        const RectF song {kBody.x, kWaveY - 4, kBody.w, DeckWave::height(kWaveRows) + 8};
        if (v == nullptr || v->state == DeckView::State::Empty)
            ModuleCard::emptyPlace(dl, ctx, song, tk::radiusM);
        else
            draw::controlFace(dl, ctx.palette, song, draw::plotPanelInk(ctx.palette), tk::radiusS);
        if (v != nullptr && v->ready())
            wave_.draw(dl, ctx, *v, colour);
        else
            DeckDisplay::nothing(dl, ctx, isDeck() ? v : nullptr, song);
        info(dl, ctx, v);
        keys(dl, ctx, v);
        hotCues(dl, ctx, v);
        pad_.draw(dl, ctx, v, focus_ == kPadItem);
    }

private:
    // What of the view the texts and keys show: another one draws the frame again.
    struct Shown
    {
        int track = 0, otherTrack = 0, strip = 0, key = 0, beatOfBar = -1;
        std::string_view doing {};
        DeckView::State state = DeckView::State::Empty;
        bool broken = false, searching = false, sync = false, quantize = false, nudge = false, playing = false, cueing = false;
        std::int64_t tenths = 0, length = 0, bpm = 0, speed = 0;
        std::array<double, base::kPads> hotCues {};
        friend bool operator== (const Shown&, const Shown&) = default;
    };

    const DeckView* view() const { return host_ != nullptr ? host_->viewAs<DeckView>(kDeckView) : nullptr; }
    // Another track may be selected here, of any type.
    bool isDeck() const { return trackMode(*host_, host_->state().selectedTrack) == 5; } // TrackInfo: DECK
    bool browse() { return host_->open(isDeck() ? "track.browse" : "track.menu"); }
    std::uint32_t trackColour() const { return padInk(*host_, host_->state().selectedTrack); }
    // 0 … 3, the beat of the bar the song is in; below 0 not known.
    int beatOfBar(const DeckView& v) const noexcept
    {
        if (! v.ready() || v.beat <= 0)
            return -1;
        const auto n = static_cast<std::int64_t>(std::floor((wave_.seconds(v) - v.downbeat) / v.beat + 1e-6));
        return static_cast<int>((n % 4 + 4) % 4);
    }
    Shown shownOf(const DeckView* v) const noexcept
    {
        if (v == nullptr)
            return {};
        const auto hundredths = [](double x) { return static_cast<std::int64_t>(std::llround(x * 100.0)); };
        Shown s;
        s.track = v->track, s.otherTrack = v->otherTrack, s.strip = v->strip, s.key = v->key;
        s.beatOfBar = beatOfBar(*v);
        s.doing = DeckDisplay::doing(*v);
        s.state = v->state;
        s.broken = ! v->error.empty(), s.searching = v->searching;
        s.sync = v->sync, s.quantize = v->quantize, s.nudge = v->nudge, s.playing = v->playing, s.cueing = v->cueing;
        s.tenths = static_cast<std::int64_t>(std::floor((wave_.seconds(*v) + 1e-6) * 10.0));
        s.length = static_cast<std::int64_t>(std::floor((v->length + 1e-6) * 10.0));
        s.bpm = hundredths(v->bpm());
        s.speed = hundredths((v->speed - 1.0) * 100.0);
        s.hotCues = v->hotCues;
        return s;
    }

    // ---- pressing ----

    bool usable(int i) const
    {
        const auto* v = view();
        return i == kOtherItem ? v != nullptr && v->otherTrack > 0 : i >= 0 && i < kItems;
    }
    void turn(int detents)
    {
        const int step = detents < 0 ? -1 : 1;
        for (int n = std::abs(detents); n > 0; --n)
        {
            int next = focus_ + step;
            while (next >= 0 && next < kItems && ! usable(next))
                next += step;
            if (next < 0 || next >= kItems)
                return;
            focus_ = next;
        }
    }
    void press(int i)
    {
        const auto* v = view();
        if (v == nullptr || ! usable(i))
            return;
        const auto track = host_->state().trackScope();
        if (i == kPadItem)
            host_->open(kDeckXyScreen);
        else if (i == kSequenceItem)
            host_->open("track.sequence");
        else if (i == kOtherItem)
            host_->selectTrack(v->otherTrack);
        else if (i == kStripItem) // OFF, SEARCH, JOG's, OFF …
            host_->values().set(kDeckStripKey, track, static_cast<float>((v->strip + 1) % 3));
        else if (i == kQuantizeItem)
            host_->values().set(kDeckQuantizeKey, track, v->quantize ? 0.0f : 1.0f);
        else if (i == kJogItem)
            host_->values().set(kDeckNudgeKey, track, v->nudge ? 0.0f : 1.0f);
        else if (v->state == DeckView::State::Empty)
            browse();
        else if (i >= kHotCue0)
        {
            if (! host_->state().shift && host_->state().heldPatternStep() > 0)
                host_->command({"slice.selectPad", i - kHotCue0});
            else
                host_->command({kDeckHotCue, i - kHotCue0, host_->state().shift ? 1 : 0});
        }
        else if (i == kCueKey)
            cueHeld_ = host_->command({kDeckCue, 1});
        else if (i == kPlayKey)
            host_->command({kDeckPlay});
        else if (i == kRestartKey)
            host_->command({kDeckRestart});
        else if (i == kSyncItem)
            host_->command({kDeckSyncKey, v->sync ? 0 : 1});
    }
    bool down(const DeckView* v, float x, float y, double nowMs, double ms)
    {
        drop(); // a finger is down once at a time
        const auto hit = pad_.press(x, y, nowMs, ms);
        if (hit != DeckPadCard::Hit::Nothing)
        {
            const bool again = hit == DeckPadCard::Hit::Name && focus_ == kPadItem;
            focus_ = kPadItem;
            if (again)
                press(kPadItem);
            return true;
        }
        if (v == nullptr)
            return false;
        if (v->ready() && contains(wave_.wholeHit(), x, y))
            wave_.press(*v, x, y, DeckWave::Grip::Aim, nowMs);
        else if (v->ready() && contains(wave_.nearArea(), x, y))
            wave_.press(*v, x, y, DeckWave::Grip::Touch, nowMs);
        else if (y >= kWaveY && y < kInfo.y - 8 && v->state == DeckView::State::Empty)
            return browse();
        else if (const int i = itemAt(x, y); i >= 0)
        {
            focus_ = i;
            press(i);
        }
        else
            return false;
        return true;
    }
    int itemAt(float x, float y) const
    {
        const auto grown = [](RectF r, float by) { return RectF {r.x - by, r.y - by, r.w + 2 * by, r.h + 2 * by}; };
        for (int i = 0; i < kKeys; ++i)
            if (contains(grown(keyRect(i), 3), x, y))
                return i;
        for (int i = 0; i < base::kPads; ++i)
            if (contains(grown(hotCueRect(i), kCueGap / 2), x, y))
                return kHotCue0 + i;
        const bool other = usable(kOtherItem);
        if (contains(sequenceKey(other), x, y))
            return kSequenceItem;
        return other && contains(kOther, x, y) ? kOtherItem : -1;
    }
    void endCue()
    {
        cueHeld_ = false;
        host_->command({kDeckCue, 0});
    }
    void drop() // the finger is gone, or goes on elsewhere
    {
        wave_.drop();
        pad_.drop();
        if (cueHeld_)
            endCue();
    }

    // ---- drawing ----

    void chip(DrawList& dl, const tk::Palette& p, RectF r, int track) const
    {
        dl.fill(r, padInk(*host_, track), tk::radiusXs);
        FixedText<4> n; // lint-ok: text size
        n.format(p.noir ? "%02d" : "%d", track);
        dl.text(r.x + r.w / 2, CapMid {r.y + r.h / 2}, Align::Centre, TextStyleId::Label, theme::trackLabelInk(p), n.view());
    }
    void head(DrawList& dl, const UiContext& ctx, const DeckView* v) const
    {
        const auto& p = ctx.palette;
        const float mid = kHead.y + kHead.h / 2;
        chip(dl, p, {kHead.x, mid - 14, 36, 28}, host_->state().selectedTrack);
        const bool other = v != nullptr && v->otherTrack > 0;
        const auto seq = sequenceKey(other);
        Button::draw(dl, ctx, seq, {.label = "SEQUENCE", .focused = focus_ == kSequenceItem});
        const float x = kHead.x + 52, right = seq.x - 128;
        const bool song = v != nullptr && ! v->name.empty();
        TrackTile::drawName(dl, ctx, x, mid, right - x, TextStyleId::Title, song ? p.text1 : p.text3,
                            song ? v->name : std::string_view("NO SONG"));
        if (v != nullptr && v->ready())
            dl.text(right + 112, CapMid {mid}, Align::Right, TextStyleId::Label, DeckDisplay::inkOf(*v, p),
                    ! v->error.empty() ? std::string_view("NO DISK") : DeckDisplay::doing(*v));
        if (! other)
            return;
        const bool focused = focus_ == kOtherItem;
        draw::controlFace(dl, p, kOther, p.surface2, tk::radiusS, focused);
        chip(dl, p, {kOther.x + 8, mid - 12, 32, 24}, v->otherTrack);
        TrackTile::drawName(dl, ctx, kOther.x + 52, mid, kOther.w - 64, TextStyleId::Label, p.text2,
                            v->otherName.empty() ? std::string_view("NO SONG") : v->otherName);
        if (focused)
            draw::focusRing(dl, p, kOther, tk::radiusS);
    }
    void info(DrawList& dl, const UiContext& ctx, const DeckView* v) const
    {
        if (v == nullptr || ! v->ready())
            return;
        const auto& p = ctx.palette;
        const float mid = kInfo.y + kInfo.h / 2;
        const double seconds = wave_.seconds(*v);
        FixedText<16> gone, left; // lint-ok: text size
        DeckKnobs::time(seconds, gone);
        DeckKnobs::time(v->length - seconds, left);
        FixedText<24> minus, bpm, tempo, key;
        minus.format("-%.*s", static_cast<int>(left.view().size()), left.view().data());
        const bool aims = wave_.grip() == DeckWave::Grip::Aim;
        const bool hours = v->length >= 3600; // two more digits each
        dl.text(kInfo.x + 4, CapMid {mid}, Align::Left, hours ? TextStyleId::ValueL : TextStyleId::Display,
                aims ? p.accent : p.text1, gone.view());
        dl.text(kInfo.x + (hours ? 196.0f : 224.0f), CapMid {mid}, Align::Left, TextStyleId::Value, p.text2,
                minus.view());

        // The beat of the bar, one lamp each.
        const int beat = beatOfBar(*v);
        for (int i = 0; i < 4; ++i)
        {
            const RectF lamp {kInfo.x + 372 + 34.0f * static_cast<float>(i), mid - 10, 28, 20};
            if (i == beat)
                dl.fill(lamp, i == 0 ? p.accent : p.text1, tk::radiusXs);
            else
                dl.stroke(lamp, beat < 0 ? p.border : p.borderStrong, 1, tk::radiusXs);
        }
        const auto pair = [&](float right, std::string_view name, std::string_view value, std::uint32_t ink) {
            dl.text(right, CapMid {mid + 9}, Align::Right, TextStyleId::Value, ink, value);
            dl.text(right, CapMid {mid - 15}, Align::Right, TextStyleId::Caption, p.text2, name);
        };
        const double percent = (v->speed - 1.0) * 100.0;
        if (v->beat > 0)
            bpm.format("%.2f", v->bpm());
        else
            bpm.format("%s", v->searching ? "..." : "--");
        tempo.format(std::abs(percent) < 0.005 ? "%.2f%%" : "%+.2f%%", std::abs(percent) < 0.005 ? 0.0 : percent);
        key.format(v->key == 0 ? "%d" : "%+d", v->key);
        pair(kInfo.x + 638, "BPM", bpm.view(), v->beat > 0 ? p.text1 : p.text2);
        pair(kInfo.x + 780, "TEMPO", tempo.view(), p.text1);
        pair(kInfo.right() - 8, "KEY", key.view(), v->key != 0 ? p.accent : p.text1);
    }
    void keys(DrawList& dl, const UiContext& ctx, const DeckView* v) const
    {
        const std::string_view jog = v != nullptr && v->nudge ? "NUDGE" : "SCRATCH";
        const std::string_view strips[] = {"RIBBON", "SEARCH", jog};
        const bool ready = v != nullptr && v->ready();
        for (int i = 0; i < kKeys; ++i)
        {
            ButtonModel m {.label = kLabels[i], .disabled = ! ready, .focused = focus_ == i};
            bool lit = false;
            if (ready && i == kCueKey)
                lit = v->cueing;
            else if (ready && i == kPlayKey)
            {
                lit = v->playing && ! v->cueing;
                m.label = lit ? "PAUSE" : "PLAY";
            }
            else if (ready && i == kSyncItem)
                lit = v->sync;
            else if (i == kQuantizeItem && v != nullptr)
                lit = v->quantize, m.disabled = false;
            else if (i == kStripItem && v != nullptr)
                lit = v->strip != 0, m.disabled = false,
                m.line2 = strips[static_cast<std::size_t>(std::clamp(v->strip, 0, 2))];
            else if (i == kJogItem && v != nullptr)
                lit = v->nudge, m.disabled = false, m.line2 = jog;
            m.style = lit ? ButtonStyle::Primary : ButtonStyle::Plain;
            Button::draw(dl, ctx, keyRect(i), m);
        }
    }
    // A set one has its number and place, on its pad's colour; an empty one is a place's outline.
    void hotCues(DrawList& dl, const UiContext& ctx, const DeckView* v) const
    {
        const auto& p = ctx.palette;
        for (int i = 0; i < base::kPads; ++i)
        {
            const auto r = hotCueRect(i);
            const double at = v != nullptr ? v->hotCues[static_cast<std::size_t>(i)] : DeckView::kNoCue;
            const bool set = at >= 0;
            const float mid = r.y + r.h / 2;
            FixedText<4> n; // lint-ok: text size
            n.format("%d", i + 1);
            if (set)
            {
                FixedText<16> time; // lint-ok: text size
                DeckKnobs::time(at, time);
                const auto ink = theme::trackLabelInk(p);
                dl.fill(r, theme::trackColour(p, DeckView::colourOf(i)), tk::radiusS);
                dl.text(r.x + 8, CapMid {mid}, Align::Left, TextStyleId::Label, ink, n.view());
                dl.text(r.right() - 8, CapMid {mid}, Align::Right, TextStyleId::Caption, ink, time.view());
            }
            else
            {
                ModuleCard::emptyPlace(dl, ctx, r, tk::radiusS);
                dl.text(r.x + r.w / 2, CapMid {mid}, Align::Centre, TextStyleId::Label, p.text3, n.view());
            }
            if (focus_ == kHotCue0 + i)
                draw::focusRing(dl, p, r, tk::radiusS);
        }
    }

    ScreenHost* host_;
    DeckKnobs knobs_;
    mutable DeckWave wave_;
    DeckPadCard pad_;
    int focus_ = kPlayKey;
    bool cueHeld_ = false; // CUE is pressed here
    mutable Shown shown_ {};
};

std::unique_ptr<Widget> makeDeckPanel(const ScreenSpec&, const BodyArgs& a) { return std::make_unique<DeckPanel>(a); }
} // namespace

void registerDeck(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("DeckPanel", &makeDeckPanel);
    screens.add(ScreenSpec {.id = kDeckScreen,
                            .title = "DECK",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "DeckPanel",
                            .strip = DeckKnobs::kStrip});
}
} // namespace gui::screens
