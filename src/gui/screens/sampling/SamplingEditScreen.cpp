// SAMPLING/EDIT (07-ui-design/screens/sampling.md, UID-775…784; 03-ui/screens.md UI-320…324; SMP-001…010; v1
// ui/screens/sampling/SamplingScreen.cpp). Screen id `sampling.edit`, parent TRACK MENU, template rail + meter +
// content (the INPUT meter at x 224 between the rail and the editor), context bar trackContext with SCENE | PATTERN
// greyed (switching is blocked while the screen is open, SMP-008).
//   - Rail: REC (Rec Toggle: off / standby blinking / recording; the status-row REC mirrors it), SOFT LIMITER
//     (project.softLimiter, LED warn), EDIT (popup `sampling.editList`), SAVE CHANGES (popup `sampling.saveSelection`)
//     — EDIT and SAVE CHANGES are disabled with no sample and while recording (UID-782). The REC key does what the
//     REC item does while the screen is open.
//   - Header: the SELECTION chip (its length, BAR and BPM; a tap opens EDIT) and the SOURCE chip (the side, INT / USB, the
//     device and the channel; a tap opens SAMPLING SOURCE, not while recording), off the waveform.
//   - Editor: recording — the take grows left to right in the track colour (only the ring frames written since the
//     last frame are folded into the column buckets), a 2 lpx `rec` write head, the elapsed chip; standby — the
//     chip WAITING FOR THRESHOLD / WAITING FOR PLAY / STARTS IN n BEATS; afterwards the track's take with the S / E
//     flags (SELECTION START / END); empty — `Press REC to record` (UID-783). Under it WaveNav's row: overview, − / +, UNDO.
//     The overview follows the growing take and its write head while recording.
//   - The selection is the stretch the edits act on. It is the screen's own, as on the stock unit: the whole sample when
//     the screen opens, and no pad plays it until PAD PLAYS SELECTION, TRIM or SAVE & REPLACE makes it so.
//   - Actions under the overview: PLAY (STOP) · LOOP · CHOP · TO PAD · TRIM · PAD PLAYS SELECTION; while a take runs
//     STOP AND KEEP · DROP THE TAKE. With LOOP lit PLAY repeats the selection, and its ends can be moved while it sounds.
//   - Knobs, as on the stock unit: SOURCE (its device under the value) · REC THRESHOLD (a warn line on the INPUT meter;
//     inactive while REC QUANTIZE is on) · REC LENGTH (SHIFT: REC QUANTIZE) · SELECTION START · SELECTION END · MONITOR
//     LEVEL. Every column but MONITOR LEVEL is disabled while recording (UI-320).
//   - Pads: as on the stock unit the screen leaves them to the pad mode. PLAY plays the pad's own track, MUTE mutes,
//     SLICE and SCALE play this track; none records or selects. TRACK mode ends when the screen opens and the TRACK key
//     does nothing here (surface::kNoTrackMode).
//   - A take waits and records on when the screen is left or another track is selected: the status row's chip leads back
//     to it. Until it ends no other take starts and the recording settings stay as they are, on every track.
//   - Leaving or selecting another track with an unsaved take asks `Discard the recording?` (UID-784).
//     CHOP can still open on that take, and its BACK returns here.
//   - Rotary, as on the stock unit: zooms about the chosen flag (a tap on S or E chooses it, filled; another lets go), with
//     none about the middle of the screen; SHIFT + rotary zooms the height. Its push plays and stops the selection;
//     SHIFT + push gives it to the rail.
//   - Touch (gui/widgets/WaveTouch.h): S / E are held by their flag or along their line, a drag across the waveform
//     marks a new selection, a tap plays the selection, a double tap shows the selection or everything. ZERO SNAP
//     ("wave.zeroSnap", shared by every wave screen) puts each end on a zero crossing; with SHIFT a knob moves one frame
//     a detent and a drag an eighth of the finger's travel, both free of it.
// v1 drove the sampler itself (m5::SamplingHost); here the app's sampling session publishes the capture hub and the
// take's document side in the "sampling" view (SamplingView.h) and takes UiCommands (sampling/Commands.md).
#include "gui/screens/sampling/SamplingParts.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/popups/PadPicker.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/WaveNav.h"
#include "gui/widgets/WaveTouch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <utility>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace smp = sampling;
using Kind = hal::ControlEvent::Kind;
using smp::RecState;

constexpr RectF kHeader {328, 152, 936, 36}, kEditor {328, 196, 936, 276};
constexpr RectF kNavRow {328, 480, 936, 60}, kActions {328, 548, 936, 84};
constexpr int kRailRec = 0, kRailEdit = 2, kRailSave = 3;
constexpr int kStartCursor = 0, kEndCursor = 2; // SELECTION START's and END's flags (WaveformModel::activeCursor)
constexpr int kColSelStart = 3, kColSelEnd = 4, kColMonitor = 5; // the strip
constexpr int kColumns = 306; // 918 lpx at a 3 lpx pitch
constexpr float kPlotX = 336, kPlotW = 920;
constexpr RectF kPlot {kPlotX, kEditor.y, kPlotW, kEditor.h};
constexpr std::int64_t kFoldFrames = 1 << 16; // of a growing take, folded in one screen frame at most (1.5 s)
enum Action : int { Play, Loop, Chop, ToPad, Trim, PadPlays, kActionCount };
constexpr std::uint32_t kActionGroups = 1u << Chop | 1u << Trim;

int asInt(float v) noexcept
{
    return static_cast<int>(std::lround(v));
}

