// LIVE SAMPLING (07-ui-design/screens/sampling.md "LIVE SAMPLING", UID-785…789; SMP-020…027; v1
// ui/screens/livesampling/LiveSamplingScreen.cpp; the stock unit's LIVE SAMPLING for the tracks view, the waveform
// view, the pads, SAVE, UNLOAD and INPUT MONITOR). Screen id `sampling.live`, parent TRACK MENU, the SAMPLING/EDIT
// geometry (rail · INPUT meter · content), SCENE | PATTERN enabled (live sampling follows pattern changes).
// The screen's track (live.track: the selected track on entry) is its own: pads, tile taps, the selector and the TRACK
// knob choose it, and the selected track elsewhere stays (a pad outside TRACK mode never selects). REC, SOURCE,
// NUDGE, UNLOAD, SAVE and the waveform view act on it. Each track has its own live take and its own input (SOURCE:
// LINE IN, LINE IN L or R alone, a USB pair or channel, RESAMPLE, one track's output), so tracks record at the same
// time from one input pair: LINE IN L mono on track 12 and LINE IN R mono on track 13, both pads pressed, are two takes. Two views:
//   - TRACKS (on entry): the scene's 16 tracks as tiles in pad order: the number in the pad colour, a SAMPLE track's
//     TIME STRETCH and playback glyph (another kind's type), and its sample's name, red while it is an unsaved take. An
//     empty SAMPLE track is recordable: a red frame, and the REC LENGTH as a bar with a tick a beat (a bar above 4
//     BEATS), or RECORDABLE for 1/4 and 1/2 BEAT and MANUAL. Each recording track's tile fills its bar red (RECORDING
//     without a bar), and an armed one's bar blinks, as does one ended by hand until its boundary (STOPPING). The screen's track has a white frame. Under the tiles the
//     RingView (gui/widgets/RingView.h) in a strip: 6 bars back, 2 forward of NOW at 75 %, bar lines, the pending
//     take region (RETRO: the REC LENGTH that ends at the boundary, with a RETRO tag) and the countdown chip, for the
//     screen's track's take, else the first track's that is armed or records.
//   - WAVE (the selector's push, or a tap on the framed tile; the push again or BACK return): the track's number and
//     name (red while unsaved), |<< TRACK >>| buttons, its sample with 16 grid lines and the START / END the track
//     plays (a live take's window, moved by NUDGE) — a stereo sample as two lanes, L over R, a mono one as one — and
//     the take's tools: RENAME, NORMALIZE, OVERDUB / CANCEL OVERDUB and UNDO LAYER (the track's live take; one OVERDUB at a
//     time) and SAVE ALL LIVE TAKES.
// The selector turns the screen's track (wraps 16 → 1); SHIFT + push gives the rotary to the rail.
//   - Rail (compact, five items): REC (Rec Toggle: off / armed blinking — starts at the next pattern-quantize
//     boundary, with PLAY when stopped — / recording), SOURCE (the track's input for its takes, `live.source`: the
//     side's tag and the source; opens the SOURCE picker, gui/popups/SourcePicker.h, not while the track's take is
//     armed, records or overdubs; the input monitor follows the screen's track's), SOFT
//     LIMITER, UNLOAD (the track's sample leaves it at once, undoable; on the last live take's track the sample from
//     before the take comes back) and SAVE (the track's unsaved take stays as it is in Recordings/, at once, no name
//     asked: it is named already).
//   - The pads, as on the stock unit's LIVE SAMPLING, in the PLAY and TRACK pad modes (the surface still plays them):
//     a pad picks its track; an empty SAMPLE track's pad also starts a take there: at once while the transport is
//     stopped for a forward take, at the next PATTERN QUANTIZE boundary while it plays. The pad of a track armed or
//     recording disarms it or ends the take on the next such boundary (the shorter take is kept; at once while
//     stopped, or with PATTERN QUANTIZE OFF). While takes are armed or record, another empty track's pad
//     arms it too: its take records beside them, if its input is of their pair (LINE IN, its L or R alone; a USB
//     pair, its channels; RESAMPLE; the same track); another pair is refused with a toast.
//   - Knobs TRACK (the screen's track; SHIFT + knob 1 = its SOURCE), REC LENGTH
//     (1/4 BEAT … 32 BEATS, MANUAL, TRACK CYCLE; 4 BEATS first; tap or SHIFT + knob 2 for REC START), LOOP AFTER REC (ON first), NUDGE (shown in ms, one 64-frame step
//     per detent, one frame with SHIFT; the take window follows live, SMP-024), RETRO (live.retro: short takes grab the latest
//     completed window and 32-beat takes end at the next PATTERN QUANTIZE boundary; every take is written
//     to <library>/Recordings), INPUT MONITOR (OFF first; SHIFT + knob 6 = MONITOR LEVEL, project.monitorVolume, as
//     the sub-readout).
// While the screen is open live mode is on and the input monitor follows INPUT MONITOR (`live.screen`); both go off
// when it closes. The REC key arms / disarms like the rail item. The sampler is the app's (the "sampling" view,
// sampling/Commands.md).
#include "gui/screens/sampling/SamplingParts.h"

