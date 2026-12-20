// PLAYBACK (07-ui-design/screens/playback.md; UI-235…239, UI-344, UID-700…714; v1 ui/screens/playback). Template
// rail+content, context bar trackContext (BACK + track box). WaveformEditor + WaveNav (overview, zoom, UNDO) of the
// selected track's sample; rail CHOP · SET SCALE · REVERSE · GRID SNAP · ZERO SNAP; strip PITCH, START, LOOP START, LENGTH,
// LOOP, TRIGGER MODE (the voice parameters).
//   - TIME STRETCH GRAIN: SHIFT shows the GRAIN page (JITTER, SPEED, SIZE, DENSITY, SPRAY, SPREAD; lockable while a
//     step is held, like the other columns), and the waveform shows the sounding note's grains (amber, by their
//     window) and the cloud's position.
//   - TIME STRETCH WAVE: SHIFT shows the WAVE page (POSITION, SCAN, FRAME SIZE, MORPH, DETUNE, TONE; all but FRAME SIZE
//     lockable while a step is held), and the waveform shades the frame the sounding note plays nearest its position.
//   - START / LOOP START / LENGTH are always stored in sample frames (the engine's unit); END = START + LENGTH.
//     GRID SNAP snaps START / LOOP START / END to the drawn slice grid (the equal grid of N = gridCount, or the
//     moved / added points, SLC-011), PLY-004: a dragged flag to the nearest grid point, a turn of its knob (any
//     speed, coarse or SHIFT fine) to the next grid point that way; END may reach the sample end.
//   - The rotary and the − / + keys zoom in time about the chosen flag (filled), which is the one tapped, turned or
//     dragged last; a tap on it lets go, and the zoom then keeps the middle of the screen, as on the stock unit. SHIFT +
//     rotary zooms vertically (UI-237).
//   - Touch (gui/widgets/WaveTouch.h): S / L / E are held by their flag or anywhere along their line and follow the
//     finger with snapping (UI-209), SHIFT = an eighth of its speed; a sideways drag pans the zoomed waveform, a tap
//     plays START … END, a double tap shows it or everything. The row below is WaveNav's: overview, − / +, UNDO.
//   - ZERO SNAP ("wave.zeroSnap", one switch for every wave screen): a marker lands on a zero crossing, a knob turn on
//     the next one that way; SHIFT places it freely, one frame a detent. GRID SNAP, when on, decides instead.
//   - While a step is held, locked S / L / E positions show as mod ghost flags (UID-707).
// v2: the sample comes from the "samples" view, the slice grid from "slices" (gui/screens/setslice/SliceView.h).
// GRID SNAP ("playback.gridSnap") is a per scene × track session value of the app's track area
// (app/views/track/TrackMisc.cpp), OFF at start and not saved, as in v1.
#include "gui/screens/ampenvelope/Mode2000View.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/WaveNav.h"
#include "gui/widgets/WaveTouch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr std::string_view kCursorIds[] = {"playback.start", "playback.loopStart", "playback.length"};
constexpr int kMaxSlices = base::kSlices; // SET SLICE: up to 64 slices (SLC-001)
constexpr float kV1FrameSpan = 16777215.0f;         // 2^24 − 1
constexpr RectF kPlot {232, 152, 1024, 360};
constexpr float kStretchGrain = 3.0f;                // playback.stretch: GRAIN
constexpr float kStretchWave = 4.0f;                 // playback.stretch: WAVE
// The strip of a GRAIN track: the screen's columns, and the GRAIN page under SHIFT.
constexpr std::array<std::string_view, base::kKnobs> kPlaybackColumns {
    "playback.pitch", "playback.start", "playback.loopStart", "playback.length", "playback.loop", "track.triggerMode"};
constexpr StripSpec kGrainStrip {"PLAYBACK",
                                 kPlaybackColumns,
                                 0,
                                 {"playback.grain.jitter", "playback.grain.speed", "playback.grain.size",
                                  "playback.grain.density", "playback.grain.spray", "playback.grain.spread"},
                                 "GRAIN"};
