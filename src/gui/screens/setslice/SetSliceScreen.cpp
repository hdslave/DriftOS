// CHOP on a track (07-ui-design/screens/playback.md "SET SLICE"; UI-298, UI-344, UI-403; UID-708…710; spec
// 02-features/slicing.md SLC-001…006; v1 ui/screens/setslice): the selected track's sample cut in place — no export,
// no copy, the pads' SLICE mode and the pattern's slice steps play the cuts as they are made. Template full, context bar
// trackContext, breadcrumb HOME › TRACK MENU › PLAYBACK › CHOP. SHIFT + SLICE opens it.
//   waveform  a line per slice start, numbered boxes for the AREA's 16 slices, the current slice in accent, the POSITION
//             bar in green. Touch (gui/widgets/WaveTouch.h): tap a slice to select it, hear it and leave the bar where
//             the finger was; hold or drag a line to move that cut, with a loupe of the frames under the finger (SHIFT:
//             an eighth of the speed, free of ZERO SNAP); with TAP CUTS lit, a tap cuts there; drag a slice down onto a
//             pad below to put it on that track; drag sideways to pan a zoomed view; double-tap a slice to fill the
//             screen with it, again for the whole sample.
//   row below  WaveNav: the overview (drag the window, drag its ends to zoom), − / +, UNDO
//   tools     TAP CUTS · ADD SLICE (at the POSITION bar; with the bar on the slice's start at the playhead, else in
//             half) · DELETE SLICE (into the slice before) | GRID SLICE (the popup `slice.grid`) · AUTO SLICE
//             (transients) | ZERO SNAP (wave.zeroSnap) · LISTEN (a tap plays the slice) | TO PAD (the pad picker) ·
//             MORE (every cut to zero, slices across the pads, process and export)
//   pads      the sixteen tracks: where a dragged slice is dropped.
//   rotary    zoom about the current slice (SHIFT: vertical), push: hear it; SHIFT + push gives the rotary to the tools.
//   strip     as on the stock unit: SLICE No. (1–N) · POSITION (moves the bar; the slice under it becomes the current
//             one) · START and END (move the current slice's start and end; coarse = 1/128 of the view, on ZERO SNAP's
//             next crossing; SHIFT = 1 frame; slice 1's start too: the frames before it are in no slice) · AREA (which 16
//             slices the pads play) · PAD COLOR (AUTO or a palette override per slice)
// A line in hand is moved here and committed when it is let go: one undo step a gesture, one slice table for the engine.
// The slices come from the "slices" view, the edits are UiCommands (setslice/Commands.md).
#include "gui/screens/ampenvelope/Mode2000View.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"

#include "gui/core/Columns.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/popups/PadPicker.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/WaveNav.h"
#include "gui/widgets/WaveTouch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <utility>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

namespace tk = ::gui::tokens;
// The whole body: waveform, overview, tools, pads.
constexpr RectF kEditor {16, 152, 1248, 256}, kPlot {24, 152, 1232, 256}, kNavRow {16, 416, 1248, 52};
constexpr RectF kTools {16, 476, 1248, 72}, kPadRow {16, 556, 1248, 76};
constexpr float kEdgePan = 10; // a line carried to the plot's end pans the view by this much a frame
enum Tool : int { TapCuts, Add, Delete, Grid, Auto, ZeroSnap, Listen, ToPad, More, kToolCount };
constexpr std::uint32_t kToolGroups = 1u << Grid | 1u << ZeroSnap | 1u << ToPad;
constexpr std::array<WaveKey, kToolCount> kToolKeys {{{.label = "TAP CUTS", .toggle = true},
                                                      {.label = "ADD", .line2 = "SLICE"},
                                                      {.label = "DELETE", .line2 = "SLICE"},
                                                      {.label = "GRID", .line2 = "SLICE"},
                                                      {.label = "AUTO", .line2 = "SLICE"},
                                                      {.label = "ZERO SNAP", .toggle = true},
                                                      {.label = "LISTEN", .toggle = true},
                                                      {.label = "TO PAD"},
                                                      {.label = "MORE"}}};
constexpr RectF cellOf(RectF row, int i, int n, float gap) noexcept
{
    const float w = (row.w - gap * static_cast<float>(n - 1)) / static_cast<float>(n);
    return {row.x + (w + gap) * static_cast<float>(i), row.y, w, row.h};
}
constexpr RectF toolRect(int i) noexcept { return waveKeyCell(kTools, i, kToolCount, kToolGroups); }
constexpr RectF padRect(int track0) noexcept { return cellOf(kPadRow, track0, base::kTracks, 4); }
constexpr int kMaxSlices = base::kSlices; // up to 64 slices (SLC-001)
constexpr std::int64_t kCoarseDetents = 128;       // PLY-002: a POSITION detent = frames / 128
constexpr float kMaxExactFrames = 16777215.0f;     // 2^24 − 1 (v1's slice.start / slice.end span)

int formatInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}
int formatRelative(const void*, float, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "\xE2\x80\xB9 \xE2\x80\xBA"); // ‹ ›
}
constexpr ColumnSpec column(std::string_view label, float lo, float hi, int (*format)(const void*, float, char*,
                                                                                      int) noexcept) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = lo;
    c.maxValue = hi;
    c.format = format;
    return c;
}
// The strip's columns (v1 core/params/catalogue/slice.cpp view values), keyed as v1 named them.
constexpr std::string_view kKeys[] = {"slice.selected", "slice.position", "slice.start", "slice.end", "slice.area",
                                      "slice.colour"};
ColumnSpec colourColumn()
{
    auto c = *columns::find("track.colour");
    c.minValue = -1;
    return c;
}
const ColumnSpec kColumns[] = {column("SLICE No.", 1, kMaxSlices, &formatInt), column("POSITION", -1, 1, &formatRelative),
                               column("START", 0, kMaxExactFrames, &formatInt),
                               column("END", 0, kMaxExactFrames, &formatInt), column("AREA", -1, 1, &formatRelative),
                               colourColumn()};
constexpr float kDefaults[] = {1, 0, 0, 0, 0, -1};

class SetSliceBody final : public Widget, public StripOwner
{
public:
    explicit SetSliceBody(const BodyArgs& a) noexcept : host_(a.host) {}
    ~SetSliceBody() override
    {
        if (host_ != nullptr && heard_)
            host_->command({"wave.stop"});
    }
    RectF bounds() const noexcept override { return L::bodyRects(BodyTemplate::Full).content; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_->popupOpen()) // the lift goes to the popup: the line stays where it was
        {
            touch_.cancel();
            heldLine_ = -1;
            overview_.up();
            nav_.up();
        }
        if (touch_.tick(ctx.nowMs))
            take(touch_.held());
        if (const auto key = nav_.tick(ctx.nowMs); key != WaveNav::Key::None)
            zoomKey(key);
        panAtEdge();
        const auto m = model();
        const auto v = view();
        WaveformEditor::drawEditor(dl, ctx, kEditor, m);
        nav_.draw(dl, ctx, m, kPlot.w, host_->state().shift);
        if (m.frames <= 0)
            dl.text(kEditor.x + kEditor.w / 2, kEditor.y + kEditor.h / 2, Align::Centre, TextStyleId::Body, ctx.palette.text2,
                    "Load or record a sample on this track to chop it");
        for (int i = 0; i < kToolCount; ++i)
        {
            auto key = kToolKeys[static_cast<std::size_t>(i)];
            key.on = (i == TapCuts && cut_) || (i == Listen && listen_) || (i == ZeroSnap && zeroSnap());
            key.disabled = ! usable(i, v);
            key.focused = i == toolFocus_;
            drawWaveKey(dl, ctx, toolRect(i), key);
        }
        for (int t = 0; t < base::kTracks; ++t)
            drawPad(dl, ctx, t);
        if (heldLine_ >= 0)
        {
            const float x = WaveformEditor::xOf(m, kPlot, heldFrame_);
            dl.fill({x - 1.5f, kEditor.y + 4, 3, kEditor.h - 8}, ctx.palette.accent);
            drawLoupe(dl, ctx, kEditor, m, heldFrame_, x);
        }
        if (touch_.lifted())
        {
            const RectF chip {std::clamp(touch_.x() - 60, kEditor.x, kEditor.right() - 120), touch_.y() - 76, 120, 44};
            char text[24];
            std::snprintf(text, sizeof text, "SLICE %d", v.selected + 1);
            dl.fill(chip, ctx.palette.accent, tk::radiusS);
            dl.text(chip.x + chip.w / 2, CapMid {chip.y + chip.h / 2}, Align::Centre, TextStyleId::BodyStrong,
                    ctx.palette.onAccent, text);
        }
    }

    bool dirty(double) const override
    {
        if (host_ == nullptr)
            return false;
        if (host_->feeds().position(host_->state().selectedTrack) >= 0 || host_->feeds().auditionFrame() >= 0 ||
            touch_.waiting() || heldLine_ >= 0 || nav_.held())
            return true;
        const auto* sl = host_->viewAs<SliceView>("slices");
        return sl != nullptr && sl->hitSerial != seenHit_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (toolFocus_ >= 0)
                toolFocus_ = std::clamp(toolFocus_ + e.value, 0, kToolCount - 1);
            else
                zoom(e.value, host_->state().shift);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (host_->state().shift)
                toolFocus_ = toolFocus_ >= 0 ? -1 : 0;
            else if (toolFocus_ >= 0)
                use(toolFocus_);
            else
                hear(view());
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown)
            return touchDown(x, y, ctx.nowMs);
        const auto v = view();
        if (nav_.held())
        {
            if (e.value == touch::kUp)
                nav_.up();
            return true;
        }
        if (overview_.held())
        {
            if (e.value == touch::kDrag)
                overview_.drag(x, zoom_, v.frames, kPlot.w);
            else
                overview_.up();
            return true;
        }
        if (touch_.idle())
            return e.value == touch::kUp;
        if (v.track != touchTrack_ || v.frames != touchFrames_) // another track or sample came under the finger
        {
            touch_.cancel();
            heldLine_ = -1;
            return true;
        }
        const bool fine = host_->state().shift;
        gesture(e.value == touch::kDrag ? touch_.drag(x, y, ctx.nowMs, fine) : touch_.up(ctx.nowMs), v);
        return true;
    }

    // ---- strip ----
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        for (std::size_t k = 0; k < std::size(kKeys); ++k)
            if (kKeys[k] == key)
                return &kColumns[k];
        return nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (column < 0 || column >= static_cast<int>(std::size(kKeys)) || c.spec != &kColumns[column])
            return;
        c.value = kDefaults[column];
        const auto v = view();
        const int count = static_cast<int>(v.starts.size());
        if (v.frames <= 0 || count == 0)
        {
            c.disabled = column != 0;
            if (column == 0)
                c.valueText = "1";
            return;
        }
        const std::int64_t a = heldLine_ == v.selected ? heldFrame_ : v.starts[static_cast<std::size_t>(v.selected)];
        const std::int64_t b = v.selected + 1 >= count ? v.frames
                               : heldLine_ == v.selected + 1 ? heldFrame_ : v.starts[static_cast<std::size_t>(v.selected + 1)];
        switch (column)
        {
        case 0:
            std::snprintf(text_[0].data(), text_[0].size(), "%d", v.selected + 1);
            c.value = static_cast<float>(v.selected + 1);
            c.valueText = text_[0].data();
            if (v.selected < 64 && ((v.silent >> v.selected) & 1u) != 0)
                c.subReadout = amp2000::kTooShortColumn;
            break;
        case 1:
            c.subReadout = timeText(positionOf(v), v.rate, sub_[2]);
            [[fallthrough]];
        case 4:
            c.valueText = "\xE2\x80\xB9 \xE2\x80\xBA"; // ‹ › (relative)
            c.stepped = true;
            break;
        case 2:
        case 3:
        {
            const std::int64_t f = column == 2 ? a : b;
            const auto k = static_cast<std::size_t>(column);
            std::snprintf(text_[k].data(), text_[k].size(), "%lld", static_cast<long long>(f));
            c.value = static_cast<float>(f);
            c.valueText = text_[k].data();
            c.subReadout = timeText(f, v.rate, sub_[k - 2]);
            c.readOnly = column == 3 && v.selected + 1 >= count; // the last slice ends with the sample
            c.stepped = ! c.readOnly;
            break;
        }
        case 5:
            c.value = static_cast<float>(v.colour);
            if (v.colour < 0)
                c.valueText = "AUTO";
            c.stepped = true;
            break;
        default:
            break;
        }
    }
    long long stripSteps(int column, const ColumnSpec&, bool fine) const override
    {
        if (column < 1 || column > 3 || fine)
            return 0; // SLICE No. and AREA walk entry by entry
        const auto v = view();
        return v.frames > 0 ? v.frames / coarseStep(v.frames) : 0; // POSITION: frames / 128 a detent (zoomed: the window's)
    }
    bool stripTurn(int column, const ColumnSpec&, int detents, bool fine) override
    {
        if (host_ == nullptr)
            return true;
        const auto v = view();
        const int count = static_cast<int>(v.starts.size());
        switch (column)
        {
        case 0:
            choose(std::clamp(v.selected + detents, 0, std::max(0, count - 1)));
            return true;
        case 1: // the bar on its own: the slice it stands in becomes the current one
        {
            if (v.frames <= 0 || count == 0)
                return true;
            const auto target = std::clamp<std::int64_t>(positionOf(v) + (fine ? 1 : coarseStep(v.frames)) * detents, 0, v.frames - 1);
            const auto at = fine || ! zeroSnap() ? target : zeroNext(v.sample.overview, v.rate, target, detents > 0);
            pick(sliceAt(v, at), v);
            position_ = std::min(at, v.frames - 1);
            zoom_.centre = WaveformEditor::keepInView(model(), position_); // the bar stays on the screen, not the slice's start
            return true;
        }
        case 2: // START and END move the current slice's start (slice 1's too: its sound then begins later) and end
        case 3:
        {
            const int line = v.selected + (column == 3 ? 1 : 0);
            if (v.frames <= 0 || line >= count)
                return true;
            const std::int64_t step = fine ? 1 : coarseStep(v.frames);
            const std::int64_t from = v.starts[static_cast<std::size_t>(line)];
            const auto [lo, hi] = room(v, line);
            if (hi < lo)
                return true;
            auto target = std::clamp(from + step * detents, lo, hi);
            if (! fine && zeroSnap()) // the first crossing at or past the step, so a detent always moves on
            {
                const bool up = detents > 0;
                auto zero = zeroNext(v.sample.overview, v.rate, target, up);
                if (zero < lo || zero > hi) // none before the next cut: the last one on the way there
                    zero = zeroNext(v.sample.overview, v.rate, target, ! up);
                if (up ? zero <= from : zero >= from)
                    return true;
                target = zero;
            }
            if (host_->command({"slice.move", v.track, line, static_cast<int>(target)}) && line == v.selected)
                position_ = -1; // the bar goes with the slice's start
            return true;
        }
        case 4:
        {
            const int area = std::clamp(v.area + detents, 0, v.lastArea);
            if (area != v.area)
            {
                host_->command({"slice.area", v.track, area, 0});
                choose(area * v.areaStride); // the AREA's first slice
            }
            return true;
        }
        case 5:
            if (count > 0)
            {
                const int maxColour = static_cast<int>(kColumns[5].maxValue);
                const int next = std::clamp(v.colour + detents, -1, maxColour);
                if (next != v.colour)
                    host_->command({"slice.setColour", v.track, v.selected, next});
            }
            return true;
        default:
            return true;
        }
    }

    // The editor model now (also used by the tests).
    WaveformModel model() const
    {
        WaveformModel m;
        if (host_ == nullptr)
            return m;
        const auto v = view();
        m.colour = padInk(*host_, host_->state().selectedTrack);
        m.overview = v.sample.empty() ? nullptr : v.sample.overview;
        m.frames = v.frames;
        m.start = 0;
        m.end = v.frames;
        m.gridCount = 0;
        const int count = static_cast<int>(v.starts.size());
        m.slices = count;
        m.currentSlice = count > 0 ? v.selected + 1 : 0;
        if (count > 0)
        {
            std::copy(v.starts.begin(), v.starts.end(), points_.begin());
            if (heldLine_ >= 0 && heldLine_ < count) // the line in the finger's hand, not committed yet
                points_[static_cast<std::size_t>(heldLine_)] = heldFrame_;
            points_[static_cast<std::size_t>(count)] = v.frames;
            m.slicePoints = {points_.data(), static_cast<std::size_t>(count + 1)};
        }
        m.slicesEdited = v.edited;
        m.slicesSilent = v.silent;
        m.firstBox = v.area * v.areaStride;
        m.play = playFrame(v);
        m.positionBar = count > 0 && heldLine_ < 0 ? positionOf(v) : -1;
        zoom_.apply(m);
        // Zoomed, the window follows the current slice: when another is selected (SLICE No., a tap, a pad, ADD SLICE)
        // or its start moves, it comes into view if it is not (a tap on the overview still moves the window).
        if (count > 0)
        {
            const std::int64_t start = v.starts[static_cast<std::size_t>(v.selected)];
            if (v.selected != followSlice_ || start != followStart_)
            {
                followSlice_ = v.selected;
                followStart_ = start;
                zoom_.centre = m.zoomCentre = WaveformEditor::keepInView(m, start);
            }
        }
        return m;
    }

