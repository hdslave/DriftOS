// SLICE (track.playback.setSlice): the selected SAMPLE track's slices, as its pads play them in SLICE mode. SHIFT + SLICE,
// PLAYBACK › SLICE and SAMPLING/EDIT › SLICE open it. Three pages, one job each:
//   SOUND        SoundPage.cpp  hear the slices; REVERSE, PITCH and LEVEL of each
//   CUTS         CutsPage.cpp   where they begin and end
//   COPY / SAVE  CopyPage.cpp   a copy on another pad, or WAV files
// This file is what stands on all of them: the top row, the touch rules for every key (SlicePages.h Press), the pads, the
// selector, the knob strip, and what the screen says of a track without slices. The surface keeps the pads in SLICE mode
// while the screen shows slices (surface::kSliceMode).
//   pads      a hit plays its slice and picks it, on every page
//   selector  turn: zoom on CUTS, the slice elsewhere; push: the slice sounds while it is held
//   SHIFT     finer steps, and REDO for UNDO
//   strip     SOUND        SLICE No. | REVERSE | PITCH | LEVEL
//             CUTS         SLICE No. | POSITION (the green line) | START | END | PADS | PAD COLOR
//             COPY / SAVE  SLICE No. | PADS
// The page, the slice, LISTEN and the zoom are kept per track for the session (UiState::slicePlaces). The slices come from
// the "slices" view; every edit is a UiCommand (Commands.md).
#include "gui/screens/setslice/SlicePages.h"

#include "gui/screens/ampenvelope/Mode2000View.h"