class SamplingEdit final : public Widget, public RailOwner, public StripOwner, public LeaveGuard, public SelectionKeeper
{
public:
    explicit SamplingEdit(const BodyArgs& a) : host_(a.host), settings_(a.host)
    {
        if (host_ != nullptr) // SMP-008 / SCN-051 scene switching blocked, the input monitor on (MIX-050)
            host_->command({"sampling.screen", 1, 0, 0});
    }
    ~SamplingEdit() override
    {
        if (host_ == nullptr)
            return;
        host_->command({"wave.stop"});
        host_->command({"sampling.screen", 0, host_->current().id == "track.playback.setSlice" ? 1 : 0, 0}); // 1: back soon
    }
    RectF bounds() const noexcept override { return {224, L::contentTop, 1040, L::contentH}; }

    // --- state ---------------------------------------------------------------------------------------------------------
    int scene() const noexcept { return (host_->state().scene - 1) & (base::kTracks - 1); }
    int track() const noexcept { return (host_->state().selectedTrack - 1) & (base::kTracks - 1); }
    const base::capture::CaptureHub* hub() const noexcept
    {
        const auto* v = settings_.view();
        return v != nullptr ? v->hub : nullptr;
    }
    TakeInFlight take() const noexcept { return takeInFlight(hub()); }
    // This track's take, in any scene: the scene may have changed since REC, and the take can still be stopped here.
    RecState recState() const noexcept
    {
        const auto t = take();
        return t.track != track() + 1 ? RecState::Idle : t.recording ? RecState::Recording : RecState::Standby;
    }
    bool recording() const noexcept { return recState() != RecState::Idle; }
    SampleView sample() const { return sampleOf(*host_, track() + 1); }
    bool hasSample() const { return ! sample().empty(); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        auto& st = host_->state();
        st.sceneLocked = true; // UID-776
        const auto rs = recState();
        st.samplerRec = rs == RecState::Recording || (rs == RecState::Standby && std::fmod(ctx.nowMs, 1000.0) < 500.0);
        input_.update(hub(), ctx.nowMs);
        smp::drawInputMeter(dl, ctx, input_, quantized() ? -120.0f : smp::thresholdDb(settings_.get(kSmpThreshold)));
        if (rs == RecState::Standby || rs == RecState::Recording)
        {
            grow(rs);
            drawRecording(dl, ctx, rs);
            nav_.draw(dl, ctx, WaveformModel {}, kPlotW, st.shift, false);
            if (rs == RecState::Recording)
                drawTakeOverview(dl, ctx);
            sourceChip(dl, ctx);
            if (rs == RecState::Recording)
            {
                drawWaveKey(dl, ctx, waveKeyCell(kActions, 0, 2, 0), {.label = "STOP AND KEEP", .primary = true});
                drawWaveKey(dl, ctx, waveKeyCell(kActions, 1, 2, 0), {.label = "DROP THE TAKE", .destructive = true});
            }
            else
                drawWaveKey(dl, ctx, kActions, {.label = "CANCEL"});
            return;
        }
        if (host_->popupOpen()) // the lift goes to the popup: the selection stays as it was
        {
            touch_.cancel();
            overview_.up();
            nav_.up();
        }
        touch_.tick(ctx.nowMs);
        if (const auto key = nav_.tick(ctx.nowMs); key != WaveNav::Key::None)
            zoomKey(key);
        followSample();
        const auto m = editorModel();
        if (std::exchange(moved_, false) && auditioning()) // the edges follow while it sounds, once a frame
            host_->command({"wave.region", track(), static_cast<int>(m.start), static_cast<int>(m.end)});
        WaveformEditor::drawEditor(dl, ctx, kEditor, m);
        nav_.draw(dl, ctx, m, kPlotW, st.shift);
        if (m.overview == nullptr)
            dl.text(kEditor.x + kEditor.w / 2, kEditor.y + kEditor.h / 2, Align::Centre, TextStyleId::Body,
                    ctx.palette.text2, "Press REC to record, or load a sample in BROWSE");
        else
            selectionChip(dl, ctx);
        sourceChip(dl, ctx);
        for (int i = 0; i < kActionCount; ++i)
            drawWaveKey(dl, ctx, actionRect(i), action(i, m));
        if (const int k = touch_.held(); k >= 0)
        {
            const auto f = k == kEndCursor ? m.end : m.start;
            drawLoupe(dl, ctx, kEditor, m, f, WaveformEditor::xOf(m, kPlot, f));
        }
    }
    static constexpr RectF actionRect(int i) noexcept { return waveKeyCell(kActions, i, kActionCount, kActionGroups); }
    WaveKey action(int i, const WaveformModel& m) const
    {
        const bool empty = m.overview == nullptr;
        switch (i)
        {
        case Play: return {.label = auditioning() ? "STOP" : "PLAY", .disabled = empty, .primary = auditioning()};
        case Loop: return {.label = "LOOP", .toggle = true, .on = loop_, .disabled = empty};
        case Chop: return {.label = "CHOP", .disabled = empty};
        case ToPad: return {.label = "TO PAD", .disabled = empty};
        case Trim: return {.label = "TRIM", .disabled = empty || (m.start == 0 && m.end == m.frames)};
        default: return {.label = "PAD PLAYS", .line2 = "SELECTION", .disabled = empty || padPlays(m)};
        }
    }
    // PLAYBACK already says what the selection says.
    bool padPlays(const WaveformModel& m) const
    {
        const float length = param("playback.length"); // the values are floats: compared as such, long samples round
        return param("playback.start") == static_cast<float>(m.start) &&
               (param("playback.loop") == 0.0f || param("playback.loopStart") == static_cast<float>(m.start)) &&
               (length > 0 ? std::min(length, static_cast<float>(m.frames - m.start)) : static_cast<float>(m.frames - m.start)) ==
                   static_cast<float>(m.end - m.start);
    }
    // How long the selection is, in time, BAR and BPM: what EDIT opens on.
    void selectionChip(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto sel = chosen();
        const auto rate = std::max(1.0, sample().sampleRate);
        char text[96];
        std::snprintf(text, sizeof text, "%.3f s  \xC2\xB7  %.2f BAR%s  \xC2\xB7  %.1f BPM",
                      static_cast<double>(sel.end - sel.start) / rate, sel.bars, sel.bars > 0.995 && sel.bars < 1.005 ? "" : "S",
                      sel.bpm);
        const auto measure = [&](TextStyleId st, std::string_view t) {
            return ctx.measure ? ctx.measure(st, t) : 8.0f * static_cast<float>(t.size());
        };
        const auto* view = settings_.view();
        const bool temporary = view != nullptr && (view->unsaved & (1u << track())) != 0;
        const auto caption = temporary ? "RECORDED TEMP." : "SELECTION";
        const float captionW = measure(TextStyleId::Caption, caption), textW = measure(TextStyleId::BodyStrong, text);
        selRect_ = {kHeader.x, kHeader.y + 2, 12 + captionW + 10 + textW + 34, 32};
        const float cy = selRect_.y + 16;
        dl.fill(selRect_, p.surface2, tk::radiusS);
        dl.stroke(selRect_, p.borderStrong, 1, tk::radiusS);
        dl.text(selRect_.x + 12, CapMid {cy}, Align::Left, TextStyleId::Caption,
                temporary ? p.warn : p.text3, caption);
        dl.text(selRect_.x + 22 + captionW, CapMid {cy}, Align::Left, TextStyleId::BodyStrong, p.text1, text);
        glyph::draw(dl, glyph::Kind::ChevronDown, selRect_.right() - 26, cy - 8, tk::sizeIconS, p.text2);
    }
    void sourceChip(DrawList& dl, const UiContext& ctx) const
    {
        chipRect_ = smp::drawSourceChip(dl, ctx, *host_, kHeader.right(), kHeader.y + 2, asInt(settings_.get(kSmpSource)),
                                        take().track == 0);
    }
    bool dirty(double) const override
    {
        return hub() != nullptr || host_->feeds().auditionFrame() >= 0 || touch_.waiting() || nav_.held();
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
            return ! recording() && zoom(e.value, host_->state().shift); // with no sample the rail takes the rotary
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (! recording() && hasSample())
                use(Play);
            return true;
        }
        if (e.control == hal::Control::Rec && e.kind == Kind::Press)
        {
            toggleRec();
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e, ctx.nowMs);
        return false;
    }

    // --- RailOwner ---------------------------------------------------------------------------------------------------
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return true;
        switch (index)
        {
        case kRailRec:
            toggleRec();
            return true;
        case kRailEdit: // the EDIT panel: BAR, BPM and the edits (UID-781)
            if (! recording() && hasSample())
                host_->open("sampling.editList");
            return true;
        case kRailSave: // SAVE RECORDING for a temporary take, SAVE SELECTION for a saved sample (UID-780)
            if (! recording() && hasSample())
            {
                const auto* view = settings_.view();
                const bool temporary = view != nullptr && (view->unsaved & (1u << track())) != 0;
                host_->open(temporary ? "sampling.saveRecording" : "sampling.saveSelection");
            }
            return true;
        default:
            return false; // SOFT LIMITER: the shell's toggle of project.softLimiter
        }
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ == nullptr)
            return;
        if (index == 1)
            st.onColour = theme::palette(host_->state().skin).warn;
        else if (index == kRailEdit || index == kRailSave)
            st.disabled = recording() || ! hasSample();
    }
    bool railFocusEnter(int) override { return hasSample(); } // past the last item the rotary zooms again
    bool railDraw(int index, const RailItemSpec&, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        if (index != kRailRec)
            return false;
        const auto rs = recState();
        smp::drawRecItem(dl, ctx, L::railItem(0, true),
                         rs == RecState::Recording ? smp::RecLed::Recording
                         : rs == RecState::Standby ? smp::RecLed::Standby
                                                   : smp::RecLed::Off,
                         st.focused, ctx.nowMs);
        return true;
    }

    // --- StripOwner --------------------------------------------------------------------------------------------------
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        if (key == "sampling.selStart" || key == "sampling.selEnd")
            return &smp::selectionColumn(key == "sampling.selStart");
        return smp::Settings::columnOf(key);
    }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (c.spec == nullptr || host_ == nullptr)
            return;
        const bool rec = recording();
        const int k = smp::Settings::indexOf(c.spec);
        if (k >= 0)
        {
            c.value = settings_.get(k);
            auto& t = text_[static_cast<std::size_t>(column0)];
            const int len = c.spec->formatValue(c.value, t.data(), static_cast<int>(t.size()));
            c.valueText = {t.data(), static_cast<std::size_t>(std::max(0, len))};
        }
        // UI-320. The recording settings are those of the take, whichever track it is on.
        if (column0 != kColMonitor && (k >= 0 ? take().track != 0 : rec))
            c.disabled = true;
        static constexpr std::string_view kQuantize[] = {"AT ONCE", "", "", "= 1 BAR", "= 2 BARS", "= 4 BARS"};
        switch (k)
        {
        case kSmpThreshold:
            if (quantized())
            {
                c.inactive = true; // REC QUANTIZE starts the take, not the level
                c.subReadout = "QUANTIZE ON";
            }
            break;
        case kSmpSource: // the device; an input the running devices lack records silence
        {
            const auto device = smp::sourceDeviceName(*host_, asInt(c.value)); // copied: the view refills
            const int n = smp::sourcePresent(*host_, asInt(c.value))
                              ? std::snprintf(device_.data(), device_.size(), "%.*s", static_cast<int>(device.size()),
                                              device.data())
                              : std::snprintf(device_.data(), device_.size(), "/!\\ NOT CONNECTED");
            c.subReadout = {device_.data(), static_cast<std::size_t>(std::clamp(n, 0, static_cast<int>(device_.size()) - 1))};
            break;
        }
        case kSmpLength: c.subReadout = quantized() ? "QUANTIZE ON" : "SHIFT: QUANTIZE"; break;
        case kSmpQuantize: c.subReadout = kQuantize[std::clamp(asInt(c.value), 0, 5)]; break;
        default: break;
        }
        if (column0 == kColMonitor && popups::sourceInternal(asInt(settings_.get(kSmpSource))))
        {
            c.inactive = true; // no input is heard: it would be in RESAMPLE's take
            c.subReadout = "INPUT NOT HEARD";
        }
        if (column0 == kColSelStart || column0 == kColSelEnd)
        {
            const bool first = column0 == kColSelStart;
            const auto s = sample();
            std::int64_t start = 0, end = 0;
            selection(start, end);
            auto& t = text_[static_cast<std::size_t>(column0)];
            int len = 0;
            if (s.empty() || (rec && ! first))
                len = std::snprintf(t.data(), t.size(), "%s", first ? "0" : "\xE2\x80\x94"); // —
            else
                len = std::snprintf(t.data(), t.size(), "%lld", static_cast<long long>(first ? start : end));
            c.valueText = {t.data(), static_cast<std::size_t>(std::max(0, len))};
            c.value = s.empty() ? 0.0f
                                : static_cast<float>(static_cast<double>(first ? start : end) /
                                                     static_cast<double>(s.frames) * static_cast<double>(c.spec->maxValue));
        }
    }
    long long stripSteps(int column0, const ColumnSpec&, bool fine) const override
    {
        if (column0 != kColSelStart && column0 != kColSelEnd)
            return -1;
        if (fine)
            return 0;
        return static_cast<long long>(zoom_.zoomX * kColumns); // one editor column per detent across the whole sample
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (const int k = smp::Settings::indexOf(&spec); k >= 0)
        {
            if (take().track == 0) // fixed while a take records (UI-320)
                settings_.set(k, spec.step(settings_.get(k), detents, fine));
            return true;
        }
        if (column0 != kColSelStart && column0 != kColSelEnd)
            return false;
        if (recording())
            return true;
        const auto s = sample();
        if (s.empty())
            return true;
        std::int64_t start = 0, end = 0;
        selection(start, end);
        // One editor column per detent (zoom-aware), one frame with SHIFT.
        const auto step = fine ? std::int64_t {1}
                               : std::max<std::int64_t>(1, static_cast<std::int64_t>(
                                                               static_cast<double>(s.frames) / zoom_.zoomX / kColumns));
        // The end's new place between lo and hi: on ZERO SNAP's next crossing that way, or on the last one before the
        // limit; where it is when there is none.
        const auto moved = [&](std::int64_t from, std::int64_t lo, std::int64_t hi) {
            const auto to = std::clamp<std::int64_t>(from + detents * step, lo, hi);
            if (fine || ! zeroSnap())
                return to;
            auto zero = zeroNext(s.overview, s.sampleRate, to, detents > 0);
            if (zero < lo || zero > hi)
                zero = zeroNext(s.overview, s.sampleRate, to, detents < 0);
            return zero < lo || zero > hi || (detents > 0 ? zero < from : zero > from) ? from : zero;
        };
        if (column0 == kColSelStart)
            start = moved(start, 0, end - 1);
        else
            end = moved(end, start + 1, s.frames);
        active_ = column0 == kColSelStart ? kStartCursor : kEndCursor;
        setSelection(start, end);
        return true;
    }

    // --- LeaveGuard (UID-784) ----------------------------------------------------------------------------------------
    bool mayLeave(std::string_view target) override
    {
        // CHOP works on the take where it is, and BACK comes back here.
        return target == "track.playback.setSlice" || mayLeaveTake();
    }

    bool keepsSelection(int track1) const override
    {
        return host_ != nullptr && track1 != track() + 1 && ! mayLeaveTake();
    }

