// DECK: the full page of a DECK track. The song runs through a playhead that stands still, with its beats, CUE and hot
// cues in it, over the whole song; below them its time, tempo, key and place in the bar, the deck's keys, its sixteen
// hot cues or, in their place, its loop keys (LOOPS), and its own XY pad. Hold a step to assign a hot cue. TRACK MENU's
// SEQUENCE shows those steps. -4 and +4 on the song jump by beats, with SHIFT by 16. SET 1 makes the beat that is heard
// the first of a bar, SHIFT and a tap there forgets it.
//
// A finger that moves on the song or stays on it scratches here, or nudges it (JOG); a tap leaves the song alone. One
// on the whole song jumps. CUE plays as long as it is held. A tap on a hot cue sets it or jumps to it, SHIFT and a tap
// takes it off, as the pads do in SLICE; with SLIP one plays as long as it is held. STRIP hands the touch strip to this
// deck: SEARCH moves through the song, SCRATCH or NUDGE does what a finger on the song does. The rotary goes from key
// to key and presses them; the knobs are the deck's (DeckKnobs.h), the pad's own while its name is selected.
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
#include <utility>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;

// In the SP-16's own pixels. The page takes the frame's margins as well: the more room, the bigger its keys.
constexpr RectF pixels(int x, int y, int w, int h) noexcept
{
    constexpr float k = DeckWave::kPixel;
    return {static_cast<float>(x) * k, static_cast<float>(y) * k, static_cast<float>(w) * k, static_cast<float>(h) * k};
}
constexpr RectF kBody = pixels(4, 88, 792, 310);
constexpr int kWaveW = 784, kWaveRows = 98; // in pixels
constexpr RectF kWave = pixels(8, 91, kWaveW, kWaveRows);

// The jumps by beats, see-through keys in the upper right corner of the song: back, ahead.
constexpr int kJumpBeats = 4, kShiftedJumpBeats = 16;
constexpr RectF jumpRect(int i) noexcept { return pixels(688 + 52 * i, 95, 48, 40); }

constexpr RectF kInfo = pixels(4, 226, 792, 28);
constexpr RectF kBeatOne = pixels(238, 226, 96, 28); // the four beats of the bar, and SET 1
constexpr RectF kOther = pixels(598, 226, 198, 28);  // the scene's other deck
// Where BPM, TEMPO and KEY end, from kInfo.x: over the whole row, or beside the other deck.
constexpr std::array<float, 3> kPairsAlone {766, 1012, 1259}, kPairsBeside {672, 820, 932};
constexpr RectF kPad = pixels(598, 258, 198, 140); // beside the keys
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
    kBankItem, // what the sixteen places below are
    kKeys
};
constexpr std::string_view kLabels[kKeys] = {"CUE", "PLAY", "RESTART", "SYNC", "QUANTIZE", "JOG", "STRIP", "LOOPS"};
constexpr int kHotCue0 = kKeys, kPadItem = kHotCue0 + base::kPads, kOtherItem = kPadItem + 1,
              kBeatOneItem = kOtherItem + 1, kBackItem = kBeatOneItem + 1,
              kAheadItem = kBackItem + 1, kItems = kAheadItem + 1;

// The loop keys, in the hot cues' places.
using Loop = base::LoopAction;
struct LoopKey
{
    std::string_view label;
    Loop action = Loop::Auto;
    int eighths = 0; // of a beat, Auto's
};
constexpr int kReloop = 4, kSlip = 5, kLoops = 14;
constexpr int kLoopsAcross = kLoops - kCuesAcross; // six wide ones over the lengths
constexpr std::array<LoopKey, kLoops> kLoopKeys {{{"LOOP IN", Loop::In},
                                                       {"LOOP OUT", Loop::Out},
                                                       {"HALVE", Loop::Half},
                                                       {"DOUBLE", Loop::Double},
                                                       {"RELOOP", Loop::Reloop},
                                                       {"SLIP", Loop::Slip},
                                                       {"1/4 BEAT", Loop::Auto, 2},
                                                       {"1/2 BEAT", Loop::Auto, 4},
                                                       {"1 BEAT", Loop::Auto, 8},
                                                       {"2 BEATS", Loop::Auto, 16},
                                                       {"4 BEATS", Loop::Auto, 32},
                                                       {"8 BEATS", Loop::Auto, 64},
                                                       {"16 BEATS", Loop::Auto, 128},
                                                       {"32 BEATS", Loop::Auto, 256}}};