#include "gui/popups/SourceButton.h"
#include "gui/popups/SourcePicker.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/RingView.h"
#include "gui/widgets/TrackTile.h"
#include "gui/widgets/WaveformEditor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <tuple>
#include <utility>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace smp = sampling;
using Kind = hal::ControlEvent::Kind;
using smp::LiveState;

constexpr int kRailRec = 0, kRailSource = 1, kRailLimiter = 2, kRailUnload = 3, kRailSave = 4;
constexpr int kColTrack = 0, kColLength = 1, kColMonitor = 5;
constexpr std::string_view kLengthKey = "live.length";
constexpr std::string_view kMonitorLevel = "project.monitorVolume";

// TRACKS: 4 × 4 tiles over the editor's columns (x 328 … 1184), the ring strip under them.
constexpr float kAreaX = 328, kTileW = 208, kTileH = 68, kGap = 8;
constexpr float kRingY = L::contentTop + 4 * kTileH + 3 * kGap + kGap, kRingH = L::contentBottom - kRingY;
constexpr RectF tileRect(int track0) noexcept // pad order: track 1 bottom left
{
    const int col = track0 % 4, row = 3 - track0 / 4;
    return {kAreaX + (kTileW + kGap) * static_cast<float>(col),
            L::contentTop + (kTileH + kGap) * static_cast<float>(row), kTileW, kTileH};
}
// WAVE: the header row, the waveform, the tools row.
constexpr RectF kPrev {968, L::contentTop, 64, 40}, kNext {1120, L::contentTop, 64, 40};
constexpr RectF kRename {824, L::contentTop, 120, 40};
constexpr RectF kWave {kAreaX, L::contentTop + 48, 856, 360};
constexpr int kTools = 4;
constexpr RectF toolRect(int i) noexcept
{
    return {kAreaX + (kTileW + kGap) * static_cast<float>(i), L::contentBottom - 56, kTileW, 56};
}

// A track's SOURCE (its input for its live takes, live.source) is fixed while a take of it is armed or records
// (SMP-001; the arm took the input) and while its overdub is armed or recording: the rail item, its look, SHIFT +
// knob 1, and a SOURCE picker still open when REC lands (REC passes popups). The session refuses it then too.
bool liveSourceLocked(ScreenHost& host, int track)
{
    const smp::Settings settings(&host);
    const auto* v = settings.view();
    const auto* hb = v != nullptr ? v->hub : nullptr;
    if (hb == nullptr)
        return false;
    const auto& l = hb->status.lane(track);
    const auto ls = static_cast<LiveState>(l.liveState.load(std::memory_order_acquire));
    const auto od = static_cast<base::capture::OverdubState>(l.overdubState.load(std::memory_order_acquire));
    return ls == LiveState::Recording || ls == LiveState::Armed || od == base::capture::OverdubState::Armed ||
           od == base::capture::OverdubState::Recording;
}
// A track's input for its live takes, as the session keeps it.
int liveSourceOf(const smp::Settings& settings, int track)
{
    const auto* v = settings.view();
    return v != nullptr ? v->liveSources[static_cast<std::size_t>(track & (base::kTracks - 1))] : 0;
}

class LiveSampling final : public Widget, public RailOwner, public StripOwner, public LeaveGuard
{
public:
    enum class View
    {
        Tracks,
        Wave
    };

    explicit LiveSampling(const BodyArgs& a) : host_(a.host), settings_(a.host)
    {
        ring_.setRect(kRingY, kRingH);
        if (host_ == nullptr)
            return;
        settings_.set(kLiveTrack, static_cast<float>((host_->state().selectedTrack - 1) & (base::kTracks - 1)));
        host_->command({"live.screen", 1, 0, 0}); // live mode, the input monitor as INPUT MONITOR says
    }
    ~LiveSampling() override
    {
        if (host_ == nullptr)
            return;
        host_->command({"live.screen", 0, 0, 0});
        if (channelsAsked_ >= 0)
            host_->command({"samples.channels", 0, 0, 0});
    }
    RectF bounds() const noexcept override { return {224, L::contentTop, 1040, L::contentH}; }
    View view() const noexcept { return view_; }