private:
    struct View
    {
        int track = 0; // 0-based
        SampleView sample {};
        std::int64_t frames = 0;
        double rate = 44100;
        std::span<const std::int64_t> starts {};
        std::uint64_t edited = 0;
        bool canAdd = false;
        int area = 0, lastArea = 0, areaStride = base::kPads, selected = 0;
        int colour = -1;
        std::uint64_t silent = 0; // 2000 MODE: bit k = slice k plays nothing (the 30 ms rule)
    };

    // A coarse POSITION / START detent: 1/128 of the sample, zoomed 1/128 of the window shown (as SAMPLING EDIT).
    std::int64_t coarseStep(std::int64_t frames) const noexcept
    {
        const std::int64_t s = ! zoom_.zoomed() ? frames / kCoarseDetents
                                                : std::llround(static_cast<double>(frames) / (kCoarseDetents * zoom_.zoomX));
        return s > 1 ? s : 1;
    }
    bool zeroSnap() const { return trackFlag(*host_, "wave.zeroSnap", host_->state().selectedTrack); }
    // The frames slice k's start may take: between its neighbours' starts.
    static std::pair<std::int64_t, std::int64_t> room(const View& v, int k) noexcept
    {
        const auto i = static_cast<std::size_t>(k);
        return {k > 0 ? v.starts[i - 1] + 1 : 0, (i + 1 < v.starts.size() ? v.starts[i + 1] : v.frames) - 1};
    }
    static int sliceAt(const View& v, std::int64_t frame) noexcept
    {
        const auto after = std::upper_bound(v.starts.begin(), v.starts.end(), frame) - v.starts.begin();
        return std::max(0, static_cast<int>(after) - 1);
    }

    View view() const
    {
        View v;
        v.track = (host_->state().selectedTrack - 1) & (base::kTracks - 1);
        if (std::exchange(shownTrack_, v.track) != v.track)
            position_ = -1;
        v.sample = sampleOf(*host_, v.track + 1);
        v.frames = v.sample.empty() ? 0 : v.sample.frames;
        if (std::exchange(shownFrames_, v.frames) != v.frames) // a zoom made for another length
            zoom_ = {1, zoom_.zoomY, 0.5};
        v.rate = v.sample.sampleRate > 0 ? v.sample.sampleRate : 44100.0;
        const auto* sl = host_->viewAs<SliceView>("slices");
        if (sl != nullptr && v.frames > 0)
        {
            v.starts = sl->starts.first(std::min<std::size_t>(sl->starts.size(), kMaxSlices));
            v.edited = sl->edited;
            v.canAdd = sl->canAdd;
            v.area = sl->area;
            v.lastArea = sl->lastArea;
            v.areaStride = sl->areaStride;
            // A pad hit in SLICE mode selects its slice (SLICE No. "also set by hitting a pad").
            if (sl->hitSerial != seenHit_)
            {
                if (sl->lastPadSlice >= 0)
                    choose(sl->lastPadSlice);
                seenHit_ = sl->hitSerial;
            }
        }
        const int count = static_cast<int>(v.starts.size());
        v.selected = std::clamp(selected_, 0, std::max(0, count - 1));
        if (count > 0 && (sl->colourOverrides & (std::uint64_t {1} << v.selected)) != 0)
            v.colour = sl->colours[static_cast<std::size_t>(v.selected)];
        if (count > 0 && amp2000::on(*host_, v.track + 1)) // 2000 MODE: the slices too short to sound
        {
            const auto get = [&](std::string_view id, float fallback)
            { return trackParam(*host_, id, v.track + 1, fallback); };
            v.silent = amp2000::silentSlices(get, v.sample, v.starts, sl->pitchCents);
        }
        return v;
    }
    std::int64_t playFrame(const View& v) const
    {
        const float pos = host_->feeds().position(v.track + 1);
        return pos >= 0 && v.frames > 0 ? static_cast<std::int64_t>(pos * static_cast<float>(v.frames))
                                        : auditionFrame(*host_, v.track + 1);
    }
    // The POSITION bar: where it was put last while that is in the current slice, else the slice's start.
    std::int64_t positionOf(const View& v) const noexcept
    {
        if (v.starts.empty())
            return 0;
        const auto a = v.starts[static_cast<std::size_t>(v.selected)];
        return position_ >= 0 && position_ < v.frames && (position_ >= a || v.selected == 0) && position_ < endOf(v) ? position_ : a;
    }
    void choose(int slice) const noexcept // by a knob or a pad: the bar stands on its start
    {
        selected_ = slice;
        position_ = -1;
    }
    static std::string_view timeText(std::int64_t f, double rate, std::array<char, 24>& buf)
    {
        const double sec = static_cast<double>(f) / rate;
        const int minutes = static_cast<int>(sec / 60.0);
        std::snprintf(buf.data(), buf.size(), "%d:%06.3f", minutes, sec - 60.0 * minutes);
        return buf.data();
    }
    void zoom(int detents, bool vertical)
    {
        if (vertical)
        {
            zoom_.zoomY = std::clamp(zoom_.zoomY * std::pow(2.0, detents / 4.0), 1.0, 8.0);
            return;
        }
        const auto v = view();
        if (v.frames <= 0)
            return;
        zoom_.zoomOn(std::pow(2.0, detents / 2.0), anchor(v), v.frames, kPlot.w); // about the current slice (SLC-006)
    }
    static std::int64_t anchor(const View& v) noexcept
    {
        return v.starts.empty() ? -1 : v.starts[static_cast<std::size_t>(v.selected)];
    }
    void zoomKey(WaveNav::Key key) const
    {
        const auto v = view();
        zoom_.zoomOn(key == WaveNav::Key::ZoomIn ? 2.0 : 0.5, anchor(v), v.frames, kPlot.w);
    }

    // ---- touch ----
    bool touchDown(float x, float y, double nowMs)
    {
        touch_.cancel();
        overview_.up();
        heldLine_ = -1;
        toolFocus_ = -1;
        if (const auto key = nav_.down(x, y, nowMs); key != WaveNav::Key::None)
        {
            if (key == WaveNav::Key::Undo)
                host_->command({host_->state().shift ? "wave.redo" : "wave.undo"});
            else
                zoomKey(key);
            return true;
        }
        for (int i = 0; i < kToolCount; ++i)
            if (contains(toolRect(i), x, y))
            {
                use(i);
                return true;
            }
        if (contains(kPadRow, x, y))
        {
            host_->showToast("Drag a slice down onto a pad, or use TO PAD");
            return true;
        }
        const auto v = view();
        if (v.frames <= 0)
            return contains(kEditor, x, y);
        if (overview_.down(nav_.overview(), x, y, zoom_))
            return true;
        if (! contains(kEditor, x, y))
            return false;
        const auto m = model();
        std::array<WaveTouch::Line, kMaxSlices> lines;
        std::size_t n = 0;
        for (std::size_t k = 0; k < v.starts.size(); ++k)
            if (const WaveTouch::Line line {static_cast<int>(k), WaveformEditor::xOf(m, kPlot, v.starts[k])};
                line.takes(x) && line.x >= kPlot.x - 1 && line.x <= kPlot.right() + 1) // only a line that shows
                lines[n++] = line;
        touchTrack_ = v.track;
        touchFrames_ = v.frames;
        touchSlice_ = sliceAt(v, WaveformEditor::frameAt(m, kPlot, x));
        touch_.down(x, y, nowMs, std::span(lines).first(n), zoom_.zoomed(), ! v.starts.empty());
        return true;
    }

    void gesture(const WaveTouch::Out& out, const View& v)
    {
        const auto m = model();
        switch (out.act)
        {
        case WaveTouch::Act::Move:
            if (heldLine_ < 0)
                take(out.line);
            place(WaveformEditor::frameAt(m, kPlot, out.x), v);
            break;
        case WaveTouch::Act::Release:
        {
            const int line = std::exchange(heldLine_, -1);
            if (line < 0 || ! holds(v, line) || heldFrame_ == heldFrom_)
                break;
            host_->command({"slice.place", v.track, line, static_cast<int>(heldFrame_)});
            if (listen_)
                hear(view());
            break;
        }
        case WaveTouch::Act::Pan: zoom_.pan(out.dx, kPlot.w); break;
        case WaveTouch::Act::Lift:
            pick(touchSlice_, v); // the one under the touch, wherever the view or the finger went since
            break;
        case WaveTouch::Act::Drop:
            if (const int pad = padAt(out.x, out.y); pad >= 0)
                send(pad);
            break;
        case WaveTouch::Act::Tap:
        case WaveTouch::Act::DoubleTap:
        {
            heldLine_ = -1; // a line that was only rested on
            const auto at = WaveformEditor::frameAt(m, kPlot, out.x);
            if (cut_ && v.canAdd)
            {
                cutAt(at, v);
                break;
            }
            pick(sliceAt(v, at), v);
            position_ = at; // ADD SLICE cuts where the finger was
            if (out.act == WaveTouch::Act::DoubleTap)
                showSlice(view());
            else if (listen_)
                hear(view());
            break;
        }
        default: break;
        }
    }
    void take(int line) const // from build() too, when a resting touch becomes a hold
    {
        const auto v = view();
        if (line < 0 || line >= static_cast<int>(v.starts.size()))
            return;
        heldLine_ = line;
        heldFrame_ = heldFrom_ = v.starts[static_cast<std::size_t>(line)];
        pick(line, v);
    }
    // The cuts are the ones the line was taken from (no UNDO or AUTO under the finger).
    bool holds(const View& v, int line) const noexcept
    {
        return line < static_cast<int>(v.starts.size()) && v.starts[static_cast<std::size_t>(line)] == heldFrom_;
    }
    // A slice picked by touch is on the screen already: the view stays.
    void pick(int slice, const View& v) const
    {
        choose(slice);
        if (slice < 0 || slice >= static_cast<int>(v.starts.size()))
            return;
        followSlice_ = slice;
        followStart_ = v.starts[static_cast<std::size_t>(slice)];
    }
    void place(std::int64_t frame, const View& v) const
    {
        if (heldLine_ < 0 || ! holds(v, heldLine_))
            return;
        const auto [lo, hi] = room(v, heldLine_);
        if (hi < lo)
            return;
        frame = std::clamp(frame, lo, hi);
        if (zeroSnap() && ! host_->state().shift)
            if (const auto zero = zeroNear(v.sample.overview, v.rate, frame); zero >= lo && zero <= hi)
                frame = zero;
        heldFrame_ = frame;
    }
    // A line held at the end of a zoomed plot brings more of the sample in, a frame at a time.
    void panAtEdge() const
    {
        const int edge = heldLine_ >= 0 && zoom_.zoomed() ? touch_.towardsEdge(kPlot) : 0;
        if (edge == 0)
            return;
        const double before = zoom_.centre;
        zoom_.pan(static_cast<float>(-edge) * kEdgePan, kPlot.w);
        if (zoom_.centre != before)
            place(WaveformEditor::frameAt(model(), kPlot, touch_.lineX()), view());
    }
    int padAt(float x, float y) const noexcept
    {
        if (y < kPadRow.y - 8) // a little above the row is still the pad
            return -1;
        for (int t = 0; t < base::kTracks; ++t)
            if (const auto r = padRect(t); x >= r.x - 2 && x < r.right() + 2)
                return t;
        return -1;
    }
    bool takesSlices(int track0) const
    {
        return track0 + 1 != host_->state().selectedTrack && trackMode(*host_, track0 + 1) == 0;
    }
    void drawPad(DrawList& dl, const UiContext& ctx, int t) const
    {
        const auto& p = ctx.palette;
        const auto r = padRect(t);
        const auto& s = host_->state().tracks[static_cast<std::size_t>(t)];
        const bool own = t + 1 == host_->state().selectedTrack, open = takesSlices(t);
        const bool over = open && touch_.lifted() && padAt(touch_.x(), touch_.y()) == t;
        if (over)
            dl.fill(r, p.accent, tk::radiusS);
        else if (s.hasContent || ! open)
            draw::controlFace(dl, p, r, open ? p.surface2 : p.surface1, tk::radiusS);
        else
            dl.stroke(r, p.borderStrong, 1.5f, tk::radiusS);
        if (open && touch_.lifted() && ! over)
            dl.stroke(r, p.accent, 2, tk::radiusS);
        const auto colour = padInk(*host_, t + 1, ! s.hasContent);
        dl.fill({r.x + 8, r.bottom() - 14, r.w - 16, 6}, open || own ? colour : theme::withOpacity(colour, 0.35f), tk::radiusXs);
        char number[12];
        std::snprintf(number, sizeof number, "%d", t + 1);
        const auto ink = over ? p.onAccent : open ? p.text1 : p.text3;
        dl.text(r.x + r.w / 2, CapMid {r.y + 24}, Align::Centre, TextStyleId::ValueS, ink, number);
        const auto what = own ? std::string_view("THIS") : ! open || s.hasContent ? s.typeBadge : std::string_view();
        if (! what.empty())
            dl.text(r.x + r.w / 2, CapMid {r.y + 50}, Align::Centre, TextStyleId::Caption, over ? p.onAccent : p.text2, what);
    }

    // ---- tools ----
    bool usable(int tool, const View& v) const
    {
        switch (tool)
        {
        case ZeroSnap:
        case Listen: return true;
        case TapCuts: return cut_ || (! v.starts.empty() && v.canAdd);
        case Add: return ! v.starts.empty() && v.canAdd;
        case Delete: return v.selected > 0;
        default: return v.frames > 0;
        }
    }
    void use(int tool)
    {
        const auto v = view();
        if (! usable(tool, v))
            return;
        switch (tool)
        {
        case TapCuts: cut_ = ! cut_; break;
        case Add: add(v); break;
        case Delete:
            if (host_->command({"slice.delete", v.track, v.selected, 0}))
            {
                choose(v.selected - 1);
                if (listen_)
                    hear(view());
            }
            break;
        case Grid: host_->open("slice.grid"); break; // 2 … 64; asks before discarding edited points (UI-296)
        case Auto: host_->command({"slice.auto", v.track}); break;
        case ZeroSnap: setTrackParam(*host_, "wave.zeroSnap", v.track + 1, zeroSnap() ? 0.0f : 1.0f); break;
        case ToPad:
        {
            popups::PadPickRequest request;
            char title[48];
            std::snprintf(title, sizeof title, "SLICE %d TO PAD", v.selected + 1);
            request.title = title;
            request.source = v.track + 1;
            request.onPick = [h = host_, track = v.track, slice = v.selected](int pad) {
                h->command({"slice.toPad", track, slice, pad});
            };
            host_->showPopup(popups::padPicker(std::move(request)));
            break;
        }
        case Listen:
            listen_ = ! listen_;
            if (! listen_)
                host_->command({"wave.stop"});
            break;
        case More: more(v); break;
        default: break;
        }
    }
    void more(const View& v)
    {
        ListRequest request;
        request.title = "CHOP";
        request.items = {{"ALL CUTS TO ZERO CROSSINGS", {}, {}, 0}, {"SLICES ACROSS THE PADS", {}, {}, 1},
                         {"PROCESS OR EXPORT SLICES", {}, {}, 2}};
        request.onChoose = [h = host_, track = v.track, slice = v.selected](int, const ListItem& item) {
            if (item.value == 0)
                h->command({"slice.snapAll", track});
            else if (item.value == 2)
                h->command({"slice.process", track});
            else
            {
                popups::PadPickRequest pick;
                char title[64];
                std::snprintf(title, sizeof title, "SLICES FROM %d: FIRST PAD", slice + 1);
                pick.title = title;
                pick.source = track + 1;
                pick.onPick = [h, track, slice](int pad) { h->command({"slice.toPads", track, slice, pad}); };
                h->showPopup(popups::padPicker(std::move(pick)));
            }
        };
        host_->showList(std::move(request));
    }
    void cutAt(std::int64_t frame, const View& v)
    {
        if (v.starts.empty())
            return;
        if (zeroSnap() && ! host_->state().shift)
            frame = zeroNear(v.sample.overview, v.rate, frame);
        if (std::binary_search(v.starts.begin(), v.starts.end(), frame)) // no sliver beside a cut that is there
        {
            host_->showToast("There is a cut here already");
            return;
        }
        if (! host_->command({"slice.cut", v.track, static_cast<int>(frame)}))
            return;
        const auto now = view();
        pick(sliceAt(now, frame), now);
        if (listen_)
            hear(view());
    }
    // At the POSITION bar. On the slice's start there is nothing to cut: at the playhead then, or in half.
    void add(const View& v)
    {
        const auto a = v.starts[static_cast<std::size_t>(v.selected)], b = endOf(v), bar = positionOf(v);
        const auto play = playFrame(v);
        cutAt(bar != a ? bar : play > a && play < b ? play : a + (b - a) / 2, v);
    }
    static std::int64_t endOf(const View& v) noexcept
    {
        const auto next = static_cast<std::size_t>(v.selected + 1);
        return next < v.starts.size() ? v.starts[next] : v.frames;
    }
    void hear(const View& v)
    {
        if (v.starts.empty())
            return;
        heard_ = true;
        host_->command({"wave.audition", v.track, static_cast<int>(v.starts[static_cast<std::size_t>(v.selected)]),
                        static_cast<int>(endOf(v))});
    }
    void send(int pad)
    {
        const auto v = view();
        if (takesSlices(pad))
            host_->command({"slice.toPad", v.track, v.selected, pad});
        else
            host_->showToast(pad == v.track ? "That pad already plays this sample" : "Choose a SAMPLE track's pad");
    }
    void showSlice(const View& v)
    {
        if (zoom_.zoomed())
            zoom_ = {1, zoom_.zoomY, 0.5};
        else if (! v.starts.empty())
            zoom_.show(static_cast<double>(v.starts[static_cast<std::size_t>(v.selected)]), static_cast<double>(endOf(v)),
                       v.frames, kPlot.w);
    }

    ScreenHost* host_;
    mutable WaveView zoom_;
    mutable WaveTouch touch_;
    mutable OverviewTouch overview_;
    mutable WaveNav nav_ {kNavRow};
    bool cut_ = false, listen_ = true, heard_ = false;
    int toolFocus_ = -1, touchTrack_ = -1, touchSlice_ = 0;
    std::int64_t touchFrames_ = 0;
    mutable int heldLine_ = -1; // the cut in the finger's hand (a slice index) and where it is now
    mutable std::int64_t heldFrame_ = 0, heldFrom_ = 0;
    mutable int selected_ = 0, followSlice_ = -1;
    mutable std::int64_t position_ = -1; // the POSITION bar, −1 = on the current slice's start
    mutable int shownTrack_ = -1;
    mutable std::int64_t shownFrames_ = 0;
    mutable std::int64_t followStart_ = -1;
    mutable std::uint64_t seenHit_ = 0;
    mutable std::array<std::int64_t, kMaxSlices + 1> points_ {};
    mutable std::array<std::array<char, 24>, 4> text_ {};
    mutable std::array<std::array<char, 24>, 3> sub_ {};
};

std::unique_ptr<Widget> makeSliceEditor(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SetSliceBody>(a);
}

} // namespace

void registerSetSlice(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SliceEditor", &makeSliceEditor);
    screens.add(ScreenSpec {.id = "track.playback.setSlice",
                            .title = "CHOP",
                            .parent = "track.playback",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "SliceEditor",
                            .strip = {"CHOP",
                                      {"slice.selected", "slice.position", "slice.start", "slice.end", "slice.area", "slice.colour"}}});
}
} // namespace gui::screens