bool available(const LoopKey& k, const DeckView& v) noexcept
{
    if (! v.ready())
        return false;
    switch (k.action)
    {
        case Loop::Out: return v.loop.pending();
        case Loop::Half:
        case Loop::Double: return v.loop.active;
        case Loop::Reloop: return v.loop.out > v.loop.in;
        case Loop::Auto: return v.beat > 0;
        case Loop::In:
        case Loop::Slip: break;
    }
    return true;
}

// Three rows of eight: the deck's keys, then the hot cues or the loop keys.
constexpr RectF keyRect(int i) noexcept { return pixels(4 + 74 * i, 258, 70, 40); }
constexpr RectF hotCueRect(int i) noexcept // the lower row, where the loops' lengths are, is the taller one
{
    const int x = 4 + 74 * (i % kCuesAcross);
    return i < kCuesAcross ? pixels(x, 302, 70, 40) : pixels(x, 346, 70, 52);
}
constexpr RectF loopRect(int i) noexcept
{
    if (i >= kLoopsAcross)
        return hotCueRect(kCuesAcross + i - kLoopsAcross);
    const auto left = [](int k) { return 4 + (592 * k + kLoopsAcross / 2) / kLoopsAcross; }; // whole pixels
    return pixels(left(i), 302, left(i + 1) - left(i) - 4, 40);
}
static_assert(static_cast<int>(kKeys) == kCuesAcross);