    int scene() const noexcept { return (host_->state().scene - 1) & (base::kTracks - 1); }
    // The screen's track (live.track, 0-based): the selected track on entry, then its own (pads, taps, the selector
    // and knob 1 choose it here; the selected track elsewhere stays, as a pad outside TRACK mode never selects).
    int track0() const { return static_cast<int>(std::lround(settings_.get(kLiveTrack))) & (base::kTracks - 1); }
    const base::capture::CaptureHub* hub() const noexcept
    {
        const auto* v = settings_.view();
        return v != nullptr ? v->hub : nullptr;
    }
    // Track t's live take (one per track: tracks record at the same time).
    const base::capture::LiveLaneStatus* lane(int t) const noexcept
    {
        const auto* hb = hub();
        return hb != nullptr ? &hb->status.lane(t) : nullptr;
    }
    LiveState laneState(int t) const noexcept
    {
        const auto* l = lane(t);
        return l != nullptr ? static_cast<LiveState>(l->liveState.load(std::memory_order_acquire)) : LiveState::Idle;
    }
    // Track t's take was ended by hand and records on to its PATTERN QUANTIZE boundary.
    bool stopping(int t) const noexcept
    {
        const auto* l = lane(t);
        return l != nullptr && l->liveStopping.load(std::memory_order_relaxed) != 0;
    }
    // A take armed on track t or recording there, in this scene.
    bool laneBusy(int t) const noexcept
    {
        const auto ls = laneState(t);
        return (ls == LiveState::Armed || ls == LiveState::Recording) &&
               lane(t)->liveScene.load(std::memory_order_relaxed) == scene();
    }
    // The ring strip's take: the screen's track's while it is armed or records, else the first such track's.
    int stripTrack() const noexcept
    {
        if (laneBusy(track0()))
            return track0();
        for (int t = 0; t < base::kTracks; ++t)
            if (laneBusy(t))
                return t;
        return track0();
    }
    bool sourceLocked() const { return host_ != nullptr && liveSourceLocked(*host_, track0()); }
    const TrackSummary& summary(int t) const noexcept
    {
        return host_->state().tracks[static_cast<std::size_t>(t & (base::kTracks - 1))];
    }
    // An empty SAMPLE track: a pad starts a take there (the stock unit's red frame).
    bool recordable(int t) const
    {
        return trackMode(*host_, t + 1) == 0 && ! summary(t).hasContent && sampleOf(*host_, t + 1).empty();
    }
    bool unsavedTake(int t) const noexcept
    {
        const auto* v = settings_.view();
        return v != nullptr && ((v->unsaved >> t) & 1u) != 0;
    }
    bool canUnload() const
    {
        const int t = track0();
        return trackMode(*host_, t + 1) == 0 && (summary(t).hasContent || ! sampleOf(*host_, t + 1).empty()) &&
               ! laneBusy(t);
    }
    bool canSave() const { return unsavedTake(track0()); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        bool recording = false, armed = false; // the REC LED: any track's take
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto state = laneState(t);
            recording = recording || state == LiveState::Recording;
            armed = armed || state == LiveState::Armed;
        }
        host_->state().samplerRec = recording || (armed && std::fmod(ctx.nowMs, 1000.0) < 500.0);
        input_.update(hub(), ctx.nowMs);
        smp::drawInputMeter(dl, ctx, input_, -120.0f);
        if (view_ == View::Wave)
        {
            drawWave(dl, ctx);
            return;
        }
        for (int t = 0; t < base::kTracks; ++t)
            drawTile(dl, ctx, t);
        // The ring strip: the hub's ring and a track's live take (stripTrack), the transport's position and the tempo
        // the bars run at (the view's: a followed source's shown tempo, else the stored one).
        const auto* hb = hub();
        const int shown = stripTrack();
        const auto ls = laneState(shown);
        const auto* v = settings_.view();
        LiveSamplingFeed f;
        f.ring = hb != nullptr ? &hb->ring : nullptr;
        f.sampleRate = hb != nullptr ? hb->sampleRate : 44100.0;
        f.bpm = v != nullptr && v->bpm > 0 ? v->bpm : 120.0;
        f.ppq = v != nullptr ? v->ppq : 0.0;
        // Stopped the view is frozen, except while a take records (a pad's take starts at once while stopped).
        f.playing = (v != nullptr && v->playing) || host_->state().playing || recording;
        f.state = static_cast<int>(ls);
        if (hb != nullptr)
        {
            const auto& s = hb->status;
            const auto& l = s.lane(shown);
            f.sourceStart = s.sourceStart.load(std::memory_order_acquire);
            f.takeStart = l.liveStart.load(std::memory_order_relaxed);
            f.takeLength = l.liveLength.load(std::memory_order_relaxed);
            if (ls == LiveState::Armed || settings_.get(kLiveLength) == base::capture::kLiveTrackCycle)
            {
                f.nextAt = l.next.at.load(std::memory_order_relaxed);
                f.nextCompleted = l.next.completed.load(std::memory_order_relaxed);
                f.nextLength = l.next.length.load(std::memory_order_relaxed);
                f.nextBars = l.next.bars.load(std::memory_order_relaxed);
            }
            else
            {
                f.nextAt = s.liveNextAt.load(std::memory_order_relaxed);
                f.nextCompleted = s.liveNextCompleted.load(std::memory_order_relaxed);
                f.nextLength = s.liveNextLength.load(std::memory_order_relaxed);
                f.nextBars = s.liveNextBars.load(std::memory_order_relaxed);
            }
            f.takeBars = l.liveBars.load(std::memory_order_relaxed);
        }
        f.retro = settings_.get(kLiveRetro) != 0;
        f.colour = padInk(*host_, shown + 1);
        ring_.setFeed(f);
        ring_.update();
        ring_.build(dl, ctx);
    }
    bool dirty(double) const override { return hub() != nullptr; }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Rec && e.kind == Kind::Press)
        {
            toggleRec();
            return true;
        }
        if (hal::isPad(e.control) && e.kind == Kind::Press)
        {
            padHit(hal::indexOf(e.control) - 1);
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn) // the screen's track, 16 → 1 wrapping
        {
            select(((track0() + e.value) % base::kTracks + base::kTracks) % base::kTracks);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            view_ = view_ == View::Tracks ? View::Wave : View::Tracks;
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
            return tap(touch::x(e), touch::y(e));
        return false;
    }

    // --- LeaveGuard: BACK in the waveform view returns to the tracks ------------------------------------------------
    bool mayLeave(std::string_view target) override
    {
        if (! target.empty() || view_ == View::Tracks)
            return true;
        view_ = View::Tracks;
        return false;
    }

    // --- RailOwner ---------------------------------------------------------------------------------------------------
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return false;
        switch (index)
        {
        case kRailRec:
            toggleRec();
            return true;
        case kRailSource: // the screen's track's input; fixed while its take is armed, records or overdubs
            if (! sourceLocked())
            {
                const int t = track0();
                char title[32];
                std::snprintf(title, sizeof title, "TRACK %d SOURCE", t + 1);
                popups::openSourcePicker(
                    *host_, {popups::SourceUse::Sampling, liveSourceOf(settings_, t), title, [host = host_, t](int code) {
                                 if (! liveSourceLocked(*host, t))
                                     host->command({"live.source", t, code, 0});
                             }});
            }
            return true;
        case kRailUnload:
            if (canUnload() && host_->command({"live.unloadTrack", scene(), track0(), 0}))
                host_->showToast("Sample unloaded");
            return true;
        case kRailSave:
            if (canSave())
                host_->command({"live.saveTrack", scene(), track0(), 0}); // the session toasts it
            return true;
        default:
            return false;
        }
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ == nullptr)
            return;
        if (index == kRailLimiter)
            st.onColour = theme::palette(host_->state().skin).warn;
        else if (index == kRailUnload)
            st.disabled = ! canUnload();
        else if (index == kRailSave)
            st.disabled = ! canSave();
        else if (index == kRailSource)
            st.disabled = sourceLocked();
    }
    bool railDraw(int index, const RailItemSpec&, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        if (index == kRailSource)
        {
            const int code = liveSourceOf(settings_, track0());
            const popups::SourceButtonModel m {code, popups::SourceUse::Sampling, smp::sourcePresent(*host_, code),
                                               ! st.disabled, st.focused};
            popups::drawSourceButton(dl, ctx, L::railItem(kRailSource, true), m);
            return true;
        }
        if (index != kRailRec)
            return false;
        const auto ls = laneState(track0());
        smp::drawRecItem(dl, ctx, L::railItem(kRailRec, true),
                         ls == LiveState::Recording && ! stopping(track0())  ? smp::RecLed::Recording
                         : ls == LiveState::Armed || ls == LiveState::Recording ? smp::RecLed::Standby
                                                    : smp::RecLed::Off,
                         st.focused, ctx.nowMs);
        return true;
    }

    // --- StripOwner --------------------------------------------------------------------------------------------------
    const ColumnSpec* stripSpec(std::string_view key) const override { return smp::Settings::columnOf(key); }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (c.spec == nullptr || host_ == nullptr)
            return;
        if (column0 == kColLength && host_->state().shift)
        {
            c.spec = &smp::settingColumns()[kLiveStart];
            c.inactive = settings_.get(kLiveRetro) != 0;
        }
        const int k = smp::Settings::indexOf(c.spec);
        if (k < 0)
            return;
        c.value = settings_.get(k);
        auto& t = text_[static_cast<std::size_t>(column0)];
        int len = 0;
        if (k == kLiveNudge) // frames, shown in ms
        {
            const auto* h = hub();
            const double sr = h != nullptr ? h->sampleRate : 44100.0;
            len = std::snprintf(t.data(), t.size(), "%+.0f ms", static_cast<double>(c.value) / sr * 1000.0);
        }
        else
            len = c.spec->formatValue(c.value, t.data(), static_cast<int>(t.size()));
        c.valueText = {t.data(), static_cast<std::size_t>(std::max(0, len))};
        if (column0 == kColTrack)
        {
            // The track's SOURCE: SHIFT + knob 1 picks it; one the running device lacks reads "/!\".
            const int code = liveSourceOf(settings_, track0());
            std::array<char, 24> label {};
            const int n = smp::formatSource(nullptr, static_cast<float>(code), label.data(), static_cast<int>(label.size()));
            const bool present = smp::sourcePresent(*host_, code);
            const int m = std::snprintf(source_.data(), source_.size(), "%s%.*s", present ? "" : "/!\\ ",
                                        std::max(0, n), label.data());
            c.subReadout = {source_.data(), static_cast<std::size_t>(std::max(0, m))};
            c.stepped = true;
        }
        else if (column0 == kColLength && k == kLiveLength && settings_.get(kLiveRetro) == 0)
        {
            const auto start = static_cast<int>(settings_.get(kLiveStart));
            const auto label = start == 0 ? std::string_view("FOLLOW") : smp::kLiveStartLabels[start];
            const int n = std::snprintf(startText_.data(), startText_.size(), "START %.*s",
                                        static_cast<int>(label.size()), label.data());
            c.subReadout = {startText_.data(), static_cast<std::size_t>(n)};
        }
        else if (column0 == kColMonitor)
        {
            // MONITOR LEVEL (the catalogue's project.monitorVolume): SHIFT + knob 6 turns it.
            if (const auto* level = host_->values().spec(kMonitorLevel))
            {
                std::array<char, 24> value {};
                const int n = level->formatValue(host_->values().get(kMonitorLevel, 0), value.data(),
                                                 static_cast<int>(value.size()));
                const int m = std::snprintf(monitor_.data(), monitor_.size(), "LEVEL %.*s", std::max(0, n),
                                            value.data());
                c.subReadout = {monitor_.data(), static_cast<std::size_t>(std::max(0, m))};
            }
        }
    }
    long long stripSteps(int column0, const ColumnSpec&, bool) const override
    {
        const bool start = column0 == kColLength && host_ != nullptr && host_->state().shift;
        return column0 == kColTrack || start ? 0 : -1;
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        const int k = smp::Settings::indexOf(&spec);
        if (k < 0)
            return false;
        if (column0 == kColTrack)
        {
            if (host_->state().shift) // SHIFT + knob 1: the track's SOURCE (sourceLocked: fixed)
            {
                if (! sourceLocked())
                {
                    const auto& source = smp::settingColumns()[kSmpSource];
                    const int t = track0();
                    const float code = source.step(static_cast<float>(liveSourceOf(settings_, t)), detents, false);
                    host_->command({"live.source", t, static_cast<int>(std::lround(code)), 0});
                }
                return true;
            }
            select(std::clamp(track0() + detents, 0, base::kTracks - 1));
            return true;
        }
        if (column0 == kColLength && host_->state().shift)
        {
            if (settings_.get(kLiveRetro) == 0)
            {
                const auto& start = smp::settingColumns()[kLiveStart];
                settings_.set(kLiveStart, start.step(settings_.get(kLiveStart), detents, false));
            }
            return true;
        }
        if (column0 == kColMonitor && host_->state().shift) // SHIFT + knob 6: MONITOR LEVEL
        {
            if (const auto* level = host_->values().spec(kMonitorLevel))
                host_->values().set(kMonitorLevel, 0,
                                    level->clamp(level->step(host_->values().get(kMonitorLevel, 0), detents, fine)));
            return true;
        }
        settings_.set(k, spec.step(settings_.get(k), detents, fine));
        return true;
    }

    void stripTap(std::string_view key) override
    {
        if (key != kLengthKey || settings_.get(kLiveRetro) != 0)
            return;
        ListRequest list;
        list.title = "REC START";
        list.current = static_cast<int>(settings_.get(kLiveStart));
        for (int i = 0; i <= base::capture::kLiveLastStart; ++i)
            list.items.push_back({.label = smp::kLiveStartLabels[i], .value = i});
        list.onChoose = [host = host_](int, const ListItem& item) {
            smp::Settings settings(host);
            if (settings.get(kLiveRetro) == 0)
                settings.set(kLiveStart, static_cast<float>(item.value));
        };
        host_->showList(std::move(list));
    }