private:
    bool mayLeaveTake() const
    {
        const auto* v = settings_.view();
        if (host_ != nullptr && v != nullptr && v->finishingTrack == track())
            return false; // the audio thread finished, but the take is not available to save or discard yet
        if (host_ == nullptr || v == nullptr || recording() || ((v->unsaved >> track()) & 1U) == 0)
            return true;
        // Keep the take selected for CANCEL, DISCARD or SAVE. The next attempt can leave once it is resolved.
        if (! host_->popupOpen())
            host_->open("sampling.discard");
        return false;
    }

    float param(std::string_view key) const
    {
        auto& values = host_->values();
        return values.spec(key) != nullptr ? values.get(key, host_->state().trackScope()) : 0.0f;
    }
    // The session's selection of this track; without a session (a host with no sampler) all of the sample.
    SamplingSelection chosen() const
    {
        const auto s = sample();
        if (const auto* v = settings_.view(); v != nullptr && v->selection.track == track() && v->selection.end <= s.frames &&
                                              v->selection.end > v->selection.start)
            return v->selection;
        return {track(), 0, s.frames, 0, 0, false};
    }
    void selection(std::int64_t& start, std::int64_t& end) const
    {
        const auto s = chosen();
        start = s.start;
        end = s.end;
    }
    void setSelection(std::int64_t start, std::int64_t end)
    {
        if (host_->command({"sampling.select", track(), static_cast<int>(start), static_cast<int>(end)}))
            moved_ = true;
    }
    bool auditioning() const { return auditionFrame(*host_, track() + 1) >= 0; }
    // The track's sound changed (an edit, UNDO, another track): a loop that plays goes on with the new one, anything else
    // falls silent, and a zoom made for another length is dropped.
    void followSample() const
    {
        const auto s = sample();
        const void* const* audio = s.overview != nullptr ? s.overview->data : nullptr;
        const void* const first = audio != nullptr ? audio[0] : nullptr;
        if (s.frames != shownFrames_)
            zoom_ = {1, zoom_.zoomY, 0.5};
        if (first != shownAudio_ && host_->feeds().auditionFrame() >= 0)
        {
            if (loop_ && first != nullptr && track() == shownTrack_)
                hear();
            else
                host_->command({"wave.stop"});
        }
        shownFrames_ = s.frames;
        shownAudio_ = first;
        shownTrack_ = track();
    }
    void hear() const
    {
        const auto s = chosen();
        host_->command({loop_ ? "wave.loop" : "wave.audition", track(), static_cast<int>(s.start), static_cast<int>(s.end)});
    }
    void use(int i)
    {
        const auto m = editorModel();
        if (action(i, m).disabled)
            return;
        switch (i)
        {
        case Play:
            if (auditioning())
                host_->command({"wave.stop"});
            else
                hear();
            break;
        case Loop:
            loop_ = ! loop_;
            if (auditioning())
                hear();
            break;
        case Chop: host_->open("track.playback.setSlice"); break;
        case ToPad:
        {
            popups::PadPickRequest pick;
            pick.title = "SELECTION TO PAD";
            pick.source = track() + 1;
            pick.onPick = [h = host_, t = track(), sc = scene()](int pad) { h->command({"sampling.toPad", t, sc, pad}); };
            host_->showPopup(popups::padPicker(std::move(pick)));
            break;
        }
        case Trim: host_->command({"sampling.trim", track(), scene()}); break;
        case PadPlays: host_->command({"sampling.usePlayback", track(), scene()}); break;
        default: break;
        }
    }
    WaveformModel editorModel() const
    {
        WaveformModel m;
        const auto s = sample();
        m.colour = padInk(*host_, track() + 1);
        m.overview = s.empty() ? nullptr : s.overview;
        m.frames = s.frames;
        m.gridCount = 0;
        std::int64_t start = 0, end = 0;
        if (! s.empty())
            selection(start, end);
        m.start = m.loopStart = start;
        m.end = end;
        m.activeCursor = active_;
        m.play = auditionFrame(*host_, track() + 1);
        zoom_.apply(m);
        return m;
    }
    std::int64_t anchor(const WaveformModel& m) const noexcept
    {
        return active_ == kStartCursor ? m.start : active_ == kEndCursor ? m.end : -1;
    }
    bool zoom(int detents, bool vertical)
    {
        const auto m = editorModel();
        if (m.frames <= 0)
            return false;
        if (vertical)
            zoom_.zoomY = std::clamp(zoom_.zoomY * std::pow(2.0, detents / 4.0), 1.0, 8.0);
        else
            zoom_.zoomOn(std::pow(2.0, detents / 2.0), anchor(m), m.frames, kPlotW);
        return true;
    }
    void zoomKey(WaveNav::Key key) const
    {
        const auto m = editorModel();
        zoom_.zoomOn(key == WaveNav::Key::ZoomIn ? 2.0 : 0.5, anchor(m), m.frames, kPlotW);
    }
    bool zeroSnap() const { return trackFlag(*host_, "wave.zeroSnap", track() + 1); }
    bool quantized() const { return asInt(settings_.get(kSmpQuantize)) > 0; }

    void toggleRec()
    {
        if (recording())
            host_->command({"sampling.stop", track(), scene(), 0});
        else
            host_->command({"sampling.record", track(), scene(), 0});
    }

    // The editor span of a take: REC LENGTH bars at the take's tempo, else 4 s doubling as the take grows.
    static double spanFrames(const base::capture::CaptureHub& hb, std::int64_t elapsed) noexcept
    {
        const auto& s = hb.status;
        const int bars = s.takeBars.load(std::memory_order_relaxed);
        const double bpm = static_cast<double>(std::max(20.0f, s.takeBpm.load(std::memory_order_relaxed)));
        if (bars > 0)
            return bars * 4.0 * 60.0 / bpm * hb.sampleRate;
        double span = 4.0 * hb.sampleRate;
        while (static_cast<double>(elapsed) > span)
            span *= 2;
        return span;
    }
    // The growing take (incremental): the ring frames written since the last frame are folded into the buckets. Back on
    // the screen in the middle of a take, what it missed is folded over the next frames.
    void grow(RecState rs) const
    {
        const auto* hb = hub();
        if (hb == nullptr)
            return;
        const auto& s = hb->status;
        const auto seq = s.takeSeq.load(std::memory_order_relaxed);
        const auto start = s.takeStart.load(std::memory_order_acquire);
        if (seq != seq_ || rs == RecState::Standby || start < 0)
        {
            seq_ = seq;
            filled_ = 0;
            folded_ = -1;
            lo_.fill(0);
            hi_.fill(0);
            span_ = 0;
            if (rs == RecState::Standby || start < 0)
                return;
        }
        const auto head = hb->ring.head();
        const auto endFrame = s.takeEnd.load(std::memory_order_relaxed);
        auto to = endFrame >= 0 ? std::min(head, endFrame) : head;
        const double span = spanFrames(*hb, to - start);
        // The editor doubled (more than once if another track was shown meanwhile): merge the buckets pairwise.
        for (; span_ > 0 && span > span_; span_ *= 2)
            for (int i = 0; i < kColumns; ++i)
            {
                const int a = 2 * i, b = 2 * i + 1;
                const auto ia = static_cast<std::size_t>(a), ib = static_cast<std::size_t>(b);
                lo_[static_cast<std::size_t>(i)] = a < kColumns ? std::min(lo_[ia], b < kColumns ? lo_[ib] : 0.0f) : 0.0f;
                hi_[static_cast<std::size_t>(i)] = a < kColumns ? std::max(hi_[ia], b < kColumns ? hi_[ib] : 0.0f) : 0.0f;
            }
        span_ = span;
        const double fpc = span / kColumns;
        std::int64_t from = std::max<std::int64_t>({folded_ < 0 ? start : folded_, hb->ring.oldest(), start});
        to = std::min(to, from + kFoldFrames);
        while (from < to)
        {
            const int n = static_cast<int>(std::min<std::int64_t>(static_cast<std::int64_t>(l_.size()), to - from));
            if (! hb->ring.read(from, n, l_.data(), r_.data()))
                break;
            for (int k = 0; k < n; ++k)
            {
                const int col = static_cast<int>(static_cast<double>(from + k - start) / fpc);
                if (col < 0 || col >= kColumns)
                    continue;
                auto& lo = lo_[static_cast<std::size_t>(col)];
                auto& hi = hi_[static_cast<std::size_t>(col)];
                lo = std::min({lo, l_[static_cast<std::size_t>(k)], r_[static_cast<std::size_t>(k)]});
                hi = std::max({hi, l_[static_cast<std::size_t>(k)], r_[static_cast<std::size_t>(k)]});
            }
            from += n;
        }
        folded_ = from;
        filled_ = std::clamp(static_cast<int>(static_cast<double>(from - start) / fpc), 0, kColumns);
    }
    // The overview while a take records: the take so far over the editor's span (REC LENGTH, else the span that
    // doubles as the take grows), the recorded part tinted and the write head — how far the recording time has run.
    void drawTakeOverview(DrawList& dl, const UiContext& ctx) const
    {
        const auto* hb = hub();
        if (hb == nullptr || span_ <= 0)
            return;
        const auto& p = ctx.palette;
        const RectF r = nav_.overview();
        const float ix = r.x + 24, iw = r.w - 48, cy = r.y + r.h / 2, half = (r.h - 12) / 2 * 0.85f;
        const auto start = hb->status.takeStart.load(std::memory_order_relaxed);
        const auto end = hb->status.takeEnd.load(std::memory_order_relaxed);
        auto head = hb->ring.head();
        if (end >= 0)
            head = std::min(head, end);
        const double done = std::clamp(static_cast<double>(head - start) / span_, 0.0, 1.0);
        const float hx = ix + iw * static_cast<float>(done);
        const auto colour = padInk(*host_, track() + 1);
        if (hx > ix)
            dl.fill({ix, r.y + 4, hx - ix, r.h - 8}, theme::withOpacity(colour, 0.12f));
        const float pitch = iw / static_cast<float>(kColumns);
        const auto ink = p.classic ? p.accent : colour;
        for (int i = 0; i < filled_; ++i)
        {
            const auto k = static_cast<std::size_t>(i);
            const float top = cy - std::min(1.0f, hi_[k]) * half;
            const float bottom = cy - std::max(-1.0f, lo_[k]) * half;
            const float x = ix + pitch * static_cast<float>(i);
            dl.fill({x, top, std::max(1.0f, pitch - 1), std::max(1.0f, bottom - top)}, ink);
        }
        draw::hline(dl, ix, ix + iw, cy, p.border);
        dl.fill({hx - 1, r.y + 4, 2, r.h - 8}, p.rec); // the write head
    }
    void drawRecording(DrawList& dl, const UiContext& ctx, RecState rs) const
    {
        const auto& p = ctx.palette;
        const auto x = kEditor.x, y = kEditor.y, w = kEditor.w, h = kEditor.h;
        draw::plotPanel(dl, p, kEditor, tk::radiusM);
        constexpr int kBarLines = 8;
        for (int b = 1; b < kBarLines; ++b)
        {
            const float bx = kPlotX + kPlotW * static_cast<float>(b) / kBarLines;
            dl.fill({bx - 0.5f, y + 8, 1, h - 16}, b == kBarLines / 2 ? p.borderStrong : p.border);
        }
        const auto* hb = hub();
        const auto colour = padInk(*host_, track() + 1);
        const int bars = hb != nullptr ? hb->status.takeBars.load(std::memory_order_relaxed) : 0;
        if (rs == RecState::Recording && hb != nullptr && span_ > 0)
        {
            const float cy = y + 32 + (h - 64) / 2, half = (h - 64) / 2 * 0.92f;
            const float columnWidth = p.driftos ? 3.0f : 1.8f;
            for (int i = 0; i < filled_; ++i)
            {
                const float xx = kPlotX + 3.0f * static_cast<float>(i) + 1.5f;
                const float top = cy - std::min(1.0f, hi_[static_cast<std::size_t>(i)]) * half;
                const float bottom = cy - std::max(-1.0f, lo_[static_cast<std::size_t>(i)]) * half;
                dl.fill({xx - columnWidth / 2, top, columnWidth, std::max(1.0f, bottom - top)}, colour);
            }
            draw::hline(dl, kPlotX, kPlotX + 3.0f * static_cast<float>(filled_), cy, p.border);
            const auto start = hb->status.takeStart.load(std::memory_order_relaxed);
            const auto elapsed = std::max<std::int64_t>(0, hb->ring.head() - start);
            const float hx = kPlotX + kPlotW * static_cast<float>(std::min(1.0, static_cast<double>(elapsed) / span_));
            dl.fill({hx - 1, y + 8, 2, h - 16}, p.rec); // the write head
            const double sec = static_cast<double>(elapsed) / hb->sampleRate;
            const int minutes = static_cast<int>(sec / 60);
            if (bars > 0)
                std::snprintf(chip_.data(), chip_.size(), "\xE2\x97\x8F REC  %d:%06.3f / %d BAR%s", minutes,
                              sec - minutes * 60, bars, bars == 1 ? "" : "S");
            else
                std::snprintf(chip_.data(), chip_.size(), "\xE2\x97\x8F REC  %d:%06.3f", minutes, sec - minutes * 60);
        }
        else if (hb != nullptr && hb->status.takeQuantize.load(std::memory_order_relaxed) > 0)
        {
            // REC QUANTIZE: the engine's countdown to the boundary, in whole beats (stopped: the take starts at PLAY).
            const float left = hb->status.startInBeats.load(std::memory_order_relaxed);
            const int n = std::max(1, static_cast<int>(std::ceil(left - 1e-3f)));
            if (left < 0.0f)
                std::snprintf(chip_.data(), chip_.size(), "WAITING FOR PLAY");
            else
                std::snprintf(chip_.data(), chip_.size(), "STARTS IN %d BEAT%s", n, n == 1 ? "" : "S");
        }
        else
            std::snprintf(chip_.data(), chip_.size(), "%s",
                          asInt(settings_.get(kSmpThreshold)) >= 42 ? "WAITING FOR PLAY" : "WAITING FOR THRESHOLD");
        dl.text(x + 16, y + h - 20, Align::Left, TextStyleId::Caption, p.text2, "REC STOPS THE TAKE AND KEEPS IT");
        if (bars > 0)
        {
            dl.fill({x + w - 12, y + 8, 4, h - 16}, theme::withOpacity(p.rec, 0.6f));
            std::snprintf(end_.data(), end_.size(), "END \xC2\xB7 REC LENGTH %d BAR%s", bars, bars == 1 ? "" : "S");
            dl.text(x + w - 16, y + h - 20, Align::Right, TextStyleId::Caption, p.text2, end_.data());
        }
        dl.fill({x + 16, y + 16, 248, 32}, p.surface3, tk::radiusS);
        dl.text(x + 32, y + 32, Align::Left, TextStyleId::Label, p.rec, chip_.data());
    }

    bool touchAt(const hal::ControlEvent& e, double nowMs)
    {
        const float x = touch::x(e), y = touch::y(e);
        const auto m = editorModel();
        if (e.value == touch::kDown)
        {
            overview_.up();
            touch_.cancel();
            if (recording())
            {
                takeKeys(x, y);
                return true;
            }
            if (const auto key = nav_.down(x, y, nowMs); key != WaveNav::Key::None)
            {
                if (key == WaveNav::Key::Undo)
                    host_->command({host_->state().shift ? "wave.redo" : "wave.undo"});
                else
                    zoomKey(key);
                return true;
            }
            for (int i = 0; i < kActionCount; ++i)
                if (contains(actionRect(i), x, y))
                {
                    use(i);
                    return true;
                }
            if (contains(hitArea(chipRect_), x, y)) // SOURCE: fixed while a take records (SMP-001)
            {
                if (const auto t = take(); t.track != 0)
                    host_->showToast(takeBusyText(t, scene() + 1).view());
                else
                    host_->open(popups::kSamplingSourcePopup);
                return true;
            }
            if (m.frames <= 0)
                return contains(kEditor, x, y);
            if (contains(hitArea(selRect_), x, y))
            {
                host_->open("sampling.editList");
                return true;
            }
            if (overview_.down(nav_.overview(), x, y, zoom_))
                return true;
            if (! contains(kEditor, x, y))
                return false;
            const float xs = WaveformEditor::xOf(m, kPlot, m.start), xe = WaveformEditor::xOf(m, kPlot, m.end);
            const bool top = y < kEditor.y + kEditor.h / 2; // START's flag stands at the top, END's at the bottom
            const WaveTouch::Line s {kStartCursor, xs, top && x >= xs ? WaveTouch::kFlag : WaveTouch::kReach};
            const WaveTouch::Line en {kEndCursor, xe, ! top && x <= xe ? WaveTouch::kFlag : WaveTouch::kReach};
            const WaveTouch::Line lines[] = {(top ? s.takes(x) : ! en.takes(x)) ? s : en};
            touchTrack_ = track();
            touchAudio_ = m.overview != nullptr ? m.overview->data : nullptr;
            touch_.down(x, y, nowMs, lines, true, false);
            return true;
        }
        if (nav_.held())
        {
            if (e.value == touch::kUp)
                nav_.up();
            return true;
        }
        if (overview_.held())
        {
            if (e.value == touch::kDrag)
                overview_.drag(x, zoom_, m.frames, kPlotW);
            else
                overview_.up();
            return true;
        }
        if (touch_.idle())
            return e.value == touch::kUp;
        if (recording() || m.frames <= 0 || ! ownDrag()) // a take started, or another sample came under the finger
        {
            touch_.cancel();
            return true;
        }
        const auto out = e.value == touch::kDrag ? touch_.drag(x, y, nowMs, host_->state().shift) : touch_.up(nowMs);
        const auto at = [&](float px) {
            const auto f = WaveformEditor::frameAt(m, kPlot, px);
            return zeroSnap() && ! host_->state().shift ? zeroNear(m.overview, sample().sampleRate, f) : f;
        };
        switch (out.act)
        {
        case WaveTouch::Act::Move:
            active_ = out.line;
            if (out.line == kEndCursor)
                setSelection(m.start, std::clamp<std::int64_t>(at(out.x), m.start + 1, m.frames));
            else
                setSelection(std::clamp<std::int64_t>(at(out.x), 0, m.end - 1), m.end);
            break;
        case WaveTouch::Act::Pan: // across the waveform: a new selection from the touch point to the finger
        {
            const auto a = at(touch_.downX()), b = at(out.x);
            if (a != b)
                setSelection(std::min(a, b), std::max(a, b));
            active_ = b > a ? kEndCursor : 0;
            break;
        }
        case WaveTouch::Act::DoubleTap:
            if (zoom_.zoomed())
                zoom_ = {};
            else
                zoom_.show(static_cast<double>(m.start), static_cast<double>(m.end), m.frames, kPlotW);
            break;
        case WaveTouch::Act::Tap:
            if (out.line >= 0 && WaveformEditor::onFlagRow(kEditor, out.line, out.y))
                active_ = active_ == out.line ? -1 : out.line;
            else
                hear();
            break;
        default: break;
        }
        return true;
    }
    void takeKeys(float x, float y)
    {
        if (! contains(kActions, x, y))
            return;
        const bool keep = recState() == RecState::Standby || contains(waveKeyCell(kActions, 0, 2, 0), x, y);
        if (keep)
            host_->command({"sampling.stop", track(), scene(), 0});
        else if (contains(waveKeyCell(kActions, 1, 2, 0), x, y))
        {
            host_->command({"sampling.drop", track(), take().scene - 1, 0});
            host_->showToast("Take dropped");
        }
    }
    bool ownDrag() const
    {
        const auto s = sample();
        return touchTrack_ == track() && s.overview != nullptr && s.overview->data == touchAudio_;
    }
    ScreenHost* host_;
    smp::Settings settings_;
    mutable WaveView zoom_;
    mutable WaveTouch touch_;
    mutable OverviewTouch overview_;
    mutable WaveNav nav_ {kNavRow};
    bool loop_ = false;
    mutable bool moved_ = false; // the selection changed since the last frame
    mutable std::int64_t shownFrames_ = 0;
    mutable const void* shownAudio_ = nullptr; // the samples shown last (compared, never read)
    mutable int shownTrack_ = -1;
    int touchTrack_ = -1;
    const void* const* touchAudio_ = nullptr; // the samples the touch began on (compared, never read)
    mutable int active_ = -1; // the chosen flag: kStartCursor, kEndCursor, −1 none
    mutable smp::InputLevel input_ {};
    mutable RectF chipRect_ {}, selRect_ {};
    mutable std::array<char, 48> device_ {};
    mutable std::array<std::array<char, 32>, 6> text_ {}; // lint-ok: one per strip column
    mutable std::array<char, 48> chip_ {}, end_ {};
    // the growing take
    mutable std::array<float, kColumns> lo_ {}, hi_ {};
    mutable std::array<float, 1024> l_ {}, r_ {};
    mutable std::uint32_t seq_ = 0;
    mutable std::int64_t folded_ = -1;
    mutable double span_ = 0;
    mutable int filled_ = 0;
};