class DeckPanel final : public Widget, public StripOwner, public HoldOwner, public LeaveGuard
{
public:
    explicit DeckPanel(const BodyArgs& a) noexcept
        : host_(a.host), knobs_(a.host), wave_(a.host, kWave.x, kWave.y, kWaveW, kWaveRows), pad_(a.host, kPad)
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
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Release && (cueHeld_ || hotHeld_))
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
        if (cueHeld_ || hotHeld_)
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
        const RectF song {kBody.x, kWave.y - 4, kBody.w, DeckWave::height(kWaveRows) + 8};
        if (v == nullptr || v->state == DeckView::State::Empty)
            ModuleCard::emptyPlace(dl, ctx, song, tk::radiusM);
        else
            draw::controlFace(dl, ctx.palette, song, draw::plotPanelInk(ctx.palette), tk::radiusS);
        if (v != nullptr && v->ready())
            wave_.draw(dl, ctx, *v, colour), jumps(dl, ctx.palette);
        else
            DeckDisplay::nothing(dl, ctx, isDeck() ? v : nullptr, song);
        info(dl, ctx, v);
        other(dl, ctx, v);
        keys(dl, ctx, v);
        if (v != nullptr && v->loopKeys)
            loops(dl, ctx, *v);
        else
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
        base::DeckLoop<double> loop {}; // (its returning place is the wave's to show)
        bool loopKeys = false, markedBar = false, shift = false;
        friend bool operator== (const Shown&, const Shown&) = default;
    };

    const DeckView* view() const { return host_ != nullptr ? host_->viewAs<DeckView>(kDeckView) : nullptr; }
    // Another track may be selected here, of any type.
    bool isDeck() const { return trackMode(*host_, host_->state().selectedTrack) == 5; } // TrackInfo: DECK
    bool browse() { return host_->open(isDeck() ? "track.browse" : "track.menu"); }
    std::uint32_t trackColour() const { return padInk(*host_, host_->state().selectedTrack); }
    // 0 … 3, the beat of the bar the song is in; below 0 not known.
    int beatOfBar(const DeckView& v) const noexcept { return v.beatOfBar(wave_.seconds(v)); }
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
        s.loop = v->loop;
        s.loop.returning = -1;
        s.loopKeys = v->loopKeys, s.markedBar = v->markedBar, s.shift = host_->state().shift;
        return s;
    }

    // ---- pressing ----

    bool usable(int i) const
    {
        const auto* v = view();
        if (i == kOtherItem)
            return v != nullptr && v->otherTrack > 0;
        if (i == kBeatOneItem)
            return v != nullptr && v->ready() && (host_->state().shift ? v->markedBar : v->beat > 0 && ! v->waiting);
        if (i == kBackItem || i == kAheadItem)
            return v != nullptr && v->ready() && v->beat > 0;
        if (i >= kHotCue0 && i < kPadItem && v != nullptr && v->loopKeys)
            return i < kHotCue0 + kLoops && available(kLoopKeys[static_cast<std::size_t>(i - kHotCue0)], *v);
        return i >= 0 && i < kItems;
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
        else if (i == kOtherItem)
            host_->selectTrack(v->otherTrack);
        else if (i == kBankItem)
            host_->command({kDeckBank, v->loopKeys ? 0 : 1});
        else if (i == kBackItem || i == kAheadItem)
            host_->command({kDeckJump, i == kBackItem ? -jumpBeats() : jumpBeats()});
        else if (i == kBeatOneItem)
            host_->command({kDeckBeatOne, host_->state().shift ? 1 : 0});
        else if (i >= kHotCue0 && v->loopKeys)
        {
            const auto& k = kLoopKeys[static_cast<std::size_t>(i - kHotCue0)];
            host_->command({kDeckLoop, static_cast<int>(k.action), k.eighths});
        }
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
            const bool shift = host_->state().shift;
            if (! shift && host_->state().heldPatternStep() > 0)
                host_->command({"slice.selectPad", i - kHotCue0});
            else
                hotHeld_ = host_->command({kDeckHotCue, i - kHotCue0, shift ? 1 : 0}) && ! shift;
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
        x = std::clamp(x, kBody.x, kBody.right() - 1); // the screen's edges belong to what is beside them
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
        for (int i = 0; i < 2 && v->ready(); ++i)
            if (contains(grown(jumpRect(i)), x, y)) // over the song, which a finger here leaves alone
            {
                if (usable(kBackItem + i))
                    press(focus_ = kBackItem + i);
                return true;
            }
        if (v->ready() && contains(wave_.wholeHit(), x, y))
            wave_.press(*v, x, y, DeckWave::Grip::Aim, nowMs);
        else if (v->ready() && contains(wave_.nearArea(), x, y))
            wave_.press(*v, x, y, DeckWave::Grip::Touch, nowMs);
        else if (y >= kWave.y && y < kInfo.y - 8 && v->state == DeckView::State::Empty)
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
    int jumpBeats() const { return host_->state().shift ? kShiftedJumpBeats : kJumpBeats; }
    // Half of the gap around each key belongs to it.
    static constexpr RectF grown(RectF r) noexcept { return {r.x - 3.2f, r.y - 3.2f, r.w + 6.4f, r.h + 6.4f}; }
    int itemAt(float x, float y) const
    {
        for (int i = 0; i < kKeys; ++i)
            if (contains(grown(keyRect(i)), x, y))
                return i;
        const auto* v = view();
        const bool loops = v != nullptr && v->loopKeys;
        for (int i = 0; i < (loops ? kLoops : base::kPads); ++i)
            if (contains(grown(loops ? loopRect(i) : hotCueRect(i)), x, y))
                return kHotCue0 + i;
        if (contains(kBeatOne, x, y) && usable(kBeatOneItem))
            return kBeatOneItem;
        return usable(kOtherItem) && contains(kOther, x, y) ? kOtherItem : -1;
    }
    void endCue()
    {
        if (std::exchange(cueHeld_, false))
            host_->command({kDeckCue, 0});
        if (std::exchange(hotHeld_, false))
            host_->command({kDeckHotCueUp});
    }
    void drop() // the finger is gone, or goes on elsewhere
    {
        wave_.drop();
        pad_.drop();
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
    // The song shows through them.
    void jumps(DrawList& dl, const tk::Palette& p) const
    {
        for (int i = 0; i < 2; ++i)
        {
            const auto r = jumpRect(i);
            const bool on = usable(kBackItem + i);
            dl.fill(r, theme::withOpacity(p.surface2, 0.45f), tk::radiusS);
            dl.stroke(r, theme::withOpacity(on ? p.text1 : p.text3, 0.55f), 1.6f, tk::radiusS);
            FixedText<4> text; // lint-ok: text size. "+16"
            text.format("%+d", i == 0 ? -jumpBeats() : jumpBeats());
            dl.text(r.x + r.w / 2, CapMid {r.y + r.h / 2}, Align::Centre, TextStyleId::Value, on ? p.text1 : p.text3,
                    text.view());
            if (focus_ == kBackItem + i)
                draw::focusRing(dl, p, r, tk::radiusS);
        }
    }
    // The scene's other deck: a tap goes to it.
    void other(DrawList& dl, const UiContext& ctx, const DeckView* v) const
    {
        if (v == nullptr || v->otherTrack <= 0)
            return;
        const auto& p = ctx.palette;
        const float mid = kOther.y + kOther.h / 2;
        const bool focused = focus_ == kOtherItem;
        draw::controlFace(dl, p, kOther, p.surface2, tk::radiusS, focused);
        chip(dl, p, {kOther.x + 8, mid - 14, 36, 28}, v->otherTrack);
        TrackTile::drawName(dl, ctx, kOther.x + 56, mid, kOther.w - 68, TextStyleId::Label, p.text2,
                            v->otherName.empty() ? std::string_view("NO SONG") : v->otherName);
        if (focused)
            draw::focusRing(dl, p, kOther, tk::radiusS);
    }
    // What the deck does. Its loop stands in for a plain PLAYING or PAUSED, which the PLAY key says too.
    void doing(DrawList& dl, const tk::Palette& p, const DeckView& v, float x, float y) const
    {
        const bool plain = ! v.held && ! v.cueing && ! (v.playing && (v.waiting || v.nudging() != 0));
        FixedText<24> loop;
        if (v.error.empty() && (plain || v.loop.error != base::LoopError::None))
            loopText(v, loop);
        const bool loops = ! loop.view().empty();
        dl.text(x, CapMid {y}, Align::Left, TextStyleId::Caption, loops ? p.warn : DeckDisplay::inkOf(v, p),
                loops ? loop.view() : v.error.empty() ? DeckDisplay::doing(v) : std::string_view("NO DISK"));
    }
    // What its loop is, or why there is none.
    static void loopText(const DeckView& v, FixedText<24>& out)
    {
        using Error = base::LoopError;
        const auto& l = v.loop;
        const auto* name = l.slip ? "SLIP" : "LOOP";
        if (l.error != Error::None)
            out.set(l.error == Error::Short ? "TOO SHORT" : l.error == Error::Long ? "TOO LONG"
                    : l.error == Error::End ? "SONG END" : "NO BEATS");
        else if (l.pending())
            out.set("SET LOOP OUT");
        else if (l.active && v.beat > 0)
            out.format("%s %.3g", name, (l.out - l.in) / v.beat);
        else if (l.active)
            out.format("%s %.2f s", name, l.out - l.in);
        else if (l.slip)
            out.set(name);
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
        const float rest = kInfo.x + (hours ? 196.0f : 224.0f);
        dl.text(rest, CapMid {mid + 9}, Align::Left, TextStyleId::Value, p.text2, minus.view());
        doing(dl, p, *v, rest, mid - 15);

        // The beat of the bar, one lamp each, on the key that moves its first one.
        const int beat = beatOfBar(*v);
        const bool reset = host_->state().shift;
        draw::controlFace(dl, p, kBeatOne, usable(kBeatOneItem) ? p.surface2 : p.surface1, tk::radiusS, focus_ == kBeatOneItem);
        dl.text(kBeatOne.x + kBeatOne.w / 2, CapMid {mid - 9}, Align::Centre, TextStyleId::Caption,
                ! usable(kBeatOneItem) ? p.text3 : v->markedBar ? p.accent : p.text1, reset ? "RESET 1" : "SET 1");
        if (focus_ == kBeatOneItem)
            draw::focusRing(dl, p, kBeatOne, tk::radiusS);
        for (int i = 0; i < 4; ++i)
        {
            const RectF lamp {kBeatOne.x + 11.2f + 33.6f * static_cast<float>(i), mid + 5, 30.4f, 12};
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
        const auto& ends = v->otherTrack > 0 ? kPairsBeside : kPairsAlone;
        pair(kInfo.x + ends[0], "BPM", bpm.view(), v->beat > 0 ? p.text1 : p.text2);
        pair(kInfo.x + ends[1], "TEMPO", tempo.view(), p.text1);
        pair(kInfo.x + ends[2], "KEY", key.view(), v->key != 0 ? p.accent : p.text1);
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
            else if (i == kBankItem && v != nullptr) // its legend is what a tap brings; lit while a loop runs unseen
            {
                m.disabled = false;
                lit = ready && v->loop.active && ! v->loopKeys;
                if (v->loopKeys)
                    m.label = "HOT", m.line2 = "CUES";
            }
            m.style = lit ? ButtonStyle::Primary : ButtonStyle::Plain;
            Button::draw(dl, ctx, keyRect(i), m);
        }
    }
    void loops(DrawList& dl, const UiContext& ctx, const DeckView& v) const
    {
        const auto& l = v.loop;
        const double beats = l.active && v.beat > 0 ? (l.out - l.in) / v.beat : 0.0;
        for (int i = 0; i < kLoops; ++i)
        {
            const auto& k = kLoopKeys[static_cast<std::size_t>(i)];
            const bool lit = (k.action == Loop::In && l.pending()) || (i == kReloop && l.active) || (i == kSlip && l.slip) ||
                             (k.eighths > 0 && std::abs(beats - k.eighths / 8.0) < 0.01);
            ButtonModel m {.label = k.label, .style = lit ? ButtonStyle::Primary : ButtonStyle::Plain,
                           .disabled = ! available(k, v), .focused = focus_ == kHotCue0 + i};
            if (i == kReloop && l.active)
                m.label = "EXIT";
            Button::draw(dl, ctx, loopRect(i), m);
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
    bool cueHeld_ = false, hotHeld_ = false; // CUE is pressed here, or a hot cue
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