private:
    void select(int track) { settings_.set(kLiveTrack, static_cast<float>(track)); }
    // A pad (0-based track): see the header. The surface plays it as well (kShareTrackPads: PLAY and TRACK modes).
    void padHit(int track)
    {
        if (laneBusy(track))
        {
            host_->command({"live.disarm", scene(), track, 0});
            return;
        }
        select(track);
        if (recordable(track)) // c = 1: at once while stopped; another input pair recording: a toast
            host_->command({"live.arm", scene(), track, 1});
    }
    void toggleRec()
    {
        if (laneBusy(track0()))
            host_->command({"live.disarm", scene(), track0(), 0});
        else
            host_->command({"live.arm", scene(), track0(), 0}); // with PLAY while stopped; a refusal is a toast
    }
    bool tap(float x, float y)
    {
        if (view_ == View::Tracks)
        {
            for (int t = 0; t < base::kTracks; ++t)
                if (contains(tileRect(t), x, y))
                {
                    if (t == track0())
                        view_ = View::Wave; // the selected tile again: its waveform
                    else
                        select(t);
                    return true;
                }
            return false;
        }
        if (contains(hitArea(kPrev), x, y) || contains(hitArea(kNext), x, y))
        {
            select(std::clamp(track0() + (x < kNext.x ? -1 : 1), 0, base::kTracks - 1));
            return true;
        }
        if (contains(hitArea(kRename), x, y) && renameVisible(settings_.view(), track0()))
        {
            if (canRename(settings_.view(), track0()))
                host_->command({"live.rename", track0() + 1, 0, 0});
            return true;
        }
        for (int i = 0; i < kTools; ++i)
            if (contains(toolRect(i), x, y))
            {
                if (const auto tool = toolOf(i); ! tool.disabled) // the screen's track's take; SAVE ALL: every one
                    host_->command({tool.command, tool.command == "live.saveAll" ? 0 : track0() + 1, 0, 0});
                return true;
            }
        return false;
    }

    // --- TRACKS ------------------------------------------------------------------------------------------------------
    // The REC LENGTH a tile's bar shows in beats (0: none — under a beat, or MANUAL).
    float barBeats(int track) const
    {
        const int i = static_cast<int>(std::lround(settings_.get(kLiveLength)));
        if (i == base::capture::kLiveTrackCycle)
            if (const auto* capture = hub())
                return capture->status.lane(track).next.bars.load(std::memory_order_relaxed) *
                       4.0f;
        static constexpr float kBeats[] = {0, 0, 1, 2, 4, 8, 16, 32, 0}; // kLiveBeats under a beat, MANUAL: no bar
        return kBeats[std::clamp(i, 0, static_cast<int>(std::size(kBeats)) - 1)];
    }
    // A bar of `beats` (a tick a beat up to 4, a tick a bar above) at r, filled to `fill` (0–1) in rec.
    static void drawBar(DrawList& dl, const UiContext& ctx, RectF r, float beats, float fill, std::uint32_t ink)
    {
        if (fill > 0)
            dl.fill({r.x, r.y, r.w * std::min(1.0f, fill), r.h}, ctx.palette.rec);
        dl.stroke(r, ink, 1.5f, 0);
        const auto segments = static_cast<int>(std::lround(beats > 4 ? beats / 4 : beats));
        for (int k = 1; k < segments; ++k)
        {
            const float x = r.x + r.w * static_cast<float>(k) / static_cast<float>(segments);
            dl.fill({x - 0.75f, r.bottom() - 6, 1.5f, 6}, ink);
        }
    }
    void drawTile(DrawList& dl, const UiContext& ctx, int t) const
    {
        const auto& p = ctx.palette;
        const auto r = tileRect(t);
        const auto& s = summary(t);
        const bool selected = t == track0();
        const bool empty = recordable(t);
        const int mode = trackMode(*host_, t + 1);
        draw::controlFace(dl, p, r, p.surface2, tk::radiusS);
        // The header: the number in the pad colour, the stretch mode (another kind's type) and the playback glyph.
        const auto colour = padInk(*host_, t + 1);
        const RectF chip {r.x + 8, r.y + 8, 32, 24};
        dl.fill(chip, colour, tk::radiusXs);
        char number[12];
        std::snprintf(number, sizeof number, "%d", t + 1);
        dl.text(chip.x + chip.w / 2, CapMid {chip.y + chip.h / 2}, Align::Centre, TextStyleId::BodyStrong,
                theme::trackLabelInk(p), number);
        const float mid = chip.y + chip.h / 2;
        if (mode == 0)
        {
            const bool stretch = ! s.stretchBadge.empty() && s.stretchBadge != "OFF";
            dl.text(chip.right() + 10, CapMid {mid}, Align::Left, TextStyleId::Label, stretch ? p.text1 : p.text3,
                    s.stretchBadge.empty() ? std::string_view("OFF") : s.stretchBadge);
            TrackTile::drawPlaybackGlyph(dl, {r.right() - 48, chip.y, 36, chip.h}, colour, s.loopGlyph);
        }
        else
            dl.text(chip.right() + 10, CapMid {mid}, Align::Left, TextStyleId::Label, p.text3, s.typeBadge);
        // The body row: the take's bar, RECORDABLE / RECORDING, or the name.
        const RectF bar {r.x + 10, r.y + 42, r.w - 20, 14};
        const float textY = r.y + 50;
        const auto* hb = hub();
        const bool busy = laneBusy(t);
        const auto ls = laneState(t);
        const bool blink = std::fmod(ctx.nowMs, 1000.0) < 500.0;
        if (busy && ls == LiveState::Recording && hb != nullptr)
        {
            const auto& st = hb->status.lane(t);
            const float beats = st.liveBars.load(std::memory_order_relaxed) * 4.0f;
            // Ended by hand: it blinks, as an armed one does, until its PATTERN QUANTIZE boundary.
            const bool ending = stopping(t);
            const auto ink = ending && ! blink ? theme::withOpacity(p.rec, 0.25f) : p.rec;
            if (beats >= 1.0f)
            {
                const auto start = st.liveStart.load(std::memory_order_relaxed);
                const auto length = st.liveLength.load(std::memory_order_relaxed);
                const double done =
                    length > 0 ? static_cast<double>(hb->ring.head() - start) / static_cast<double>(length) : 0.0;
                drawBar(dl, ctx, bar, beats, static_cast<float>(std::clamp(done, 0.0, 1.0)), ink);
            }
            else
                dl.text(r.x + 12, CapMid {textY}, Align::Left, TextStyleId::Title, ink,
                        ending ? "STOPPING" : "RECORDING");
        }
        else if (empty)
        {
            const bool armed = busy && ls == LiveState::Armed;
            const auto ink =
                armed ? (blink ? p.rec : theme::withOpacity(p.rec, 0.25f)) : theme::withOpacity(p.rec, 0.6f);
            if (const float beats = barBeats(t); beats >= 1.0f)
                drawBar(dl, ctx, bar, beats, 0, ink);
            else
                dl.text(r.x + 12, CapMid {textY}, Align::Left, TextStyleId::Title, ink, "RECORDABLE");
        }
        else if (s.loading >= 0)
        {
            dl.fill({bar.x, bar.y + 5, bar.w, 4}, p.surface3, 2);
            dl.fill({bar.x, bar.y + 5, std::max(4.0f, bar.w * std::min(1.0f, s.loading)), 4}, p.accent, 2);
        }
        else
        {
            const auto ink = unsavedTake(t) ? p.rec : (s.missing || mode != 0 ? p.text3 : p.text1);
            const float y = r.y + 50 + capMidAboveCentre(TextStyleId::Title);
            if (selected || ! ctx.scrollNames)
                TrackTile::drawName(dl, ctx, r.x + 12, y, r.w - 24, TextStyleId::Title, ink, s.name);
            else
                dl.text(r.x + 12, y, Align::Left, TextStyleId::Title, ink, s.name, 0, {r.x + 12, r.right() - 12});
        }
        if (selected)
            dl.stroke(r, p.text1, 2, tk::radiusS);
        else if (empty)
            dl.stroke(r, p.rec, 2, tk::radiusS);
    }

    // --- WAVE --------------------------------------------------------------------------------------------------------
    static bool renameVisible(const SamplingView* view, int track) noexcept
    {
        return view != nullptr && (view->liveTakes & (1u << track)) != 0;
    }
    static bool canRename(const SamplingView* view, int track) noexcept
    {
        return view != nullptr && (view->renameTracks & (1u << track)) != 0;
    }
    struct Tool
    {
        std::string_view label, command;
        bool disabled = true;
    };
    Tool toolOf(int i) const
    {
        const auto* v = settings_.view();
        const int t = track0();
        const auto has = [v, t](std::uint32_t mask) { return v != nullptr && ((mask >> t) & 1u) != 0; };
        const bool overdubbing = v != nullptr && v->overdubActive && v->overdubTrack == t;
        switch (i)
        {
        case 0: return {"NORMALIZE", "live.normalize", ! has(v != nullptr ? v->normalizeTracks : 0)};
        case 1:
            return {overdubbing ? "CANCEL OVERDUB" : "OVERDUB", "live.overdub",
                    ! (overdubbing || has(v != nullptr ? v->overdubTracks : 0))};
        case 2: return {"UNDO LAYER", "live.undoLayer", ! has(v != nullptr ? v->undoLayerTracks : 0)};
        default:
            return {"SAVE ALL LIVE TAKES", "live.saveAll", v == nullptr || ! (v->liveUnsaved || v->otherLiveUnsaved)};
        }
    }
    void drawWave(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const int t = track0();
        const auto colour = padInk(*host_, t + 1);
        const RectF chip {kAreaX, L::contentTop + 4, 40, 32};
        dl.fill(chip, colour, tk::radiusXs);
        char number[12];
        std::snprintf(number, sizeof number, "%d", t + 1);
        dl.text(chip.x + chip.w / 2, CapMid {chip.y + chip.h / 2}, Align::Centre, TextStyleId::BodyStrong,
                theme::trackLabelInk(p), number);
        const auto& s = summary(t);
        const auto* v = settings_.view();
        const bool overdub = v != nullptr && v->overdubTrack == t && (v->overdubActive || v->overdubBuilding);
        const bool showRename = renameVisible(v, t);
        const float headerRight = showRename ? kRename.x : kPrev.x;
        if (overdub)
            dl.text(headerRight - 16, CapMid {chip.y + chip.h / 2}, Align::Right, TextStyleId::Caption, p.warn,
                    v->overdubBuilding ? "MIXING OVERDUB" : "OVERDUB");
        const float nameRight = headerRight - (overdub ? 152.0f : 16.0f);
        TrackTile::drawName(dl, ctx, chip.right() + 14, chip.y + chip.h / 2 + capMidAboveCentre(TextStyleId::Title),
                            nameRight - chip.right() - 14, TextStyleId::Title, unsavedTake(t) ? p.rec : p.text1,
                            s.name.empty() && recordable(t) ? std::string_view("RECORDABLE") : s.name);
        if (showRename)
            Button::draw(dl, ctx, kRename, {.label = "RENAME", .style = ButtonStyle::Primary, .disabled = ! canRename(v, t)});
        for (const auto& [r, glyph, enabled] :
             {std::tuple {kPrev, glyph::Kind::ArrowLeft, t > 0}, std::tuple {kNext, glyph::Kind::ArrowRight, t < 15}})
        {
            Button::draw(dl, ctx, r, {{}, ButtonStyle::Plain, ! enabled});
            glyph::draw(dl, glyph, r.x + r.w / 2 - 12, r.y + r.h / 2 - 12, 24, enabled ? p.text1 : p.text3);
        }
        dl.text(kPrev.right() + (kNext.x - kPrev.right()) / 2, CapMid {kPrev.y + kPrev.h / 2}, Align::Centre,
                TextStyleId::Caption, p.text2, "TRACK");
        // The sample and the region the track plays, 16 grid lines (a live take: its window, NUDGE included).
        // A stereo sample's channels apart (L over R) once the app has built them; a mono one in one lane.
        if (channelsAsked_ != t)
        {
            host_->command({"samples.channels", t + 1, 0, 0});
            channelsAsked_ = t;
        }
        WaveformModel m;
        const auto sample = sampleOf(*host_, t + 1);
        m.colour = colour;
        m.overview = sample.empty() ? nullptr : sample.overview;
        m.channels = sample.channels;
        m.frames = sample.frames;
        m.gridCount = 16;
        m.activeCursor = -1;
        if (! sample.empty()) // PLAYBACK's reading of START, LOOP START and LENGTH
        {
            const auto frames = [&](std::string_view key, float fallback) {
                return std::clamp<std::int64_t>(static_cast<std::int64_t>(trackParam(*host_, key, t + 1, fallback)),
                                                0, sample.frames);
            };
            m.start = frames("playback.start", 0);
            m.end = std::clamp<std::int64_t>(
                m.start + static_cast<std::int64_t>(
                              trackParam(*host_, "playback.length", t + 1, static_cast<float>(sample.frames))),
                m.start, sample.frames);
            if (m.end <= m.start)
                m.end = sample.frames;
            m.loopStart = std::min(std::max(m.start, frames("playback.loopStart", 0)),
                                   std::max<std::int64_t>(m.start, m.end - 1));
            m.loop = trackFlag(*host_, "playback.loop", t + 1);
            m.reverse = trackFlag(*host_, "playback.reverse", t + 1);
        }
        WaveformEditor::drawEditor(dl, ctx, kWave, m);
        if (sample.empty())
            dl.text(kWave.x + kWave.w / 2, CapMid {kWave.y + kWave.h / 2}, Align::Centre, TextStyleId::Label, p.text3,
                    trackMode(*host_, t + 1) == 0 ? "NO SAMPLE" : "NOT A SAMPLE TRACK");
        for (int i = 0; i < kTools; ++i)
        {
            const auto tool = toolOf(i);
            Button::draw(dl, ctx, toolRect(i), {tool.label, ButtonStyle::Plain, tool.disabled});
        }
    }

    ScreenHost* host_;
    smp::Settings settings_;
    View view_ = View::Tracks;
    mutable RingView ring_;
    mutable smp::InputLevel input_ {};
    mutable std::array<std::array<char, 24>, 6> text_ {}; // lint-ok: one per strip column
    mutable std::array<char, 32> source_ {}, monitor_ {}, startText_ {};
    mutable int channelsAsked_ = -1; // the track whose channels the waveform view asked for (samples.channels)
};

std::unique_ptr<Widget> makeLiveSampling(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<LiveSampling>(a);
}

constexpr RailItemSpec kRail[] = {{RailItemSpec::Kind::Toggle, "REC"},
                                  {RailItemSpec::Kind::Button, "SOURCE"},
                                  {RailItemSpec::Kind::Toggle, "SOFT LIMITER", {}, "project.softLimiter"},
                                  {RailItemSpec::Kind::Button, "UNLOAD"},
                                  {RailItemSpec::Kind::Button, "SAVE"}};
} // namespace

void registerLiveSampling(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("RingView", &makeLiveSampling);
    screens.add(ScreenSpec {.id = "sampling.live",
                            .title = "LIVE SAMPLING",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailMeterContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kRail,
                            .bodyComponent = "RingView",
                            .strip = {"LIVE SAMPLING",
                                      {"live.track", "live.length", "live.loopAfterRec", "live.nudge", "live.retro",
                                       "live.monitor"}}});
}
} // namespace gui::screens