std::unique_ptr<Widget> makeSamplingEdit(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SamplingEdit>(a);
}

constexpr RailItemSpec kRail[] = {{RailItemSpec::Kind::Toggle, "REC"},
                                  {RailItemSpec::Kind::Toggle, "SOFT LIMITER", {}, "project.softLimiter"},
                                  {RailItemSpec::Kind::Button, "EDIT"},
                                  {RailItemSpec::Kind::Button, "SAVE CHANGES"},
                                  {RailItemSpec::Kind::Toggle, "ZERO SNAP", {}, "wave.zeroSnap"}};
} // namespace

void registerSamplingEdit(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SamplingEditor", &makeSamplingEdit);
    screens.add(ScreenSpec {.id = "sampling.edit",
                            .title = "SAMPLING/EDIT",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailMeterContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kRail,
                            .bodyComponent = "SamplingEditor",
                            .strip = {"SAMPLING/EDIT",
                                      {"sampling.source", "sampling.threshold", "sampling.length", "sampling.selStart",
                                       "sampling.selEnd", "project.monitorVolume"},
                                      0,
                                      {"sampling.source", "sampling.threshold", "sampling.quantize", "sampling.selStart",
                                       "sampling.selEnd", "project.monitorVolume"},
                                      "SAMPLING/EDIT",
                                      1u << kColSelStart | 1u << kColSelEnd | 1u << kColMonitor}});
}
} // namespace gui::screens