constexpr StripSpec kWaveStrip {"PLAYBACK",
                                kPlaybackColumns,
                                0,
                                {"playback.wave.position", "playback.wave.scan", "playback.wave.frameSize",
                                 "playback.wave.morph", "playback.wave.detune", "playback.wave.tone"},
                                "WAVE"};

class PlaybackBody final : public Widget, public RailOwner, public StripOwner
{
public:
    // START / LOOP START / LENGTH step 441 frames a detent: the panel encoder's acceleration is capped by the selected
    // track's sample instead.
    long long stripSteps(int column0, const ColumnSpec& spec, bool fine) const override
    {
        if (column0 < 1 || column0 > 3 || host_ == nullptr || grainPage())
            return -1;
        if (fine || ! (spec.coarseStep > 0))
            return 0;
        const auto frames = sampleOf(*host_, host_->state().selectedTrack).frames;
        return std::llround(static_cast<double>(frames) / static_cast<double>(spec.coarseStep));
    }

    // START / LOOP START / LENGTH draw their value track over v1's frame span (2^24 − 1 frames, v1's ParamSpec
    // range) while v2 stores up to 2·10^9 frames: a display-only copy of the column's spec, turns keep the catalogue's.
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (column0 < 1 || column0 > 3 || c.spec == nullptr || grainPage())
            return;
        auto& shown = shownSpecs_[static_cast<std::size_t>(column0 - 1)];
        shown = *c.spec;
        shown.maxValue = std::min(shown.maxValue, kV1FrameSpan);
        c.spec = &shown;
    }

    // A GRAIN (WAVE) track's strip has the GRAIN (WAVE) page under SHIFT.
    const StripSpec* contextualStrip() const override
    {
        const float s = stretch();
        return s == kStretchGrain ? &kGrainStrip : (s == kStretchWave ? &kWaveStrip : nullptr);
    }

    // GRID SNAP on: a turn of START / LOOP START / LENGTH moves its flag (START, LOOP START, END = START + LENGTH)
    // from grid point to grid point, like a drag (PLY-004). The turn's usual step (coarse, SHIFT fine, any speed)
    // gives the target, and the flag lands on the first grid point at or past it in the turn's direction, always
    // beyond the point it left, so a small or fine turn still moves one point. A held step keeps the locks' own turn.
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (column0 < 1 || column0 > 3 || host_ == nullptr || grainPage() || detents == 0 ||
            host_->state().stepHeld > 0)
            return false;
        const auto m = model();
        if (m.frames <= 0 || (! m.gridSnap && (fine || ! zeroSnap())))
            return false;
        const int k = column0 - 1; // 0 START, 1 LOOP START, 2 END
        const std::int64_t from = k == 0 ? m.start : k == 1 ? m.loopStart : m.end;
        const float value = k == 2 ? static_cast<float>(m.end - m.start) : static_cast<float>(from);
        const std::int64_t target =
            (k == 2 ? m.start : 0) + static_cast<std::int64_t>(spec.step(value, detents, fine));
        if (! m.gridSnap) // ZERO SNAP: the first crossing at or past the turn's step
        {
            const auto to = zeroNext(m.overview, view_.sampleRate, std::min(target, m.frames), detents > 0);
            if (k != 2 && to >= m.frames)
                return true; // nothing left to play from: the flag stays
            active_ = k;
            setCursor(k, k == 2 ? std::max(to, m.start + 1) : to, m);
            return true;
        }
        // END stays after START: a turn down past it stops on the first grid point after START.
        const std::int64_t to = gridStep(from, target, detents > 0, m, k == 2, k == 2 ? m.start : -1);
        if (to < 0)
            return true; // no grid point that way: the flag stays
        active_ = k;
        moveCursor(k, to, m);
        return true;
    }

    // Turning past GRID SNAP gives the rotary back to waveform zoom only when there is a sample.
    bool railFocusEnter(int) override
    {
        return host_ != nullptr && ! sampleOf(*host_, host_->state().selectedTrack).empty();
    }

    explicit PlaybackBody(const BodyArgs& a) noexcept : host_(a.host) {}
    ~PlaybackBody() override
    {
        if (host_ != nullptr && heard_)
            host_->command({"wave.stop"});
    }
    RectF bounds() const noexcept override { return {224, L::contentTop, 1040, L::contentH}; }

    // The editor model of the selected track now (also used by the tests).
    WaveformModel model() const
    {
        WaveformModel m;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        view_ = sampleOf(h, t);
        if (std::exchange(shownFrames_, view_.frames) != view_.frames) // a zoom made for another length
            zoom_ = {1, zoom_.zoomY, 0.5};
        m.colour = padInk(h, t);
        m.overview = view_.empty() ? nullptr : view_.overview;
        m.frames = view_.frames;
        m.gridSnap = trackFlag(h, "playback.gridSnap", t);
        m.gridCount = SliceView {}.gridCount;
        if (const auto* sl = h.viewAs<SliceView>("slices")) // the track's slice grid and its points (SLC-011)
        {
            m.gridCount = sl->gridCount;
            const auto n = std::min<std::size_t>(sl->starts.size(), kMaxSlices);
            if (n > 0 && sl->customPoints)
            {
                std::copy_n(sl->starts.begin(), n, points_.begin());
                points_[n] = view_.frames;
                m.slicePoints = {points_.data(), n + 1};
            }
        }
        m.loop = trackFlag(h, "playback.loop", t);
        m.reverse = trackFlag(h, "playback.reverse", t);
        const float vs = trackParam(h, "playback.start", t), vl = trackParam(h, "playback.loopStart", t),
                    vn = trackParam(h, "playback.length", t, static_cast<float>(m.frames));
        m.start = toFrames(vs, m);
        m.loopStart = std::max(m.start, toFrames(vl, m));
        m.end = std::clamp<std::int64_t>(m.start + static_cast<std::int64_t>(vn), m.start, m.frames);
        if (m.end <= m.start)
            m.end = m.frames;
        m.loopStart = std::min(m.loopStart, std::max<std::int64_t>(m.start, m.end - 1));
        if (amp2000::on(h, t)) // 2000 MODE: a region too short to sound (the 30 ms rule, at the track's PITCH)
        {
            const auto get = [&](std::string_view id, float fallback) { return trackParam(h, id, t, fallback); };
            m.regionSilent = amp2000::m2k::tooShort(amp2000::noteOf(get, view_));
            m.silentText = amp2000::kTooShort;
        }
        const float pos = h.feeds().position(t);
        m.play = pos >= 0 && m.frames > 0 ? static_cast<std::int64_t>(pos * static_cast<float>(m.frames)) : auditionFrame(h, t);
        if (const auto& g = h.feeds().grains(t); g.head >= 0 && m.frames > 0) // the GRAIN note's cloud
        {
            const auto frames = static_cast<double>(m.frames);
            const int n = std::clamp(g.count, 0, GrainMarks::kGrains);
            for (int i = 0; i < n; ++i)
            {
                grainFrames_[static_cast<std::size_t>(i)] =
                    static_cast<std::int64_t>(static_cast<double>(g.pos[static_cast<std::size_t>(i)]) * frames);
                grainLevels_[static_cast<std::size_t>(i)] = g.level[static_cast<std::size_t>(i)];
            }
            m.grainFrames = {grainFrames_.data(), static_cast<std::size_t>(n)};
            m.grainLevels = {grainLevels_.data(), static_cast<std::size_t>(n)};
            m.cloudHead = static_cast<std::int64_t>(static_cast<double>(g.head) * frames);
            if (g.band0 >= 0 && g.band1 > g.band0) // the WAVE note's frame
            {
                m.waveFrom = static_cast<std::int64_t>(static_cast<double>(g.band0) * frames);
                m.waveTo = static_cast<std::int64_t>(static_cast<double>(g.band1) * frames);
            }
        }
        // The chosen flag: the one whose value changed last (UID-704), on the track shown.
        const float now[3] = {vs, vl, vn};
        seen_ = seen_ && seenTrack_ == t;
        seenTrack_ = t;
        for (int k = 0; k < 3; ++k)
        {
            if (now[k] != last_[k] && seen_)
                active_ = k;
            last_[k] = now[k];
        }
        seen_ = true;
        m.activeCursor = active_;
        // Step hold: the locked positions as ghosts.
        if (st.stepHeld > 0)
            for (int k = 0; k < 3; ++k)
            {
                float v = 0;
                if (h.values().lockOf(kCursorIds[k], st.trackScope(), st.heldPatternStep(), v))
                {
                    m.ghostMask |= static_cast<std::uint8_t>(1u << k);
                    m.lockGhosts[static_cast<std::size_t>(k)] =
                        k == 2 ? std::min(m.frames, m.start + static_cast<std::int64_t>(v)) : toFrames(v, m);
                }
            }
        zoom_.apply(m);
        return m;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_->popupOpen()) // the lift goes to the popup
        {
            touch_.cancel();
            overview_.up();
            nav_.up();
        }
        touch_.tick(ctx.nowMs);
        if (const auto key = nav_.tick(ctx.nowMs); key != WaveNav::Key::None)
            zoomKey(key);
        const auto m = model();
        WaveformEditor::drawEditor(dl, ctx, WaveformEditor::kEditor, m);
        nav_.draw(dl, ctx, m, kPlot.w, host_->state().shift);
        if (const int k = touch_.held(); k >= 0)
        {
            const auto f = cursorOf(m, k);
            drawLoupe(dl, ctx, WaveformEditor::kEditor, m, f, WaveformEditor::xOf(m, kPlot, f));
        }
    }

    bool dirty(double) const override
    {
        return host_ != nullptr &&
               (host_->feeds().position(host_->state().selectedTrack) >= 0 || touch_.waiting() || nav_.held() ||
                host_->feeds().auditionFrame() >= 0);
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
            return zoom(e.value, host_->state().shift);
        if (touch::isTouch(e))
            return touchAt(e, ctx.nowMs);
        return false;
    }