#include "gui/core/Columns.h"
#include "gui/core/Feeds.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/WaveNav.h"
#include "gui/widgets/WaveTouch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace gui::screens
{
namespace
{
using Kind = hal::ControlEvent::Kind;
using slice::Press;
using slice::Shows;
using slice::View;

constexpr RectF kTabs {16, 152, 600, 72}, kPageKey {632, 152, 176, 72}, kPadsKey {824, 152, 168, 72}; // lint-ok: the page margin
constexpr RectF kPlayKey {1008, 152, 120, 72}, kUndoKey {1144, 152, 120, 72};
constexpr RectF kLoadKey {232, 436, 400, 96}, kRecordKey {648, 436, 400, 96};
constexpr RectF tab(int i) noexcept { return {kTabs.x + 200 * static_cast<float>(i), kTabs.y, 200, kTabs.h}; }
enum : int { kSound, kCuts, kCopy };
// A second touch on a key this soon after it was let go is the glass bouncing. Keys that people tap fast wait less.
constexpr double kBounceMs = 200, kFastMs = 60;
double bounceMs(const slice::Key& key) noexcept
{
    if (key.press == Press::Hold)
        return 0;
    return key.press == Press::Repeat || key.id == slice::kUndo || key.id == slice::kPads ? kFastMs : kBounceMs;
}

// ---- strip columns (view values: no parameter stands behind them) ----
enum Column : int { kNumber, kPosition, kStart, kEnd, kPadBank, kColour, kReverseOn, kPitch, kLevel, kColumnCount };
constexpr std::array<std::string_view, kColumnCount> kKeys {"slice.selected", "slice.position", "slice.start",
                                                            "slice.end", "slice.area", "slice.colour",
                                                            "slice.reverse", "slice.pitch", "slice.level"};
ColumnSpec column(std::string_view label, ColumnSpec::Kind kind, float lo, float hi, float coarse = 1)
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = lo;
    c.maxValue = hi;
    c.coarseStep = coarse;
    c.bipolar = lo < 0;
    return c;
}
const std::array<ColumnSpec, kColumnCount>& columns()
{
    static const std::array<ColumnSpec, kColumnCount> specs = [] {
        using K = ColumnSpec::Kind;
        constexpr float kFrames = 16777215.0f; // what a float counts exactly
        auto colour = *gui::columns::find("track.colour");
        colour.minValue = -1; // AUTO
        return std::array<ColumnSpec, kColumnCount> {
            column("SLICE No.", K::Integer, 1, base::kSlices), column("POSITION", K::Integer, 0, kFrames),
            column("START", K::Integer, 0, kFrames), column("END", K::Integer, 0, kFrames),
            column("PADS", K::Integer, 0, base::kSlices / base::kPads - 1), colour, column("REVERSE", K::Bool, 0, 1),
            column("PITCH", K::Continuous, -base::kSlicePitchCents, base::kSlicePitchCents, 100), // cents: SHIFT turns single ones
            column("LEVEL", K::Continuous, base::kSliceLevelMin, base::kSliceLevelMax, 10)};       // tenths of a dB
    }();
    return specs;
}
constexpr std::array<StripSpec, 3> kStrips {{{"SLICE", {"slice.selected", "slice.reverse", "slice.pitch", "slice.level", "", ""}},
                                             {"SLICE", {"slice.selected", "slice.position", "slice.start", "slice.end", "slice.area",
                                                        "slice.colour"}},
                                             {"SLICE", {"slice.selected", "", "", "", "slice.area", ""}}}};

class SliceBody final : public Widget, public StripOwner, public HoldOwner
{
public:
    explicit SliceBody(ScreenHost& h)
        : desk_(h), cuts_(slice::cutsPage(desk_)), sound_(slice::soundPage(desk_)), copy_(slice::copyPage(desk_))
    {
    }
    RectF bounds() const noexcept override { return layout::bodyRects(BodyTemplate::Full).content; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        tick(ctx.nowMs);
        const auto v = desk_.view();
        shown_ = v.shows;
        drawTop(dl, ctx, v);
        if (v.shows == Shows::Slices)
        {
            page().frame();
            page().draw(dl, ctx, v, held_.id);
        }
        else
            drawNone(dl, ctx, v);
        playhead_ = playing();
    }

    bool dirty(double nowMs) const override
    {
        if (shown_ != Shows::Slices)
            return desk_.view().shows != shown_;
        const auto* s = desk_.host.viewAs<SliceView>("slices");
        return playing() || playhead_ || desk_.sound.due(nowMs) || repeats(nowMs) || page().moving() ||
               (! down_ && s != nullptr && s->hitSerial != 0 && s->hitSerial != desk_.place().seenHit);
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        tick(ctx.nowMs);
        const auto v = desk_.view();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (v.shows != Shows::Slices)
                return true;
            if (desk_.place().page == kCuts)
                cuts_->zoom(v, desk_.host.state().shift ? e.value * 0.25 : e.value);
            else
                step(v, e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush)
        {
            if (e.kind == Kind::Release)
                desk_.sound.release(desk_.host);
            else if (const char* no = refusal(slice::kPlay, v))
                desk_.host.showToast(no);
            else
                desk_.sound.press(desk_.host, v, v.selected);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown)
            return down(x, y, ctx.nowMs, v);
        if (e.value == touch::kDrag)
            drag(x, y, ctx.nowMs, v);
        else
            up(ctx.nowMs, v);
        return true;
    }

    void releaseHold() override { letGo(); }

    // ---- strip ----
    const StripSpec* contextualStrip() const override { return &kStrips[static_cast<std::size_t>(desk_.place().page)]; }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        const auto at = std::ranges::find(kKeys, key);
        return at == kKeys.end() ? nullptr : &columns()[static_cast<std::size_t>(at - kKeys.begin())];
    }
    void stripColumn(int, ParamColumnModel& c) const override
    {
        const int which = columnOf(c.spec);
        if (which < 0)
            return;
        const auto v = desk_.view();
        if (v.shows != Shows::Slices)
        {
            c.disabled = true;
            c.valueText = "\xE2\x80\x93"; // –
            return;
        }
        auto& text = text_[static_cast<std::size_t>(which)];
        auto& sub = sub_[static_cast<std::size_t>(which)];
        const int k = v.selected;
        switch (which)
        {
        case kNumber:
            c.value = static_cast<float>(k + 1);
            text.format("%d", k + 1);
            if (((v.silent >> k) & 1u) != 0)
                c.subReadout = amp2000::kTooShortColumn;
            break;
        case kPosition:
        case kStart:
        case kEnd:
        {
            const auto frame = which == kPosition ? cuts_->line(v) : cuts_->cutFrame(v, which == kEnd);
            const double seconds = static_cast<double>(frame) / v.rate;
            const int minutes = static_cast<int>(seconds / 60);
            text.format("%d:%06.3f", minutes, seconds - 60.0 * minutes);
            sub.format("%lld", static_cast<long long>(frame));
            c.subReadout = sub.view();
            c.readOnly = which == kEnd && k + 1 >= v.count(); // the last slice ends with the sample
            c.stepped = ! c.readOnly;
            break;
        }
        case kPadBank:
            text = bankText(v);
            c.stepped = true;
            c.disabled = refusal(slice::kPads, v) != nullptr;
            break;
        case kColour:
        {
            const bool own = ((v.slices->colourOverrides >> k) & 1u) != 0;
            c.value = own ? static_cast<float>(v.slices->colours[static_cast<std::size_t>(k)]) : -1.0f;
            c.stepped = true;
            if (own)
                return; // the column names it
            text.set("AUTO");
            break;
        }
        case kReverseOn:
            c.value = v.reversed(k) ? 1.0f : 0.0f;
            text.set(v.reversed(k) ? "ON" : "OFF");
            c.disabled = desk_.stretch() == slice::kStretchWave;
            break;
        case kPitch:
            c.value = static_cast<float>(v.pitch(k));
            text = slice::pitchText(v.pitch(k));
            c.disabled = desk_.stretch() == slice::kStretchResample;
            break;
        default: // LEVEL
            c.value = static_cast<float>(v.level(k));
            text = slice::levelText(v.level(k));
            break;
        }
        c.valueText = text.view();
    }
    long long stripSteps(int, const ColumnSpec& spec, bool fine) const override
    {
        const int which = columnOf(&spec);
        if (which == kPitch || which == kLevel)
            return -1;
        const auto v = desk_.view();
        const bool frames = which == kPosition || which == kStart || which == kEnd;
        return frames && ! fine && v.shows == Shows::Slices ? v.frames / cuts_->coarseStep(v) : 0; // the others entry by entry
    }
    bool stripTurn(int, const ColumnSpec& spec, int detents, bool fine) override
    {
        const auto v = desk_.view();
        const int which = columnOf(&spec), k = v.selected;
        if (which < 0 || v.shows != Shows::Slices)
            return which >= 0;
        switch (which)
        {
        case kNumber: step(v, detents); return true;
        case kPosition: cuts_->turnLine(v, detents, fine); return true;
        case kPadBank:
            desk_.select(v, std::clamp(v.bank() / slice::kBank + detents, 0, (v.count() - 1) / slice::kBank) * slice::kBank);
            return true;
        case kColour:
        {
            const int now = ((v.slices->colourOverrides >> k) & 1u) != 0 ? v.slices->colours[static_cast<std::size_t>(k)] : -1;
            const int next = std::clamp(now + detents, -1, static_cast<int>(spec.maxValue));
            if (next != now)
                desk_.edit("slice.setColour", v, next);
            return true;
        }
        case kStart:
        case kEnd: cuts_->turnCut(v, which == kEnd, detents, fine); break;
        case kReverseOn: desk_.edit("slice.setReverse", v, detents > 0 ? 1 : 0); break;
        case kPitch:
        case kLevel:
        {
            const int now = which == kPitch ? v.pitch(k) : v.level(k);
            const int next = static_cast<int>(std::lround(spec.step(static_cast<float>(now), detents, fine)));
            if (next == now)
                return true;
            desk_.edit(which == kPitch ? "slice.setPitch" : "slice.setLevel", v, next);
            break;
        }
        default: return true;
        }
        desk_.sound.changed(nowMs_);
        return true;
    }

private:
    slice::Page& page() const noexcept
    {
        const int at = desk_.place().page;
        return at == kSound ? *sound_ : at == kCuts ? static_cast<slice::Page&>(*cuts_) : *copy_;
    }
    static int columnOf(const ColumnSpec* spec) noexcept
    {
        const auto& all = columns();
        return spec >= all.data() && spec < all.data() + all.size() ? static_cast<int>(spec - all.data()) : -1;
    }
    bool playing() const // a playhead moves on the page
    {
        return desk_.place().page != kCopy && desk_.host.feeds().position(desk_.host.state().selectedTrack) >= 0;
    }
    bool repeats(double nowMs) const noexcept { return held_.id >= 0 && held_.press == Press::Repeat && nowMs >= repeatMs_; }

    void tick(double nowMs) const
    {
        nowMs_ = nowMs;
        if (! down_) // a pad hit under a held key or grip picks its slice when the finger lifts
            desk_.followPads();
        const auto v = desk_.view();
        // Another track, scene or sample came under the finger.
        if (down_ && (v.track != downTrack_ || v.scene != downScene_ || v.frames != downFrames_))
            letGo();
        if (repeats(nowMs))
        {
            if (refusal(held_.id, v) != nullptr) // the end of the range
                held_ = {-1, {}};
            else
                page().act(held_.id, v, nowMs);
            repeatMs_ = nowMs + WaveNav::kRepeatMs;
        }
        desk_.sound.tick(desk_.host, desk_.view(), desk_.place().listen, nowMs);
    }

    void letGo() const
    {
        held_ = {-1, {}};
        down_ = following_ = false;
        for (slice::Page* p : {sound_.get(), static_cast<slice::Page*>(cuts_.get()), copy_.get()})
            p->cancel();
        desk_.sound.release(desk_.host);
    }

    // Another slice by the selector, SLICE No. or its keys: heard like a change.
    void step(const View& v, int by)
    {
        const int next = std::clamp(v.selected + by, 0, v.count() - 1);
        if (next == v.selected)
            return;
        desk_.select(v, next);
        desk_.sound.changed(nowMs_);
    }

    // ---- keys ----
    slice::Keys keys(const View& v) const
    {
        using namespace slice;
        Keys out;
        for (int i = 0; i < 3; ++i)
            out.add(kSoundTab + i, tab(i), Press::Touch);
        out.add(desk_.place().page == kCuts ? kZeroSnap : kListen, kPageKey, Press::Touch);
        out.add(kPads, kPadsKey, Press::Touch);
        out.add(kPlay, kPlayKey, Press::Hold);
        out.add(kUndo, kUndoKey, Press::Touch);
        if (v.shows == Shows::Slices)
            page().keys(v, out);
        else if (offersSample(v))
        {
            out.add(kLoad, kLoadKey);
            out.add(kRecord, kRecordKey);
        }
        return out;
    }
    static bool offersSample(const View& v) noexcept { return v.shows == Shows::NoSample || v.shows == Shows::Missing; }

    const char* refusal(int id, const View& v) const
    {
        using namespace slice;
        if (id == kUndo || id == kLoad || id == kRecord)
            return nullptr;
        if (v.shows != Shows::Slices)
            return v.shows == Shows::OtherTrack ? "Slices belong to SAMPLE tracks"
                   : v.shows == Shows::Loading  ? "The sample is still loading"
                                                : "Load or record a sample first";
        if (id == kPads)
            return v.count() > kBank ? nullptr : "The pads play every slice already";
        return id < kUndo ? nullptr : page().refusal(id, v);
    }

    void act(int id, const View& v, double nowMs)
    {
        using namespace slice;
        auto& at = desk_.place();
        switch (id)
        {
        case kSoundTab:
        case kCutsTab:
        case kCopyTab:
            letGo();
            at.page = id - kSoundTab;
            break;
        case kListen: at.listen = ! at.listen; break;
        case kZeroSnap: setTrackParam(desk_.host, "wave.zeroSnap", v.track + 1, desk_.zeroSnap() ? 0.0f : 1.0f); break;
        case kPads: desk_.nextBank(v); break;
        case kPlay: desk_.sound.press(desk_.host, v, v.selected); break;
        case kUndo: desk_.host.command({desk_.host.state().shift ? "wave.redo" : "wave.undo"}); break;
        case kLoad: desk_.host.open("track.browse"); break;
        case kRecord: desk_.host.open("sampling.edit"); break;
        default: page().act(id, v, nowMs); break;
        }
    }

    // ---- touch ----
    bool down(float x, float y, double nowMs, const View& v)
    {
        letGo();
        downTrack_ = v.track;
        downScene_ = v.scene;
        downFrames_ = v.frames;
        downX_ = x;
        downY_ = y;
        touched_ = -1;
        const auto list = keys(v);
        for (const auto& key : list.all())
        {
            if (! contains(key.r, x, y))
                continue;
            down_ = true;
            if (const char* no = refusal(key.id, v))
            {
                desk_.host.showToast(no);
                return true;
            }
            const bool bounced = key.id == liftedId_ && nowMs - liftedMs_ < bounceMs(key);
            if (bounced && key.press != Press::Repeat)
                return true;
            touched_ = key.id;
            if (key.press != Press::Lift && ! bounced)
                act(key.id, v, nowMs);
            if (key.press != Press::Touch)
                held_ = key;
            repeatMs_ = nowMs + WaveNav::kRepeatAfterMs;
            return true;
        }
        down_ = following_ = v.shows == Shows::Slices && page().down(x, y, nowMs, v);
        return down_;
    }
    void drag(float x, float y, double nowMs, const View& v)
    {
        if (following_)
            page().drag(x, y, nowMs, v);
        else if (held_.id >= 0 && held_.press != Press::Hold && ! contains(held_.r, x, y) &&
                 std::max(std::fabs(x - downX_), std::fabs(y - downY_)) > WaveTouch::kSlop)
        { // slid off the key, further than a tap drifts: it does nothing
            held_ = {-1, {}};
            touched_ = -1;
        }
    }
    void up(double nowMs, const View& v)
    {
        const auto key = std::exchange(held_, {-1, {}});
        down_ = false;
        if (touched_ >= 0)
        {
            liftedId_ = std::exchange(touched_, -1);
            liftedMs_ = nowMs;
        }
        if (std::exchange(following_, false))
            page().up(nowMs, v);
        else if (key.id >= 0 && key.press == Press::Hold)
            desk_.sound.release(desk_.host);
        else if (key.id >= 0 && key.press == Press::Lift)
        {
            if (const char* no = refusal(key.id, v)) // an UNDO or a take since the touch
                desk_.host.showToast(no);
            else
                act(key.id, v, nowMs);
        }
    }

    // ---- drawing ----
    static slice::ShortText bankText(const View& v)
    {
        slice::ShortText text;
        text.format("%d \xE2\x80\x93 %d", v.bank() + 1, std::min(v.bank() + slice::kBank, v.count())); // –
        return text;
    }
    void drawTop(DrawList& dl, const UiContext& ctx, const View& v) const
    {
        using namespace slice;
        static constexpr std::string_view kNames[] {"SOUND", "CUTS", "COPY / SAVE"};
        const bool none = v.shows != Shows::Slices, onCuts = desk_.place().page == kCuts;
        drawChoice(dl, ctx, kTabs, kNames, desk_.place().page, none);
        const bool on = onCuts ? desk_.zeroSnap() : desk_.place().listen;
        drawKey(dl, ctx, kPageKey, {.label = onCuts ? "ZERO SNAP" : "LISTEN", .hint = on ? "ON" : "OFF", .disabled = none, .lamp = on});
        ShortText bank;
        if (! none)
            bank = bankText(v);
        drawKey(dl, ctx, kPadsKey, {.label = "PADS", .hint = bank.view(), .disabled = refusal(kPads, v) != nullptr});
        drawKey(dl, ctx, kPlayKey, {.label = "PLAY", .pressed = held_.id == kPlay, .disabled = none, .primary = true});
        drawKey(dl, ctx, kUndoKey, {.label = desk_.host.state().shift ? "REDO" : "UNDO"});
    }
    // A track without slices: what it is, and the way to get some.
    void drawNone(DrawList& dl, const UiContext& ctx, const View& v) const
    {
        static constexpr std::array<std::string_view, 6> kTypes {"",         "a MIDI",   "a THRU",
                                                                "an AS-1",  "a PLUGIN", "a DECK"}; // trackMode
        const auto& p = ctx.palette;
        const auto type = kTypes[static_cast<std::size_t>(trackMode(desk_.host, v.track + 1))];
        FixedText<64> what, more;
        switch (v.shows)
        {
        case Shows::OtherTrack:
            what.set("Slices belong to SAMPLE tracks.");
            more.format("Track %d is %.*s track.", v.track + 1, static_cast<int>(type.size()), type.data());
            break;
        case Shows::Loading: what.format("The sample of track %d is loading.", v.track + 1); break;
        case Shows::Missing:
            what.format("The sample of track %d is missing.", v.track + 1);
            more.set("Load or record another one to slice it.");
            break;
        default:
            what.format("Track %d has no sample yet.", v.track + 1);
            more.set("Load or record one, and the pads play its slices.");
            break;
        }
        const float cx = layout::canvasW / 2;
        const bool keysBelow = offersSample(v);
        const float y = keysBelow ? 320 : 388;
        dl.text(cx, CapMid {y}, Align::Centre, TextStyleId::Value, p.text1, what.view());
        dl.text(cx, CapMid {y + 44}, Align::Centre, TextStyleId::Title, p.text2, more.view());
        if (! keysBelow)
            return;
        slice::drawKey(dl, ctx, kLoadKey, {.label = "LOAD A SAMPLE", .hint = "from BROWSE", .pressed = held_.id == slice::kLoad});
        slice::drawKey(dl, ctx, kRecordKey, {.label = "RECORD A SAMPLE", .hint = "in SAMPLING/EDIT", .pressed = held_.id == slice::kRecord});
    }

    mutable slice::Desk desk_;
    std::unique_ptr<slice::CutsPage> cuts_;
    std::unique_ptr<slice::Page> sound_, copy_;
    mutable slice::Key held_ {-1, {}};               // the key under the finger, id -1 = none
    mutable bool down_ = false, following_ = false;  // a finger is on the screen; … and the page follows it
    int downTrack_ = 0, touched_ = -1, liftedId_ = -1; // the key touched now, and the last one let go
    std::uint64_t downScene_ = 0;
    std::int64_t downFrames_ = 0;
    float downX_ = 0, downY_ = 0;
    double liftedMs_ = -kBounceMs;
    mutable double repeatMs_ = 0, nowMs_ = 0;
    mutable Shows shown_ = Shows::Slices; // as drawn last
    mutable bool playhead_ = false;
    mutable std::array<slice::ShortText, kColumnCount> text_ {}, sub_ {};
};

std::unique_ptr<Widget> makeSliceBody(const ScreenSpec&, const BodyArgs& a) { return std::make_unique<SliceBody>(*a.host); }
} // namespace

void registerSetSlice(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SliceEditor", &makeSliceBody);
    screens.add(ScreenSpec {.id = "track.playback.setSlice",
                            .title = "SLICE",
                            .parent = "track.playback",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "SliceEditor",
                            .strip = kStrips[kSound]});
}
} // namespace gui::screens