private:
    bool zeroSnap() const { return trackFlag(*host_, "wave.zeroSnap", host_->state().selectedTrack); }
    static std::int64_t cursorOf(const WaveformModel& m, int k) noexcept
    {
        return k == 0 ? m.start : k == 1 ? m.loopStart : m.end;
    }

    float stretch() const noexcept
    {
        return host_ != nullptr ? trackParam(*host_, "playback.stretch", host_->state().selectedTrack) : 0.0f;
    }
    // SHIFT on a GRAIN or WAVE track: the strip shows that mode's page.
    bool grainPage() const noexcept
    {
        return host_ != nullptr && host_->state().shift && (stretch() == kStretchGrain || stretch() == kStretchWave);
    }

    static std::int64_t toFrames(float v, const WaveformModel& m) noexcept
    {
        return std::clamp<std::int64_t>(static_cast<std::int64_t>(v), 0, m.frames);
    }
    // The grid frame nearest to f while GRID SNAP is on (the grid drawn behind the waveform); END may reach the end.
    static std::int64_t snapFrame(std::int64_t f, const WaveformModel& m, bool end) noexcept
    {
        if (! m.gridSnap || m.frames <= 0)
            return f;
        if (m.slicePoints.size() >= 2) // the moved / added points; the last entry is the sample end
        {
            const std::size_t last = m.slicePoints.size() - (end ? 1 : 2);
            std::int64_t best = m.slicePoints[end ? 1 : 0];
            for (std::size_t k = end ? 1 : 0; k <= last; ++k)
                if (std::llabs(m.slicePoints[k] - f) < std::llabs(best - f))
                    best = m.slicePoints[k];
            return best;
        }
        const int n = std::max(1, m.gridCount);
        const auto g = std::clamp<std::int64_t>(std::llround(static_cast<double>(f) * n / static_cast<double>(m.frames)),
                                                end ? 1 : 0, end ? n : n - 1);
        return g * m.frames / n;
    }
    // The grid points a flag may sit on (the ones snapFrame picks from): START / LOOP START from the first point up to
    // the last before the sample end, END from the second point up to the sample end.
    template <typename Fn> static void forGrid(const WaveformModel& m, bool end, Fn&& fn)
    {
        if (m.slicePoints.size() >= 2)
        {
            for (std::size_t k = end ? 1 : 0, last = m.slicePoints.size() - (end ? 1 : 2); k <= last; ++k)
                fn(m.slicePoints[k]);
            return;
        }
        const int n = std::max(1, m.gridCount);
        for (int g = end ? 1 : 0; g <= (end ? n : n - 1); ++g)
            fn(static_cast<std::int64_t>(g) * m.frames / n);
    }
    // The grid point a turn lands on: the first at or past `target` in the turn's direction and strictly beyond
    // `from` and above `floor` (the last one that way when `target` is past it), −1 when there is none that way.
    static std::int64_t gridStep(std::int64_t from, std::int64_t target, bool up, const WaveformModel& m, bool end,
                                 std::int64_t floor) noexcept
    {
        std::int64_t reach = -1, beyond = -1; // the point nearest to target past it; the farthest point beyond from
        forGrid(m, end, [&](std::int64_t g) {
            if ((up ? g <= from : g >= from) || g <= floor)
                return;
            if (up ? g >= target : g <= target)
            {
                if (reach < 0 || (up ? g < reach : g > reach))
                    reach = g;
            }
            else if (beyond < 0 || (up ? g > beyond : g < beyond))
                beyond = g;
        });
        return reach >= 0 ? reach : beyond;
    }
    bool zoom(int detents, bool vertical)
    {
        const auto m = model();
        if (m.overview == nullptr)
            return false; // Let the shell move focus onto the rail on an empty pad.
        if (vertical)
            zoom_.zoomY = std::clamp(zoom_.zoomY * std::pow(2.0, detents / 4.0), 1.0, 8.0);
        else
            zoom_.zoomOn(std::pow(2.0, detents / 2.0), active_ >= 0 ? cursorOf(m, active_) : -1, m.frames, kPlot.w); // UI-237
        return true;
    }
    void zoomKey(WaveNav::Key key) const
    {
        const auto m = model();
        zoom_.zoomOn(key == WaveNav::Key::ZoomIn ? 2.0 : 0.5, active_ >= 0 ? cursorOf(m, active_) : -1, m.frames, kPlot.w);
    }
    void press(WaveNav::Key key)
    {
        if (key == WaveNav::Key::Undo)
            host_->command({host_->state().shift ? "wave.redo" : "wave.undo"});
        else
            zoomKey(key);
    }
    bool touchAt(const hal::ControlEvent& e, double nowMs)
    {
        const float x = touch::x(e), y = touch::y(e);
        const auto m = model();
        if (e.value == touch::kDown)
        {
            overview_.up();
            touch_.cancel();
            if (const auto key = nav_.down(x, y, nowMs); key != WaveNav::Key::None)
            {
                press(key);
                return true;
            }
            if (m.frames <= 0)
                return contains(WaveformEditor::kEditor, x, y);
            if (overview_.down(nav_.overview(), x, y, zoom_))
                return true;
            if (! contains(WaveformEditor::kEditor, x, y))
                return false;
            // The flags first: START's stand at the top, LOOP START's and END's at the bottom, so markers on one
            // frame are told apart by the half the finger is in.
            const bool top = y < kPlot.y + kPlot.h / 2;
            std::array<WaveTouch::Line, 3> lines;
            std::size_t n = 0;
            for (const bool flags : {true, false})
            {
                if (n > 0)
                    break;
                for (int k = 0; k < 3; ++k)
                    if ((k != 1 || m.loop) && ((k == 0) == top) == flags)
                    {
                        const float at = WaveformEditor::xOf(m, kPlot, cursorOf(m, k));
                        const bool overFlag = flags && (k == 2 ? x <= at : x >= at);
                        if (const WaveTouch::Line line {k, at, overFlag ? WaveTouch::kFlag : WaveTouch::kReach}; line.takes(x))
                            lines[n++] = line;
                    }
            }
            if (n > 0 && host_->midiMap && host_->midiMap->active())
            {
                const auto nearest = std::min_element(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(n),
                    [x](const auto& a, const auto& b) { return std::abs(x - a.x) < std::abs(x - b.x); });
                return host_->mapParameter(kCursorIds[nearest->id], host_->state().trackScope());
            }
            touchTrack_ = host_->state().selectedTrack;
            touch_.down(x, y, nowMs, std::span(lines).first(n), zoom_.zoomed(), false);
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
                overview_.drag(x, zoom_, m.frames, kPlot.w);
            else
                overview_.up();
            return true;
        }
        if (touch_.idle())
            return e.value == touch::kUp;
        if (touchTrack_ != host_->state().selectedTrack) // another track came under the finger
        {
            touch_.cancel();
            return true;
        }
        const auto out = e.value == touch::kDrag ? touch_.drag(x, y, nowMs, host_->state().shift) : touch_.up(nowMs);
        switch (out.act)
        {
        case WaveTouch::Act::Move:
            active_ = out.line;
            if (host_->state().shift) // SHIFT: an eighth of the finger's travel, free of the snaps
                setCursor(out.line, WaveformEditor::frameAt(m, kPlot, out.x), m);
            else
                moveCursor(out.line, WaveformEditor::frameAt(m, kPlot, out.x), m);
            break;
        case WaveTouch::Act::Pan: zoom_.pan(out.dx, kPlot.w); break;
        case WaveTouch::Act::DoubleTap:
            if (zoom_.zoomed())
                zoom_ = {1, zoom_.zoomY, 0.5};
            else
                zoom_.show(static_cast<double>(m.start), static_cast<double>(m.end), m.frames, kPlot.w);
            break;
        case WaveTouch::Act::Tap:
            if (out.line >= 0 && WaveformEditor::onFlagRow(WaveformEditor::kEditor, out.line, out.y))
                active_ = active_ == out.line ? -1 : out.line;
            else
            {
                heard_ = true;
                host_->command({"wave.audition", host_->state().selectedTrack - 1, static_cast<int>(m.start),
                                static_cast<int>(m.end)});
            }
            break;
        default: break;
        }
        return true;
    }
    void moveCursor(int k, std::int64_t frame, const WaveformModel& m)
    {
        if (m.gridSnap)
            frame = snapFrame(frame, m, k == 2);
        else if (zeroSnap())
            frame = zeroNear(m.overview, view_.sampleRate, frame);
        setCursor(k, frame, m);
    }
    void setCursor(int k, std::int64_t frame, const WaveformModel& m)
    {
        const int t = host_->state().selectedTrack;
        frame = std::clamp<std::int64_t>(frame, 0, m.frames);
        if (k == 2)
            setTrackParam(*host_, "playback.length", t, static_cast<float>(std::max<std::int64_t>(1, frame - m.start)));
        else
            setTrackParam(*host_, kCursorIds[k], t, static_cast<float>(frame));
    }

    ScreenHost* host_;
    mutable WaveView zoom_;
    mutable WaveTouch touch_;
    mutable OverviewTouch overview_;
    mutable WaveNav nav_ {WaveformEditor::kOverview};
    mutable std::int64_t shownFrames_ = 0;
    bool heard_ = false;
    int touchTrack_ = 0;
    mutable SampleView view_ {};
    mutable std::array<std::int64_t, kMaxSlices + 1> points_ {};
    mutable std::array<ColumnSpec, 3> shownSpecs_ {};
    mutable std::array<std::int64_t, GrainMarks::kGrains> grainFrames_ {};
    mutable std::array<float, GrainMarks::kGrains> grainLevels_ {};
    mutable float last_[3] = {0, 0, 0};
    mutable bool seen_ = false;
    mutable int seenTrack_ = 0, active_ = -1; // the chosen flag, −1 none
};

std::unique_ptr<Widget> makeWaveformEditor(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<PlaybackBody>(a);
}
constexpr RailItemSpec kPlaybackRail[] = {{RailItemSpec::Kind::Button, "CHOP", "track.playback.setSlice"},
                                          {RailItemSpec::Kind::Button, "SET SCALE", "track.playback.setScale"},
                                          {RailItemSpec::Kind::Toggle, "REVERSE", {}, "playback.reverse"},
                                          {RailItemSpec::Kind::Toggle, "GRID SNAP", {}, "playback.gridSnap"},
                                          {RailItemSpec::Kind::Toggle, "ZERO SNAP", {}, "wave.zeroSnap"}};
} // namespace

void registerPlayback(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("WaveformEditor", &makeWaveformEditor);
    screens.add(ScreenSpec {.id = "track.playback",
                            .title = "PLAYBACK",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kPlaybackRail,
                            .bodyComponent = "WaveformEditor",
                            .strip = {"PLAYBACK", kPlaybackColumns}});
}
} // namespace gui::screens
