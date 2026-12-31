// SEQUENCE (07-ui-design/screens/sequence.md; UI-245…249, UI-345, UID-750…761; v1 ui/screens/sequence). Template
// grid, context bar trackContext, no rail: StepGrid + StepRuler of the selected track's shown bar, then TRIGGER TYPE
// (seq.triggerType), BAR, CLEAR TRIGGERS, QUANTIZE and RANDOMIZE SLICES when the bar has sequenced slices;
// knob strip OFF SET · RETRIGGER CNT · RETRIGGER SPD | SHIFT · SHIFT AREA · TRANSPOSE (separator after column 3).
// With SHIFT held, columns 2 and 3 set CONDITION and PROBABILITY. A held step or selected targets get their
// own locks. With neither selected, the knobs edit the track defaults.
// SHIFT + knob 1 sets DIRECTION when no steps are targeted.
// POLYMETER uses columns 4–6 for RESET · RATE · LENGTH (seq.reset, seq.rate, seq.loopLength).
//   - Step keys toggle target steps (UI-246; cleared on leaving: the targets live in the body). Holding a step key and
//     turning a lockable column still locks (UID-759, the shell's hold + turn); a release after such a turn does not
//     toggle the target. A tap on a cell toggles its target; a long-press (≥ 500 ms) holds the step.
//   - Columns 1–3 act on the targets (UID-755, SEQ-038): while targets exist the columns show the targets' value
//     (`—` when they differ, UID-760) and a turn writes the locks together (ParamSource::setLocks, pattern step 1–128;
//     offsets relative to each target, counts and speeds stepped from the first); with no target the shell edits the
//     track values, which apply to every unlocked step.
//   - SHIFT (column 4, relative) rotates the track's triggers inside SHIFT AREA (BAR = the shown bar, ALL = the
//     pattern) one step per detent (SEQ-036): command `seq.shift`.
//   - CLEAR TRIGGERS asks first (the domain's destructive message, command `seq.confirmClear`); with SHIFT held it
//     clears every bar of the track's pattern (all its steps, b = −1). QUANTIZE zeroes the targets' offsets (all
//     steps of the bar when none) without asking, with a toast (UID-758); on a note track, STEP or ROLL, it opens the
//     QUANTIZE dialog instead (grid · swing · ORIGINAL · APPLY: command `seq.quantizeNotes`).
//   - POLYMETER (ported from tristantinus's SP-16 APP): SHIFT held shows RESET · RATE · LENGTH on columns 4–6, the
//     pattern's RESET and the selected track's RATE and loop length (commands `seq.reset`, `seq.rate`, `seq.loop`);
//     the steps outside the track's loop are dimmed and the playhead walks the track's own loop.
//   - GENERATE (model/Generative.h): the STEP | GENERATE mode switcher inside the panel, or a tap on the strip tab,
//     opens the dedicated GENERATE screen (track.generate). When GENERATE is active on the track, the grid shows the
//     rhythm that will play and the status line shows the active Euclidean / Wogglebug patch.
//   - ROLL (note tracks only: MIDI / AS-1 / PLUGIN): the STEP | ROLL | GENERATE switcher shows the piano roll instead
//     of the grid (PianoRoll.h): the pattern or one bar of stored triggers and chords. A tap
//     selects a note, another its whole chord (an empty tap adds the step's note at that pitch), a double-tap removes
//     it, a drag pans the pitches, a drag on the keys' strip zooms them, a tap there refits them. The SELECTOR walks
//     the notes once one is selected (or from QUANTIZE on to the right) and its push removes the selection; the step
//     keys select the chords of their bar's steps, then each note. With a chord selected the knobs change all of it.
//     The knobs follow mtslp's opensp (AGPL-3.0-only): AREA (the pads' window of the scale), the selected note's
//     VELOCITY (else RETRIGGER CNT), RETRIGGER SPD, SHIFT, LENGTH and NOTE. SHIFT moves the selected note a step per
//     detent, with SHIFT held one tick (1/120 step); without a selection it rotates the whole pattern, with SHIFT held
//     it transposes every note. SHIFT held also gives ROTATE, CONDITION and PROBABILITY; POLYMETER's columns are
//     STEP's. A vertical drag on a stem of the velocity lane sets its notes' velocity, or the selected note's
//     (laneDown). Touch holds the step only in STEP mode. A recorded note's bar grows to the playhead while its pad or
//     key is held, then takes the held length on release. QUANTIZE applies to the selected note's step, the targets,
//     else every bar. The roll shows the stored triggers; GENERATE paints the grid only.
// The pattern's cells and the playing step come from the "sequence" view (SequenceView.h); commands in Commands.md.
// seq.shift and seq.triggerType have no catalogue row (v1 kept them as parameters): screen-local columns / state.
#include "gui/screens/sequence/QuantizePopup.h"
#include "gui/screens/sequence/SequenceView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/PianoRoll.h"
#include "gui/widgets/Segmented.h"
#include "gui/widgets/StepGrid.h"
#include "gui/widgets/StepRuler.h"
#include "params/Display.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <utility>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

struct BottomRow
{
    RectF triggerType, bar, clear, quantize;
};
struct BarButtons
{
    int first = 0, count = 0, available = 0;
};
constexpr RectF kModeSwitch{872, 298, 384, 68}; // in the open band between StepGrid (y 288) and StepRuler (y 376)
constexpr RectF kRollPanel{16, 152, 1248, 300}; // ROLL: the piano roll's panel (the switch row below it)
constexpr RectF kZoomOut{16, 456, 104, 56}, kFit{128, 456, 76, 56}, kZoomIn{212, 456, 104, 56};
constexpr RectF kRollRange{328, 456, 192, 56}, kRollDone{776, 456, 88, 56};
constexpr int kFocusQuantize = 3; // the SELECTOR's place on QUANTIZE
constexpr int kPressZoomOut = 5, kPressFit = 6, kPressZoomIn = 7;
constexpr std::string_view kRanges[] = {"ALL", "1 BAR"};
constexpr RectF kRollSwitch{880, 456, 384, 56}; // STEP | ROLL | GENERATE (a segment as wide as the STEP switch's)
// The shell rebinds the columns when the strip's address changes.
constexpr StripSpec kStepStrip {"SEQUENCE",
                                {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed", "seq.shift",
                                 "seq.shiftArea", "seq.transpose"},
                                1u << 3, // separator before column 4 (KnobStrip groupMask)
                                {"seq.direction", "seq.condition", "seq.probability", "seq.reset", "seq.rate",
                                 "seq.loopLength"},
                                "SEQUENCE SHIFT"};
constexpr StripSpec kTargetStrip = [] {
    auto strip = kStepStrip;
    strip.shiftColumns[0] = "seq.offset"; // held and selected steps keep both OFFSET bindings
    return strip;
}();
// ROLL's strip has one copy for each meaning of its columns (stripSpec).
constexpr std::string_view kAreaKey = "midi.scale.degreeOffset", kRotateKey = "seq.rotate";
constexpr StripSpec kRollStrip {"SEQUENCE",
                                {kAreaKey, "seq.retriggerCount", "seq.retriggerSpeed", "seq.shift", "seq.shiftArea",
                                 "seq.transpose"},
                                1u << 3,
                                {kRotateKey, "seq.condition", "seq.probability", "seq.shift", "seq.shiftArea",
                                 "seq.transpose"},
                                "SEQUENCE SHIFT",
                                1u << 3 | 1u << 4 | 1u << 5};
const std::array<StripSpec, 3> kRollStrips {kRollStrip, kRollStrip, kRollStrip}; // no note, a note, a note + held step
constexpr BottomRow kBottomRow {{16, 512, 472, 88}, {504, 512, 488, 88}, {1008, 512, 120, 88}, {1144, 512, 120, 88}};
// Leave room above the bottom row for its captions, clear of the ROLL controls.
constexpr BottomRow kRollRow {{16, 540, 472, 88}, {504, 540, 488, 88}, {1008, 540, 120, 88}, {1144, 540, 120, 88}};
constexpr BottomRow kSliceRow {{16, 512, 400, 88}, {432, 512, 376, 88}, {824, 512, 128, 88}, {968, 512, 128, 88}};
constexpr RectF kRandomize {1112, 512, 152, 88};
constexpr std::string_view kTypes[] = {"FULL", "HALF", "PARAM"};
constexpr std::string_view kLowerBars[] = {"BAR1", "BAR2", "BAR3", "BAR4"};
constexpr std::string_view kUpperBars[] = {"BAR5", "BAR6", "BAR7", "BAR8"};
constexpr std::string_view kAllBars[] = {"1", "2", "3", "4", "5", "6", "7", "8"};
constexpr int kBarsPerBank = base::kBarsPerPattern / 2;
constexpr std::string_view kColumnIds[3] = {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed"};
constexpr std::string_view kShiftColumnIds[3] = {"seq.offset", "seq.condition", "seq.probability"};
constexpr int kTargetColumns = 3, kColCount = 1, kColShift = 3;
constexpr double kLongPressMs = 500;
constexpr double kRollDoubleTapMs = 400; // ROLL: two taps on one note remove it
// lpx before a roll touch becomes a pan / zoom: the unit's resistive panel reports a still finger 5–30 lpx away
// between down and up, so a smaller slop turns taps into pans; a tap acts where it went down (rollUp).
constexpr float kRollDragSlop = 40;
constexpr float kLaneLpxPerVelocity = 2; // the velocity lane: a drag past its slop covers 1–127 on the screen
constexpr std::uint16_t kBarMask = 0xFFFFu; // lint-ok: one bar's step bits
constexpr std::string_view kNoteLockKeys[] = {"midi.note", "midi.note2", "midi.note3", "midi.note4",
                                              "midi.note5", "midi.note6", "midi.note7", "midi.note8"};
static_assert(std::size(kNoteLockKeys) == base::kMidiNotesPerStep);

// ROLL columns (screen-owned: SHIFT AREA's place is the selected note's gate, TRANSPOSE's its pitch).
int formatRollLength(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.2f", static_cast<double>(v));
}
int formatRollNote(const void*, float v, char* buf, int n) noexcept // catalogue convention: C0 = 0
{
    const auto name = PianoRoll::noteName(static_cast<int>(std::lround(v)));
    return std::snprintf(buf, static_cast<std::size_t>(std::max(n, 0)), "%.*s", static_cast<int>(name.size()),
                         name.data());
}
const ColumnSpec kRollLengthColumn = [] {
    ColumnSpec c;
    c.label = "LENGTH";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = 0.25f;
    c.maxValue = 64.0f;
    c.lockable = true; // a lock on the selected note's step (the track's LENGTH without one)
    c.coarseStep = 1.0f;
    c.fineStep = 0.25f;
    c.format = &formatRollLength;
    return c;
}();
const ColumnSpec kRollNoteColumn = [] {
    ColumnSpec c;
    c.label = "NOTE";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = 0.0f;
    c.maxValue = 127.0f;
    c.lockable = true; // the selected note's NOTE lock (a chord member's: its offset from the root)
    c.coarseStep = 1.0f;
    c.fineStep = 1.0f;
    c.format = &formatRollNote;
    return c;
}();
namespace sc = params::display::scales;
constexpr ColumnSpec kAreaColumn {.label = "AREA", .kind = ColumnSpec::Kind::Integer,
                                  .minValue = -sc::kMaxMidiAreaDegree, .maxValue = sc::kMaxMidiAreaDegree,
                                  .bipolar = true, .coarseStep = sc::kMidiAreaStep, .fineStep = sc::kMidiAreaStep};
constexpr ColumnSpec kVelocityColumn {.label = "VELOCITY", .kind = ColumnSpec::Kind::Integer,
                                      .minValue = 1, .maxValue = 127, .coarseStep = 1, .fineStep = 1};

int formatShift(const void*, float, char* buf, int n) noexcept // a relative control: each detent rotates one step
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "\xE2\x80\xB9 \xE2\x80\xBA");
}
// Column 4: v1's seq.shift (relative; no model value behind it). ROLL's other relative controls look the same.
ColumnSpec relativeColumn(std::string_view label)
{
    ColumnSpec c;
    c.label = label;
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1000;
    c.maxValue = 1000;
    c.format = &formatShift;
    return c;
}
const ColumnSpec kShiftColumn = relativeColumn("SHIFT"), kRotateColumn = relativeColumn("ROTATE"),
                 kTransposeColumn = relativeColumn("TRANSPOSE");

// POLYMETER's SHIFT columns (screen-owned: the values live in the pattern, which has no parameter scope).
constexpr const char* kResetNames[] = {"FREE", "PATTERN", "1 BAR", "2 BARS", "4 BARS", "8 BARS", "16 BARS"};
constexpr const char* kRateNames[] = {"1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4"};
constexpr int kResets = 7, kRates = 6;
constexpr const char* kDirections[] = {"FORWARD", "REVERSE", "PENDULUM", "PING-PONG"};
constexpr int kLastDirection = static_cast<int>(std::size(kDirections)) - 1;
int formatDirection(const void*, float v, char* buf, int n) noexcept
{
    const int i = std::clamp(static_cast<int>(std::lround(v)), 0, kLastDirection);
    return std::snprintf(buf, static_cast<std::size_t>(std::max(0, n)), "%s", kDirections[i]);
}
int formatReset(const void*, float v, char* buf, int n) noexcept
{
    const int i = std::clamp(static_cast<int>(std::lround(v)), 0, kResets - 1);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", kResetNames[i]);
}
int formatRate(const void*, float v, char* buf, int n) noexcept
{
    const int i = std::clamp(static_cast<int>(std::lround(v)), 0, kRates - 1);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", kRateNames[i]);
}
ColumnSpec ownColumn(std::string_view label, float maxValue, int (*format)(const void*, float, char*, int) noexcept)
{
    ColumnSpec c;
    c.label = label;
    c.kind = format != nullptr ? ColumnSpec::Kind::Enum : ColumnSpec::Kind::Integer;
    c.minValue = format != nullptr ? 0.0f : 1.0f;
    c.maxValue = maxValue;
    c.format = format;
    return c;
}
const ColumnSpec kDirectionColumn = ownColumn("DIRECTION", kLastDirection, &formatDirection);
const ColumnSpec kResetColumn = ownColumn("RESET", kResets - 1, &formatReset);
const ColumnSpec kRateColumn = ownColumn("RATE", kRates - 1, &formatRate);
const ColumnSpec kLoopColumn = ownColumn("LENGTH", base::kStepsPerPattern, nullptr);
const ColumnSpec kStockLoopColumn = ownColumn("LENGTH", base::kStockBarsPerPattern * kStepsPerBar, nullptr); // 4 BARS
bool isLoopColumn(const ColumnSpec* spec) noexcept { return spec == &kLoopColumn || spec == &kStockLoopColumn; }
constexpr const char* kGenPartNames[4] = {"BODY", "ECHO", "GHOST", "HALF"};
constexpr const char* kGenRouteNames[3] = {"PLAY", "GATE", "ADD"};

constexpr RectF modeSwitch(bool roll)
{
    return roll ? kRollSwitch : kModeSwitch;
}

void drawModeSwitch(DrawList& dl, const UiContext& ctx, RectF r, bool genActive, std::uint32_t trackInk,
                    bool focused, bool threeWay = false, bool rollActive = false)
{
    const auto& p = ctx.palette;
    if (p.cloudPop)
        dl.fill(r, theme::withOpacity(p.surface1, 0.86f), 22);
    else
        draw::controlFace(dl, p, r, p.surface2, tk::radiusS, false);
    const int segs = threeWay ? 3 : 2;
    const float w = r.w / static_cast<float>(segs);
    const auto seg = [&](int i) { return RectF {r.x + w * i + 3, r.y + 3, w - 6, r.h - 6}; };
    const auto label = [&](int i, std::string_view text, bool lit, std::uint32_t ink) {
        if (lit)
            dl.fill(seg(i), p.accent, p.cloudPop ? 19 : tk::radiusXs);
        dl.text(r.x + w * i + w * 0.5f, CapMid {r.y + r.h * 0.5f}, Align::Centre, TextStyleId::Label,
                lit ? p.onAccent : ink, text);
    };
    // Left: STEP (currently active screen); on note tracks ROLL sits between STEP and GENERATE.
    label(0, "STEP", ! rollActive, p.text1);
    if (threeWay)
        label(1, "ROLL", rollActive, p.text1);
    // Right: GENERATE (one tap to open track.generate; lit indicator dot when active)
    const float rx = r.x + w * (segs - 1);
    if (genActive)
        dl.fill({rx + 8, r.y + r.h * 0.5f - 4, 8, 8}, trackInk, 4);
    dl.text(rx + w * 0.5f + (genActive ? 4.0f : 0.0f), CapMid {r.y + r.h * 0.5f}, Align::Centre, TextStyleId::Label,
            genActive ? p.text1 : p.text2, "GENERATE");
    if (focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}

int segmentAt(RectF r, int count, float x, float y) noexcept
{
    if (! contains(r, x, y) || count <= 0)
        return -1;
    return std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(count))), 0, count - 1);
}

class SequenceBody final : public Widget, public StripOwner
{
public:
    explicit SequenceBody(const BodyArgs& a) : host_(a.host)
    {
        if (host_ != nullptr) // NOTE TRACKS OPEN IN; GENERATE's STEP button says which view it opens
            rollMode_ = ! std::exchange(host_->state().sequenceOnStep, false) &&
                        host_->values().get("seq.noteStart", 0) >= 0.5f;
    }

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& v = view();
        syncSelection(v);
        syncHold(ctx.nowMs);
        drawnPlaying_ = host_ != nullptr && host_->state().playing;
        const bool roll = rollShown(v);
        showingRoll_ = roll;
        drumRoll_ = v.drumPadRoot >= 0;
        const auto& m = model(ctx.nowMs, v);
        if (roll)
        {
            PianoRoll::draw(dl, ctx, rollModel(v));
            drawRollTools(dl, ctx, v);
        }
        else
        {
            StepGrid::draw(dl, ctx, m);
            const bool showConditions = host_ != nullptr && host_->state().shift;
            if (showConditions)
                drawConditions(dl, ctx, m);
            StepRuler::draw(dl, ctx, m);
        }

        const auto slices = sliceSteps(v);
        drawnSliceCount_ = sliceGridSize();
        drewSliceRow_ = slices != 0;
        const auto& row = slices != 0 ? kSliceRow : roll ? kRollRow : kBottomRow;
        const bool canRandomize = v.sliceCount > 1 && (slices & barSteps()) != 0;
        const int genFocus = canRandomize ? 5 : 4;
        if (host_ == nullptr || ! host_->state().shift)
        {
            const RectF sw = modeSwitch(roll);
            if (! roll)
                drawStatus(dl, ctx, v, m, sw);
            drawModeSwitch(dl, ctx, sw, v.generative, m.colour, focus_ == genFocus, v.noteTrack, roll);
        }

        SegmentedModel type {kTypes, triggerType(), 0, "TRIGGER TYPE", 0, focus_ == 0};
        Segmented::draw(dl, ctx, row.triggerType, type);
        const int count = base::barCount(m.length);
        const int bank = barBankStart(v);
        const auto items = barLabels(count, bank);
        const auto available = std::max(0, count - bank);
        drawnBars_ = {bank, static_cast<int>(items.size()), available};
        const auto disabled = (1u << items.size()) - (1u << available);
        const bool follow = host_ != nullptr && host_->state().playing && host_->state().bars.following();
        const char* caption = follow ? "BAR / FOLLOW" : "BAR";
        char barText[40];
        if (v.direction > 0 && v.direction <= kLastDirection)
        {
            std::snprintf(barText, sizeof barText, "%s · %s", caption, kDirections[v.direction]);
            caption = barText;
        }
        SegmentedModel page {items, bar() - bank, disabled, caption, 0, focus_ == 1};
        Segmented::draw(dl, ctx, row.bar, page);
        Button::draw(dl, ctx, row.clear, {"CLEAR", ButtonStyle::Plain, false, pressed_ == 2, focus_ == 2,
                                             host_ != nullptr && host_->state().shift ? "ALL BARS" : "TRIGGERS"});
        Button::draw(dl, ctx, row.quantize, {"QUANTIZE", ButtonStyle::Plain, false, pressed_ == 3, focus_ == 3});
        if (slices != 0)
            Button::draw(dl, ctx, kRandomize, {"RANDOMIZE", ButtonStyle::Plain, ! canRandomize, pressed_ == 4,
                                              focus_ == 4 && canRandomize, "SLICES"});
    }

    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        const auto& st = host_->state();
        return st.playing || drawnPlaying_ || bar() + 1 != model_.bar || st.patternTrackScope() != scope_ ||
               holdDue(nowMs) || (flashTargets_ != 0 && flashOn(nowMs) != (model_.flashing != 0)) ||
               sliceGridSize() != drawnSliceCount_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        syncSelection(controls());
        if (hal::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
        {
            if (rollArmed())
                stepKeyRoll(hal::indexOf(e.control), e.kind == Kind::Press);
            else
                stepKey(hal::indexOf(e.control), e.kind == Kind::Press);
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (! walkNotes(e.value))
                focus_ = std::clamp(focus_ + e.value, 0, lastSelectorButton());
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (rollArmed() && selValid_) // ROLL: the push removes the selected note
            {
                rollDeleteSelected();
                return true;
            }
            const int genFocus = canRandomizeSlices() ? 5 : 4;
            if (focus_ == genFocus)
            {
                if (! host_->state().shift)
                    host_->open("track.generate");
            }
            else if (focus_ != 4 || canRandomizeSlices())
                activate(focus_, -1);
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e, ctx);
        return false;
    }

    // --- the knob strip (StripOwner): columns 1–3 on the targets, SHIFT; tab tap opens GENERATE ---
    bool activateStripTab() override
    {
        if (host_ == nullptr)
            return false;
        host_->open("track.generate");
        return true;
    }
    // The shell resolves the strip before every draw and encoder event, including turns between frames.
    const StripSpec* contextualStrip() const override
    {
        stripNoteRead_ = false;
        if (host_ != nullptr && (host_->state().shift || host_->state().stepHeld > 0 || targets_.any()))
        {
            strip_ = controls();
            rollsRead_ = false;
            syncSelection(strip_);
        }
        if (rollArmed())
            return &kRollStrips[! selValid_ ? 0 : velocityKnob() ? 1 : 2];
        return host_ != nullptr && host_->state().shift && (host_->state().stepHeld > 0 || targets_.any())
                   ? &kTargetStrip : nullptr;
    }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        // ROLL: SHIFT AREA's place is the note's gate, TRANSPOSE's its pitch (no view reads: the last frame's flag).
        if (rollArmed())
        {
            if (key == kAreaKey)
                return &kAreaColumn;
            if (key == kRotateKey)
                return &kRotateColumn;
            if (key == "seq.retriggerCount" && velocityKnob())
                return &kVelocityColumn;
            if (key == "seq.shift" && ! selValid_ && host_->state().shift)
                return &kTransposeColumn;
            if (key == "seq.shiftArea")
                return &kRollLengthColumn;
            if (key == "seq.transpose")
                return &kRollNoteColumn;
        }
        return key == "seq.shift"        ? &kShiftColumn
               : key == "seq.direction" ? &kDirectionColumn
               : key == "seq.reset"      ? &kResetColumn
               : key == "seq.rate"       ? &kRateColumn
               : key == "seq.loopLength" ? (strip_.maxBars > kBarsPerBank ? &kLoopColumn : &kStockLoopColumn)
                                         : nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (loopColumn(c))
            return;
        if (rollColumn(c))
            return;
        if (column >= kTargetColumns || host_ == nullptr)
            return;
        const int held = host_->state().heldPatternStep();
        if (held > 0)
        {
            if ((column == 0 || countColumn(column) || columnKey(column) == "seq.retriggerSpeed") && ! c.locked)
                c.value = targetValue(column, held - 1);
            return;
        }
        if (targets_.none())
            return;
        float first = 0;
        bool mixed = false;
        int n = 0;
        for (int i = 0; i < base::kStepsPerPattern; ++i)
            if (targets_[i])
            {
                const float v = targetValue(column, i);
                if (n++ == 0)
                    first = v;
                else if (v != first)
                {
                    mixed = true;
                    break;
                }
            }
        c.value = first;
        if (mixed)
            c.valueText = "\xE2\x80\x94"; // — (UID-760)
        else if (c.spec != nullptr)
        {
            auto& text = columnText_[static_cast<std::size_t>(column)];
            const int len = c.spec->formatValue(first, text.data(), static_cast<int>(text.size()));
            c.valueText = std::string_view(text.data(), static_cast<std::size_t>(std::max(0, len)));
        }
    }
    long long stripSteps(int column, const ColumnSpec& spec, bool) const override
    {
        // SHIFT moves the steps one place per detent.
        return (column == kColShift && &spec == &kShiftColumn) || &spec == &kRotateColumn || &spec == &kTransposeColumn
                   ? 0
                   : -1;
    }
    bool stripTurn(int column, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (loopTurn(spec, detents))
            return true;
        if (rollTurn(column, spec, detents, fine))
            return true;
        if (host_ == nullptr)
            return false;
        const bool held = host_->state().stepHeld > 0;
        if (held && (column >= kTargetColumns || ! spec.lockable))
            return false;
        const int track = host_->state().selectedTrack - 1;
        if (column == kColShift) // SHIFT (SEQ-036)
        {
            const bool all = std::lround(trackParam(*host_, "seq.shiftArea", track + 1, 1)) != 0;
            host_->command({"seq.shift", track, all ? -1 : bar(), detents});
            return true;
        }
        const auto steps = held ? host_->state().heldPatternSteps() : targets_;
        if (column >= kTargetColumns)
            return false;
        const std::string_view key = columnKey(column);
        const auto scope = host_->state().trackScope();
        // RETRIGGER SPD runs in duration order. Its native indices keep older songs compatible.
        const bool speed = key == "seq.retriggerSpeed";
        const auto turn = [&](float value) {
            if (speed)
            {
                const auto& rate = params::spec(params::ParamId::SeqRetriggerSpeed);
                return static_cast<float>(rate.step(static_cast<double>(value), detents, fine));
            }
            return spec.step(value, detents, fine);
        };
        if (steps.none())
        {
            if (! speed)
                return false;
            auto& values = host_->values();
            values.set(key, scope, turn(values.get(key, scope)));
            return true;
        }
        // Held steps and offsets move independently. Touch targets share the first value otherwise.
        std::array<ParamSource::LockEdit, base::kStepsPerPattern> edits;
        std::size_t count = 0;
        float next = 0;
        for (int i = 0; i < base::kStepsPerPattern; ++i)
            if (steps[i])
            {
                if (count == 0 || held || column == 0)
                    next = turn(targetValue(column, i));
                edits[count++] = {key, i + 1, next};
            }
        host_->values().setLocks(scope, {edits.data(), count});
        return true;
    }

private:
    std::size_t sliceGridSize() const
    {
        const auto* slices = host_ != nullptr ? host_->viewAs<SliceView>("slices") : nullptr;
        return slices != nullptr ? slices->starts.size() : 0;
    }

    // POLYMETER's SHIFT columns: the value from the view; a turn sends the pattern's new RESET or the track's RATE /
    // loop length.
    bool loopColumn(ParamColumnModel& c) const
    {
        if (c.spec != &kDirectionColumn && c.spec != &kResetColumn && c.spec != &kRateColumn && ! isLoopColumn(c.spec))
            return false;
        const auto& v = strip_;
        if (c.spec == &kDirectionColumn)
            c.value = static_cast<float>(v.direction);
        else if (c.spec == &kResetColumn)
            c.value = static_cast<float>(v.reset);
        else if (c.spec == &kRateColumn)
            c.value = static_cast<float>(v.rate);
        else
        {
            c.value = static_cast<float>(v.loopLength);
            const int len = v.loopStart > 0 ? std::snprintf(loopText_.data(), loopText_.size(), "%d\xE2\x80\x93%d",
                                                            v.loopStart + 1, v.loopStart + v.loopLength)
                                            : std::snprintf(loopText_.data(), loopText_.size(), "%d", v.loopLength);
            c.valueText = std::string_view(loopText_.data(), static_cast<std::size_t>(std::clamp(len, 0, 23)));
        }
        return true;
    }
    bool loopTurn(const ColumnSpec& spec, int detents)
    {
        if (host_ == nullptr || (&spec != &kDirectionColumn && &spec != &kResetColumn &&
                                 &spec != &kRateColumn && ! isLoopColumn(&spec)))
            return false;
        const auto& v = strip_;
        const int track = host_->state().selectedTrack - 1;
        if (&spec == &kDirectionColumn)
            host_->command({"seq.direction", track, std::clamp(v.direction + detents, 0, kLastDirection), 0});
        else if (&spec == &kResetColumn)
            host_->command({"seq.reset", track, std::clamp(v.reset + detents, 0, kResets - 1), 0});
        else if (&spec == &kRateColumn)
            host_->command({"seq.rate", track, std::clamp(v.rate + detents, 0, kRates - 1), 0});
        else
            host_->command({"seq.loop", track, v.loopStart,
                            std::clamp(v.loopLength + detents, 1, std::max(1, v.length - v.loopStart))});
        return true;
    }

    // --- ROLL ---
    bool rollShown(const SequenceControls& v) const noexcept
    {
        return v.noteTrack && (v.drumPadRoot >= 0 ? drumRollMode_ : rollMode_);
    }
    // The strip and the keys read no views (a frame reads one grid, an encoder turn none): the last frame's flag.
    bool rollArmed() const noexcept { return showingRoll_; }
    // Knob 2 is the selected note's VELOCITY; with a step held it stays the step's RETRIGGER CNT.
    bool velocityKnob() const noexcept { return selValid_ && host_ != nullptr && host_->state().stepHeld <= 0; }

    // AREA: the scale degree the first pad plays (SET SCALE's page and its offset).
    int areaPage() const
    {
        return static_cast<int>(std::lround(trackParam(*host_, "midi.scale.area", host_->state().selectedTrack)));
    }
    int area() const
    {
        const auto offset = trackParam(*host_, kAreaKey, host_->state().selectedTrack);
        return sc::midiFirstPadDegree(areaPage(), static_cast<int>(std::lround(offset)));
    }

    int lastSelectorButton() const
    {
        return (canRandomizeSlices() ? 5 : 4) - (host_->state().shift ? 1 : 0);
    }

    // Notes are extra focus stops after QUANTIZE. Walk directly to the final stop, including turns
    // that cross between notes and buttons.
    bool walkNotes(int by)
    {
        if (! rollArmed() || by == 0)
            return false;
        if (! selValid_)
        {
            if (by < 0)
                return false;
            int toQuantize = kFocusQuantize - focus_;
            if (toQuantize < 0)
            {
                if (by == 1 || lastSelectorButton() > kFocusQuantize)
                    return false;
                toQuantize = 1; // SHIFT can hide the button that held focus before the turn
            }
            if (by <= toQuantize)
                return false;
            by -= toQuantize;
        }

        const auto& v = view();
        const int count = static_cast<int>(v.notes.size());
        // A forward turn selects the first note of a whole-chord selection before advancing.
        const int from = selValid_ ? selectedIndex(v) : -1;
        const int start = from - (chordSelected() && by > 0 ? 1 : 0);
        int next = (by < 0 ? std::max(0, start) : start) + by;
        if (next < 0 || next >= count)
        {
            // If this turn passed through an end note, leave the roll on its bar.
            const bool forward = by > 0;
            if (oneBar_ && count > 0 && (forward ? start < count - 1 || by > 1 : start > 0))
                selectBar((forward ? v.notes.back() : v.notes.front()).step / kStepsPerBar);
            clearRollSelection();
            const int lastButton = lastSelectorButton();
            if (next >= count && count > 0 && lastButton == kFocusQuantize)
                next = (next - count) % (count + 1) - 1; // the next stop after the last note is QUANTIZE
            if (next < 0 || next >= count)
            {
                const int stepsPastNotes = next < 0 ? next + 1 : next - count + 1;
                focus_ = std::clamp(kFocusQuantize + stepsPastNotes, 0, lastButton);
                return true;
            }
        }

        const auto note = v.notes[static_cast<std::size_t>(next)];
        showNote(note.step, note.slot);
        return true;
    }

    static float lowestTop(const PianoRollModel& m) noexcept // C0 as the bottom row
    {
        return m.gridRect().h / m.rowH - 1.0f;
    }

    const PianoRollModel& rollModel(const SequenceView& v) const
    {
        auto& m = roll_;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        m.panel = kRollPanel;
        const int length = std::max(1, v.length);
        const bool single = oneBar_ && length > kStepsPerBar;
        m.editBar = std::min(bar(), base::barCount(length) - 1);
        m.firstStep = single ? m.editBar * kStepsPerBar : 0;
        m.lengthSteps = single ? std::min(kStepsPerBar, length - m.firstStep) : length;
        m.notes = v.notes;
        m.colour = padInk(h, t);
        m.muted = st.tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))].muted;
        m.playFraction = st.playing && v.playStep > 0
                             ? (static_cast<float>(v.playStep - 1 - m.firstStep) + v.playFraction) / m.lengthSteps
                             : -1.0f;
        m.held = v.held;
        // Fit the entire phrase so a bar change never shifts the keys. Leave two rows of space either side
        // and at least 16 rows even at MIDI 0 or 127.
        int lo = v.drumPadRoot >= 0 ? v.drumPadRoot : 127;
        int hi = v.drumPadRoot >= 0 ? v.drumPadRoot + base::kPads - 1 : 0;
        for (const auto& n : v.notes)
        {
            lo = std::min(lo, static_cast<int>(n.note));
            hi = std::max(hi, static_cast<int>(n.note));
        }
        const int rows = std::clamp(hi - lo + 5, 16, 128);
        const auto g = m.gridRect();
        m.fitRowH = g.h / static_cast<float>(rows);
        if (! rollUserView_)
        {
            m.rowH = m.fitRowH;
            m.topNote = lo <= hi ? static_cast<float>((hi + lo + rows) / 2) : PianoRollModel::kDefaultTop;
        }
        m.topNote = std::clamp(m.topNote, lowestTop(m), 127.0f);
        m.selected = selectedIndex(v);
        m.wholeChord = chordSelected();
        if (selValid_ && m.selected < 0)
            clearRollSelection(); // the step was cleared, undone or shortened out of the pattern
        if (revealPitch_ && m.selected >= 0)
        {
            const auto pitch = static_cast<float>(v.notes[static_cast<std::size_t>(m.selected)].note);
            if (m.noteY(pitch) < g.y || m.noteY(pitch) + m.rowH > g.bottom())
                m.topNote = std::clamp(pitch + lowestTop(m) / 2, lowestTop(m), 127.0f);
        }
        revealPitch_ = false;
        return m;
    }

    bool chordSelected() const noexcept { return selValid_ && selSlot_ == kWholeChord; }
    bool selects(const RollNote& n) const noexcept
    {
        return selValid_ && n.step == selStep_ && (selSlot_ == kWholeChord || n.slot == selSlot_);
    }
    int selectedIndex(const SequenceView& v) const noexcept // a chord's first note
    {
        for (std::size_t i = 0; i < v.notes.size(); ++i)
            if (selects(v.notes[i]))
                return static_cast<int>(i);
        return -1;
    }
    static int notesOf(const SequenceView& v, int step) noexcept
    {
        return static_cast<int>(
            std::ranges::count(v.notes, step, [](const RollNote& n) { return static_cast<int>(n.step); }));
    }

    void selectNote(int step, int slot) const // the selection mirrors into the targets (columns 1–3, CLEAR)
    {
        lastTapMs_ = -10000;
        selStep_ = step;
        selSlot_ = slot;
        selValid_ = true;
        revealPitch_ = true;
        targets_.reset();
        targets_.set(static_cast<std::size_t>(step));
    }
    void clearRollSelection() const
    {
        lastTapMs_ = -10000;
        selValid_ = false;
        targets_.reset();
    }

    void showNote(int step, int slot) // … and in 1 BAR its bar
    {
        selectNote(step, slot);
        if (oneBar_ && step / kStepsPerBar != bar())
            selectBar(step / kStepsPerBar);
    }
    // After a move: the note of this pitch that was not there `before`, or its chord. At a slow RATE a tick can be too
    // short to show: the note is still on its `step`.
    using Starts = std::array<int, static_cast<std::size_t>(base::kStepsPerPattern)>; // of one pitch, by step
    Starts startsOf(int pitch) const
    {
        Starts starts;
        starts.fill(std::numeric_limits<int>::min());
        for (const auto& n : view().notes)
            if (n.note == pitch)
                starts[static_cast<std::size_t>(n.step)] = n.start;
        return starts;
    }
    void followNote(int step, int pitch, const Starts& before, bool chord)
    {
        const RollNote* found = nullptr;
        for (const auto& n : view().notes)
            if (n.note == pitch &&
                (before[static_cast<std::size_t>(n.step)] != n.start || (found == nullptr && n.step == step)))
                found = &n;
        if (found != nullptr)
            showNote(found->step, chord ? kWholeChord : found->slot);
        else
            clearRollSelection();
    }

    // The strip's selected note, null without one: its columns share one read of the pattern (contextualStrip). A whole
    // chord reads as its first note, as loud as its loudest and as long as its longest, which the knobs set.
    const RollNote* selectedNote() const
    {
        if (! selValid_)
            return nullptr;
        if (! stripNoteRead_)
        {
            const auto& v = view();
            const int idx = selectedIndex(v);
            stripNote_ = idx >= 0 ? std::optional(v.notes[static_cast<std::size_t>(idx)]) : std::nullopt;
            for (const auto& n : v.notes)
                if (stripNote_ && selects(n))
                {
                    stripNote_->velocity = std::max(stripNote_->velocity, n.velocity);
                    stripNote_->length = std::max(stripNote_->length, n.length);
                }
            stripNoteRead_ = true;
        }
        return stripNote_ ? &*stripNote_ : nullptr;
    }

    float rollLength() const // the selected note's gate, else the track's LENGTH
    {
        if (const auto* note = selectedNote())
            return static_cast<float>(note->length) / 120.0f;
        return trackParam(*host_, "midi.length", host_->state().selectedTrack, 1.0f);
    }

    static constexpr int kWholeChord = -1; // in place of a slot: every note of the step
    // The commands' address of a chord's note: the step and its slot.
    static constexpr int noteArg(int step, int slot) noexcept { return step | ((slot + 1) << 8); }
    static constexpr int kTicks = 1 << 16; // seq.rollShift: ticks, not steps

    bool rollColumn(ParamColumnModel& c) const
    {
        if (c.spec == &kAreaColumn)
        {
            c.value = static_cast<float>(host_ != nullptr ? area() : 0);
            c.disabled = drumRoll_; // its pads are the drums
            return true;
        }
        if (c.spec == &kVelocityColumn)
        {
            if (const auto* note = selectedNote())
                c.value = static_cast<float>(note->velocity);
            return true;
        }
        if (c.spec == &kRotateColumn || c.spec == &kTransposeColumn)
            return true;
        if (c.spec != &kRollLengthColumn && c.spec != &kRollNoteColumn)
            return false;
        if (host_ == nullptr || ! rollArmed())
        {
            c.disabled = true;
            return true;
        }
        if (c.spec == &kRollLengthColumn)
        {
            c.value = rollLength();
            const int len = c.spec->formatValue(c.value, rollLenText_.data(), static_cast<int>(rollLenText_.size()));
            c.valueText = std::string_view(rollLenText_.data(), static_cast<std::size_t>(std::clamp(len, 0, 15)));
        }
        else
        {
            const auto* note = selectedNote();
            if (note == nullptr)
            {
                c.value = 60;
                c.inactive = true;
                c.valueText = "\xE2\x80\x94"; // — (no note selected)
            }
            else
            {
                c.value = static_cast<float>(note->note);
                const int len =
                    c.spec->formatValue(c.value, rollNoteText_.data(), static_cast<int>(rollNoteText_.size()));
                c.valueText = std::string_view(rollNoteText_.data(), static_cast<std::size_t>(std::clamp(len, 0, 15)));
            }
        }
        return true;
    }

    bool rollTurn(int column, const ColumnSpec& spec, int detents, bool fine)
    {
        if (host_ == nullptr || ! rollArmed())
            return false;
        const int track = host_->state().selectedTrack - 1;
        if (&spec == &kRotateColumn)
        {
            const int length = view().length;
            if (host_->command({"seq.shift", track, -1, detents}) && selValid_ && selStep_ < length)
                showNote(((selStep_ + detents) % length + length) % length, selSlot_); // the note goes along
            return true;
        }
        if (&spec == &kTransposeColumn)
        {
            host_->command({"seq.transposeNotes", track, 0, detents});
            return true;
        }
        if (&spec == &kAreaColumn)
        {
            const int next =
                std::clamp(area() + detents * sc::kMidiAreaStep, sc::kMinMidiAreaDegree, sc::kMaxMidiAreaDegree);
            host_->values().set(kAreaKey, host_->state().trackScope(),
                                static_cast<float>(next - areaPage() * sc::kPads));
            return true;
        }
        if (&spec == &kVelocityColumn)
        {
            if (const auto* note = selectedNote())
                host_->command({"seq.rollVelocity", track, noteArg(selStep_, selSlot_),
                                std::clamp(note->velocity + detents, 1, 127)});
            return true;
        }
        if (&spec == &kRollLengthColumn)
        {
            // Quarter steps: from a length as it was played, the turn starts at the next one its way.
            const float now = rollLength(), lines = now / spec.fineStep;
            const float from = (detents > 0 ? std::floor(lines) : std::ceil(lines)) * spec.fineStep;
            const float v = spec.clamp(from + static_cast<float>(detents) * (fine ? spec.fineStep : spec.coarseStep));
            if (detents < 0 && v > now)
                return true; // a tap shorter than the knob goes
            if (selValid_)
                host_->command({"seq.rollLength", track, noteArg(selStep_, selSlot_),
                                static_cast<int>(std::lround(v * 4))}); // quarter steps
            else
                host_->values().set("midi.length", host_->state().trackScope(), v);
            return true;
        }
        if (&spec == &kRollNoteColumn)
        {
            rollNoteTurn(detents);
            return true;
        }
        if (column == kColShift)
        {
            rollShiftTurn(detents, fine);
            return true;
        }
        return false;
    }

    // The selected note, or null once it is gone (the selection goes with it).
    const RollNote* noteToEdit()
    {
        const auto& v = view();
        const int idx = selectedIndex(v);
        if (idx >= 0)
            return &v.notes[static_cast<std::size_t>(idx)];
        clearRollSelection();
        return nullptr;
    }

    void rollNoteTurn(int detents) // the selected note's pitch, a semitone per detent; the chord's others stay
    {
        const auto* chosen = selValid_ ? noteToEdit() : nullptr;
        if (chosen == nullptr)
            return;
        const auto note = *chosen;
        if (chordSelected())
        {
            revealPitch_ |= host_->command(
                {"seq.rollPitch", host_->state().selectedTrack - 1, noteArg(note.step, kWholeChord), detents});
            return;
        }
        std::array<bool, 128> sounded {}; // the step's pitches before
        for (const auto& n : view().notes)
            sounded[n.note] |= n.step == note.step;
        if (! host_->command(
                {"seq.rollPitch", host_->state().selectedTrack - 1, noteArg(note.step, note.slot), detents}))
            return;
        for (const auto& n : view().notes)
            if (n.step == note.step && ! sounded[n.note])
            {
                selectNote(n.step, n.slot);
                return;
            }
    }

    void rollShiftTurn(int detents, bool fine) // the selected note in time (no selection: the whole pattern)
    {
        const int track = host_->state().selectedTrack - 1;
        if (! selValid_)
        {
            host_->command({"seq.shift", track, -1, detents});
            return;
        }
        const auto* chosen = noteToEdit();
        if (chosen == nullptr)
            return;
        const auto note = *chosen;
        const int last = std::max(0, view().length - 1);
        const int to = std::clamp(note.step + detents, 0, last);
        if (! fine && to == note.step)
            return;
        const int start = fine ? note.start + detents : note.start + (to - note.step) * 120;
        const auto before = startsOf(note.note);
        if (host_->command({"seq.rollShift", track, noteArg(note.step, selSlot_) | (fine ? kTicks : 0), detents}))
            followNote(note.step, note.note, before, chordSelected());
        else if (start >= 0 && start < (last + 1) * 120)
        {
            const int step = std::min(fine ? (start + 60) / 120 : to, last);
            const bool taken = step != note.step && view().programmed[static_cast<std::size_t>(step)];
            host_->showToast(taken ? "Step occupied" : "No room there");
        }
    }

    // The note, or a step's whole chord, then its neighbour (repeated pushes clear a run).
    void rollDeleteNote(int step, int slot, int idx)
    {
        const auto& v = view();
        const auto count = static_cast<int>(v.notes.size());
        const auto stays = [&](int i) {
            return i != idx && (slot != kWholeChord || v.notes[static_cast<std::size_t>(i)].step != step);
        };
        std::optional<RollNote> next;
        for (int i = idx; i < count && ! next; ++i)
            if (stays(i))
                next = v.notes[static_cast<std::size_t>(i)];
        for (int i = std::min(idx, count - 1); i >= 0 && ! next; --i)
            if (stays(i))
                next = v.notes[static_cast<std::size_t>(i)];
        if (! host_->command({"seq.rollDelete", host_->state().selectedTrack - 1, step, slot}))
        {
            if (slot == 0)
                host_->showToast("Keep a note up to B9 in the chord"); // a step's NOTE goes no higher
            return;
        }
        clearRollSelection();
        if (next)
            for (const auto& n : view().notes) // its slot is another when it has become the chord's NOTE
                if (n.step == next->step && n.note == next->note)
                    selectNote(n.step, slot == kWholeChord && notesOf(view(), n.step) > 1 ? kWholeChord : n.slot);
    }

    void rollDeleteSelected()
    {
        const auto& v = view();
        const int idx = selectedIndex(v);
        if (idx < 0)
        {
            clearRollSelection();
            return;
        }
        rollDeleteNote(selStep_, selSlot_, idx);
    }

    void rollAddAt(int step, int pitch) // an empty tap: the step's note at that pitch, then selected
    {
        const auto& v = view();
        pitch = std::clamp(pitch, 0, 127);
        int count = 0;
        bool present = false;
        for (const auto& n : v.notes)
            if (n.step == step)
            {
                ++count;
                present |= n.note == pitch;
            }
        if (present)
        {
            host_->showToast("Note exists");
            return;
        }
        if (count >= static_cast<int>(base::kMidiNotesPerStep))
        {
            host_->showToast("Step full");
            return;
        }
        if (count == 0 && v.programmed[static_cast<std::size_t>(step)] &&
            v.cells[static_cast<std::size_t>(step)].kind != StepKind::Param)
        {
            host_->showToast("Step silenced"); // a MidiVelocity lock of 0: the note would not sound
            return;
        }
        if (! host_->command({"seq.rollAdd", host_->state().selectedTrack - 1, step, pitch}))
        {
            host_->showToast("Step full"); // the AS-1's second note, or a stale view
            return;
        }
        for (const auto& n : view().notes)
            if (n.step == step && n.note == pitch)
            {
                rollUserView_ = true; // keep the grid under the finger when adding a run of notes
                selectNote(step, n.slot);
                break;
            }
    }

    void stepKeyRoll(int n, bool down) // the step keys select the notes of their steps: a chord, then each of its notes
    {
        const auto key = std::uint32_t{1} << (n - 1);
        if (down)
        {
            pressedStepKeys_ |= key;
            return;
        }
        if ((pressedStepKeys_ & key) == 0)
            return;
        pressedStepKeys_ &= ~key;
        const auto& hold = host_->state().stepKeyHold(n);
        if (hold.step <= 0 || hold.edited)
            return;
        const int step = hold.step - 1;
        const auto& v = view();
        int slots[base::kMidiNotesPerStep] = {};
        int count = 0;
        for (const auto& note : v.notes)
            if (note.step == step && count < static_cast<int>(base::kMidiNotesPerStep))
                slots[count++] = note.slot;
        if (count == 0)
        {
            if (selValid_ && selStep_ == step)
                clearRollSelection();
            return;
        }
        if (! selValid_ || selStep_ != step)
        {
            selectNote(step, count > 1 ? kWholeChord : slots[0]);
            return;
        }
        for (int i = 0; i < count; ++i)
            if (slots[i] == selSlot_)
            {
                if (i + 1 < count)
                    selectNote(step, slots[i + 1]);
                else
                    clearRollSelection();
                return;
            }
        selectNote(step, slots[0]);
    }

    void drawRollTools(DrawList& dl, const UiContext& ctx, const SequenceView& v) const
    {
        const auto& p = ctx.palette;
        const auto& m = roll_;
        Button::draw(dl, ctx, kZoomOut, {"ZOOM −", ButtonStyle::Plain, m.rowH <= m.fitRowH, pressed_ == kPressZoomOut});
        Button::draw(dl, ctx, kFit, {"FIT", ButtonStyle::Plain, false, pressed_ == kPressFit});
        Button::draw(dl, ctx, kZoomIn, {"ZOOM +", ButtonStyle::Plain, m.rowH >= PianoRollModel::kMaxRowH,
                                        pressed_ == kPressZoomIn});
        if (v.length > kStepsPerBar)
            Segmented::draw(dl, ctx, kRollRange, {kRanges, oneBar_ ? 1 : 0});
        const float left = v.length > kStepsPerBar ? kRollRange.right() + 12 : kZoomIn.right() + 24;
        constexpr float kPlaceColumn = 76;
        const auto place = [&](float x, int step, int velocity) {
            char label[24];
            std::snprintf(label, sizeof label, "BAR %d", step / kStepsPerBar + 1);
            dl.text(x, CapMid {473}, Align::Left, TextStyleId::BodyStrong, p.text1, label);
            std::snprintf(label, sizeof label, "STEP %02d", step % kStepsPerBar + 1);
            dl.text(x + kPlaceColumn, CapMid {473}, Align::Left, TextStyleId::BodyStrong, p.text1, label);
            std::snprintf(label, sizeof label, "VEL %d", velocity);
            dl.text(x, CapMid {495}, Align::Left, TextStyleId::Body, p.text2, label);
        };
        if (m.selected < 0 && rollDown_ && rollLane_ && rollMoved_ && laneVelocity_ > 0)
        {
            place(left, laneTarget_ & 0xFF, laneSent_);
            return;
        }
        if (m.selected < 0)
        {
            dl.text(left, CapMid {473}, Align::Left, TextStyleId::BodyStrong, p.text1,
                    v.notes.empty() ? "TAP GRID TO ADD A NOTE" : "TAP TO ADD OR SELECT");
            dl.text(left, CapMid {495}, Align::Left, TextStyleId::Body, p.text2,
                    v.generative ? "GEN ON  /  STORED NOTES" : "DRAG TO SCROLL PITCHES");
            return;
        }
        const auto& n = m.notes[static_cast<std::size_t>(m.selected)];
        // Keep the two columns aligned as pitch names, velocity and gate length change.
        const RectF pitch {left, kRollDone.y + 6, 64, kRollDone.h - 12};
        const auto name = m.wholeChord ? std::string_view("CHORD") : PianoRoll::noteName(n.note);
        const auto style = fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::BodyStrong}, name, pitch.w - 6);
        dl.fill(pitch, p.accentWeak, tk::radiusS);
        dl.text(pitch.x + pitch.w / 2, CapMid {484}, Align::Centre, style, p.text1, name);
        int velocity = 0, ticks = 0; // a chord's loudest and longest note
        for (const auto& s : m.notes)
            if (m.isSelected(s))
            {
                velocity = std::max(velocity, static_cast<int>(s.velocity));
                ticks = std::max(ticks, m.displayLength(s));
            }
        const float x = pitch.right() + 10;
        place(x, n.step, velocity);
        char length[24];
        std::snprintf(length, sizeof length, "LEN %.2f", ticks / 120.0);
        dl.text(x + kPlaceColumn, CapMid {495}, Align::Left, TextStyleId::Body, p.text2, length);
        Button::draw(dl, ctx, kRollDone, {"DONE"});
    }

    void zoomPitch(float factor)
    {
        auto& m = roll_;
        const bool in = factor > 1;
        if ((in && m.rowH >= PianoRollModel::kMaxRowH) || (! in && m.rowH <= m.fitRowH))
            return;
        const auto& v = view();
        const int idx = selectedIndex(v);
        const float centre = idx >= 0 ? v.notes[static_cast<std::size_t>(idx)].note : m.topNote - lowestTop(m) / 2;
        m.rowH = in ? std::min(m.rowH * factor, PianoRollModel::kMaxRowH) : std::max(m.rowH * factor, m.fitRowH);
        m.topNote = std::clamp(centre + lowestTop(m) / 2, lowestTop(m), 127.0f);
        rollUserView_ = true;
    }

    bool rollDown(float x, float y)
    {
        const auto& m = roll_;
        if (! contains(m.gridRect(), x, y))
            lastTapMs_ = -10000;
        if (contains(kZoomOut, x, y) || contains(kZoomIn, x, y))
        {
            const bool in = contains(kZoomIn, x, y);
            pressed_ = in ? kPressZoomIn : kPressZoomOut;
            zoomPitch(in ? 1.5f : 1.0f / 1.5f);
            return true;
        }
        if (contains(kFit, x, y))
        {
            pressed_ = kPressFit;
            rollUserView_ = false;
            return true;
        }
        if (selValid_ && contains(kRollDone, x, y))
        {
            clearRollSelection();
            return true;
        }
        if (const int range = segmentAt(kRollRange, 2, x, y); range >= 0 && controls().length > kStepsPerBar)
        {
            oneBar_ = range == 1;
            if (oneBar_ && selValid_ && selStep_ / kStepsPerBar != bar())
                selectBar(selStep_ / kStepsPerBar);
            return true;
        }
        rollLane_ = contains(m.inner(), x, y) && y >= m.laneRect().y;
        if (rollLane_)
            laneDown(x);
        else if (! contains(m.keysRect(), x, y) && ! contains(m.gridRect(), x, y))
            return false; // below the panel: the bottom row takes it
        rollDown_ = true;
        downFirstStep_ = m.firstStep;
        downLength_ = m.lengthSteps;
        rollMoved_ = false;
        rollZoom_ = contains(m.keysRect(), x, y);
        rollDownX_ = x;
        rollDownY_ = y;
        const auto g = m.gridRect();
        zoomRowH_ = m.rowH;
        zoomY_ = y;
        zoomAnchor_ = m.topNote - (y - g.y) / m.rowH; // the pitch under the finger
        return true;
    }

    // What a drag in the velocity lane sets: the chord of the nearest stem (the one note of a stem that starts apart
    // from its chord), or the selected note when the finger is at its stem, on the VEL label or near no other stem. A
    // selected note outside the shown bars is left alone.
    void laneDown(float x)
    {
        const auto& v = view();
        const auto& m = roll_;
        const auto away = [&](const RollNote& n) {
            const auto stem = m.stemColumn(n);
            return std::abs(stem.x + stem.w / 2 - x);
        };
        const RollNote* target = nullptr;
        float nearest = std::max(kRollDragSlop, m.laneRect().w / static_cast<float>(m.lengthSteps));
        for (const auto& n : v.notes)
            if (m.stemShown(n) && away(n) <= nearest)
            {
                target = &n;
                nearest = away(n);
            }
        int slot = -1;
        if (target != nullptr)
        {
            int together = 0, all = 0;
            for (const auto& n : v.notes)
            {
                together += n.sharesStem(*target) ? 1 : 0;
                all += n.step == target->step ? 1 : 0;
            }
            slot = together == 1 && all > 1 ? target->slot : -1;
        }
        if (const int idx = selectedIndex(v); idx >= 0)
        {
            const auto& n = v.notes[static_cast<std::size_t>(idx)];
            const bool shown = m.stemShown(n) || (n.step >= m.firstStep && n.step < m.firstStep + m.lengthSteps);
            const auto near = [&](const RollNote& s) {
                return selects(s) && (target->sharesStem(s) || away(s) <= kRollDragSlop);
            };
            if (shown && (target == nullptr || x < m.laneRect().x || std::ranges::any_of(v.notes, near)))
            {
                target = &n;
                slot = selSlot_;
            }
        }
        laneVelocity_ = 0;
        if (target != nullptr)
            for (const auto& n : v.notes)
                if (n.step == target->step && (slot < 0 || n.slot == slot))
                    laneVelocity_ = std::max(laneVelocity_, static_cast<int>(n.velocity));
        laneSent_ = laneVelocity_;
        laneTarget_ = target != nullptr ? noteArg(target->step, slot) : 0;
    }

    void laneDrag(float y)
    {
        const float up = rollDownY_ - y;
        if (! rollMoved_ && std::abs(up) >= kRollDragSlop)
        {
            rollMoved_ = true;
            laneFrom_ = up > 0 ? kRollDragSlop : -kRollDragSlop; // from here on, so that the value does not jump
            const int track = host_->state().selectedTrack;
            if (laneVelocity_ > 0 && trackMode(*host_, track) == 4 && // PLUGIN: every note plays at 127
                ! trackFlag(*host_, "env.velocitySensitive", track, true))
            {
                laneVelocity_ = 0;
                host_->showToast("Track VELOCITY is OFF");
            }
            if (selValid_ && laneVelocity_ > 0 && laneTarget_ != noteArg(selStep_, selSlot_))
                clearRollSelection(); // it sets other notes
        }
        if (! rollMoved_ || laneVelocity_ == 0)
            return;
        const int velocity =
            std::clamp(laneVelocity_ + static_cast<int>(std::lround((up - laneFrom_) / kLaneLpxPerVelocity)), 1, 127);
        if (velocity == laneSent_)
            return;
        laneSent_ = velocity;
        host_->command({"seq.rollVelocity", host_->state().selectedTrack - 1, laneTarget_, velocity});
    }

    void rollDrag(float x, float y)
    {
        if (rollLane_)
        {
            laneDrag(y);
            return;
        }
        if (! rollMoved_ && std::hypot(x - rollDownX_, y - rollDownY_) < kRollDragSlop)
            return;
        rollMoved_ = true;
        lastTapMs_ = -10000;
        auto& m = roll_;
        const auto g = m.gridRect();
        if (rollZoom_) // a drag of 87 lpx on the keys doubles a row's height
        {
            constexpr float kZoomPerLpx = 0.008f;
            m.rowH =
                std::clamp(zoomRowH_ * std::exp(-(y - zoomY_) * kZoomPerLpx), m.fitRowH, PianoRollModel::kMaxRowH);
            m.topNote = std::clamp(zoomAnchor_ + (y - g.y) / m.rowH, lowestTop(m), 127.0f);
            if (m.rowH > m.fitRowH)
                rollUserView_ = true;
            else if (y > zoomY_)
                rollUserView_ = false; // zoomed out as far as it goes: the notes' range again
            return;
        }
        rollUserView_ = true; // the rows follow the finger, a row per row's height
        m.topNote = std::clamp(zoomAnchor_ + (y - g.y) / m.rowH, lowestTop(m), 127.0f);
    }

    void rollUp(double nowMs) // a tap acts at its down point: the up point drifts on the resistive panel
    {
        rollDown_ = false;
        const float x = rollDownX_, y = rollDownY_;
        if (rollLane_ || rollMoved_ || downFirstStep_ != roll_.firstStep || downLength_ != roll_.lengthSteps)
        {
            lastTapMs_ = -10000;
            return; // a following bar may have replaced the one under the finger
        }
        if (rollZoom_) // a tap on the keys refits the pitches
        {
            rollUserView_ = false;
            lastTapMs_ = -10000;
            return;
        }
        PianoRollModel m = roll_; // the geometry of this frame, the notes of this moment (a knob may have turned)
        m.notes = view().notes;
        const int idx = m.pick(x, y);
        if (idx < 0)
        {
            const auto g = m.gridRect();
            if (x < g.x || x >= g.x + g.w)
                return;
            const int step = std::clamp(m.tickAt(x) / 120, 0, std::max(0, view().length - 1));
            const int pitch = m.noteAt(x, y);
            if (pitch < 0 || pitch > 127)
                return;
            lastTapMs_ = -10000;
            rollAddAt(step, pitch);
            return;
        }
        const auto note = m.notes[static_cast<std::size_t>(idx)];
        if (note.step == lastTapStep_ && note.slot == lastTapSlot_ && nowMs - lastTapMs_ < kRollDoubleTapMs)
        {
            lastTapMs_ = -10000;
            rollDeleteNote(note.step, note.slot, idx);
            return;
        }
        if (! selects(note))
            selectNote(note.step, note.slot);
        else if (! chordSelected() && notesOf(view(), note.step) > 1)
            selectNote(note.step, kWholeChord);
        else
            clearRollSelection();
        // Either toggle can begin a double tap. Selections made by other controls cancel it.
        lastTapStep_ = note.step;
        lastTapSlot_ = note.slot;
        lastTapMs_ = nowMs;
    }

    const SequenceView& view() const noexcept
    {
        static const SequenceView kEmpty {}; // rt-ok: message-thread constant, the empty pattern
        const auto* v = host_ != nullptr ? host_->viewAs<SequenceView>("sequence") : nullptr;
        return v != nullptr ? *v : kEmpty;
    }
    const SequenceControls& controls() const noexcept
    {
        const auto* v = host_ != nullptr ? host_->viewAs<SequenceControls>("sequence.controls") : nullptr;
        if (v != nullptr)
            return *v;
        return view();
    }

    void syncSelection(const SequenceControls& v) const
    {
        if (host_ == nullptr)
            return;
        auto& st = host_->state();
        const bool scopeChanged = scope_ != st.patternTrackScope();
        if (! scopeChanged && project_ == v.projectGeneration)
            return;
        scope_ = st.patternTrackScope();
        project_ = v.projectGeneration;
        if (scopeChanged) // a new track / pattern / project: the selection and the pitch view start over
        {
            if (rollTrack_ != st.trackScope())
            {
                rollTrack_ = st.trackScope();
                drumRollMode_ = true;
            }
            targets_.reset();
            selValid_ = false;
            rollUserView_ = false;
            oneBar_ = false;
            rollDown_ = false;
            lastTapMs_ = -10000;
        }
        else if (! rollShown(v)) // an edit: the grid's targets follow the cells; the roll's selection survives them
            targets_.reset();
        pressedStepKeys_ = 0;
        if (heldByTouch_)
            st.setTouchStepHeld(0);
        st.sequenceStepTouched = false;
        heldByTouch_ = false;
        touchStep_ = 0;
    }

    int barCount() const noexcept { return base::barCount(controls().length); }
    // SHIFT shows BAR5–BAR8; not in BAR MODE 4 BARS, whose patterns have four bars at most.
    int barBankStart(const SequenceControls& v) const noexcept
    {
        return host_ != nullptr && host_->state().shift && v.maxBars > kBarsPerBank ? kBarsPerBank : 0;
    }
    static std::span<const std::string_view> barLabels(int count, int bank) noexcept
    {
        if (bank != 0)
            return kUpperBars;
        if (count <= kBarsPerBank)
            return kLowerBars;
        return kAllBars;
    }
    int bar() const noexcept
    {
        return host_ != nullptr ? host_->state().bars.shown() : 0;
    }
    int firstStep() const noexcept { return bar() * kStepsPerBar; }
    // TRIGGER TYPE: v1's project parameter seq.triggerType, read through the ParamSource when it knows the key (no
    // catalogue row yet), else kept by the body; the domain hears every change (`seq.triggerType`).
    int triggerType() const
    {
        if (host_ != nullptr && host_->values().spec("seq.triggerType") != nullptr)
            return std::clamp(static_cast<int>(std::lround(host_->values().get("seq.triggerType", 0))), 0, 2);
        return host_ != nullptr ? host_->state().stepEntry : 0;
    }
    void setTriggerType(int type)
    {
        host_->state().stepEntry = type;
        if (host_->values().spec("seq.triggerType") != nullptr)
            host_->values().set("seq.triggerType", 0, static_cast<float>(type));
        host_->command({"seq.triggerType", type, 0, 0});
    }

    // The grid model now.
    const StepGridModel& model(double nowMs, const SequenceView& v) const
    {
        auto& m = model_;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        m.track = t;
        m.length = v.length;
        m.retriggerSwing = v.retriggerSwing;
        m.bar = bar() + 1;
        m.colour = padInk(h, t);
        m.muted = st.tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))].muted;
        m.targets = base::stepKeyBits(targets_, firstStep());
        // Only visible trigger marks flash. A selected rest still has its steady grid halo.
        flashTargets_ = m.targets;
        for (int n = 0; n < kStepsPerBar; ++n)
        {
            auto& cell = m.cells[static_cast<std::size_t>(n)];
            cell = v.cells[static_cast<std::size_t>(firstStep() + n)];
            if (cell.kind == StepKind::Empty)
                flashTargets_ &= static_cast<std::uint16_t>(~(1u << n));
        }
        m.flashing = flashOn(nowMs) ? flashTargets_ : 0;
        m.heldSteps = base::stepKeyBits(st.heldPatternSteps(), firstStep());
        m.outside = 0; // POLYMETER: the steps outside a loop of the track's own are dimmed
        if (v.loopStart > 0 || v.loopLength < v.length)
            for (int n = 0; n < kStepsPerBar; ++n)
                if (const int s = firstStep() + n; s < v.loopStart || s >= v.loopStart + v.loopLength)
                    m.outside = static_cast<std::uint16_t>(m.outside | (1u << n));
        m.playStep = 0;
        m.playFraction = 0;
        if (st.playing && v.playStep > 0 && (v.playStep - 1) / kStepsPerBar == bar())
        {
            m.playStep = (v.playStep - 1) % kStepsPerBar + 1;
            m.playFraction = v.playFraction;
        }
        return m;
    }

    bool countColumn(int column) const noexcept
    {
        return column == kColCount && host_ != nullptr && ! host_->state().shift;
    }

    // Column k's key on the page the shell shows (the SHIFT page while SHIFT is held: the strip has a shift tab).
    std::string_view columnKey(int k) const noexcept
    {
        const auto& ids = host_ != nullptr && host_->state().shift ? kShiftColumnIds : kColumnIds;
        return ids[static_cast<std::size_t>(k)];
    }
    // Both roll controls should start at their sounding values, including on the first turn.
    float targetValue(int k, int step) const
    {
        const std::string_view key = columnKey(k);
        const auto scope = host_->state().trackScope();
        float v = 0;
        if (host_->values().lockOf(key, scope, step + 1, v))
            return v;
        const auto i = static_cast<std::size_t>(step);
        if (k == 0 && strip_.offsets[i] != 0)
            return strip_.offsets[i];
        const bool speed = key == "seq.retriggerSpeed";
        if (countColumn(k) && strip_.counts[i] != 0)
            return strip_.counts[i];
        if ((countColumn(k) || speed) && strip_.hasBursts)
        {
            if (! rollsRead_)
            {
                const auto& grid = view();
                for (std::size_t s = 0; s < grid.cells.size(); ++s)
                {
                    strip_.counts[s] = static_cast<std::uint8_t>(grid.cells[s].retrigCount);
                    rollSpeeds_[s] = static_cast<std::uint8_t>(grid.cells[s].retrigSpeed);
                }
                rollsRead_ = true;
            }
            return speed ? rollSpeeds_[i] : strip_.counts[i];
        }
        return host_->values().get(key, scope);
    }

    void drawStatus(DrawList& dl, const UiContext& ctx, const SequenceView& v, const StepGridModel& m,
                    RectF sw) const
    {
        const CapMid mid{sw.y + sw.h * 0.5f};
        if (v.generative)
        {
            char woggle[24]{}, burst[24]{}, badge[96];
            if (v.genWoggle > 0)
                std::snprintf(woggle, sizeof woggle, " \xC2\xB7 %s %d%%", v.genGroove ? "GROOVE" : "WOGGLE", v.genWoggle);
            if (v.genBurst > 0)
                std::snprintf(burst, sizeof burst, " \xC2\xB7 ROLL %d%%", v.genBurst);
            const auto* part = v.genPart == 0 ? "" : kGenPartNames[std::clamp(v.genPart, 0, 3)];
            std::snprintf(badge, sizeof badge, "%.*s %d/%d%s%s \xC2\xB7 %s%s%s", static_cast<int>(v.genCell.size()),
                          v.genCell.data(), v.genHits, v.genLength, v.genPart == 0 ? "" : " ", part,
                          kGenRouteNames[std::clamp(v.genRoute, 0, 2)], woggle, burst);
            dl.fill({StepGrid::kCellX0, sw.y + sw.h * 0.5f - 12, 5, 24}, m.colour, 2);
            dl.text(StepGrid::kCellX0 + 16, mid, Align::Left, TextStyleId::Label, ctx.palette.text1, badge);
        }
        if (targets_.any())
        {
            const int total = static_cast<int>(targets_.count());
            const int visible = std::popcount(m.targets);
            char text[40];
            if (visible == total)
                std::snprintf(text, sizeof text, "%d SELECTED", total);
            else
                std::snprintf(text, sizeof text, "%d SELECTED \xC2\xB7 %d HERE", total, visible);
            dl.text(sw.x - 20, mid, Align::Right, TextStyleId::Label, ctx.palette.accent, text);
        }
    }

    // The gap above the timing ruler keeps both values legible without hiding slice and repeat labels.
    void drawConditions(DrawList& dl, const UiContext& ctx, const StepGridModel& m) const
    {
        const auto* spec = host_->values().spec("seq.condition");
        if (spec == nullptr)
            return;
        for (int i = 0; i < kStepsPerBar; ++i)
        {
            if (m.cells[static_cast<std::size_t>(i)].kind == StepKind::Empty)
                continue;
            const auto cell = StepGrid::cell(i + 1);
            const float x = cell.x + cell.w / 2;
            const float condition = targetValue(1, firstStep() + i);
            const float chance = targetValue(2, firstStep() + i);
            const bool outside = (m.outside >> i & 1u) != 0;
            char text[24];
            if (condition > 0 && condition <= spec->maxValue)
            {
                spec->formatValue(condition, text, sizeof text);
                dl.text(x, CapMid{cell.bottom() + 26}, Align::Centre, TextStyleId::Label,
                        outside ? ctx.palette.text3 : ctx.palette.text1, text);
            }
            if (chance < 100)
            {
                std::snprintf(text, sizeof text, "%ld%%", std::lround(std::max(chance, 0.0f)));
                dl.text(x, CapMid{cell.bottom() + 54}, Align::Centre, TextStyleId::Caption,
                        outside ? ctx.palette.text3 : ctx.palette.text2, text);
            }
        }
    }

    // --- step keys / cells ---
    void stepKey(int n, bool down)
    {
        const auto key = std::uint32_t{1} << (n - 1);
        if (down)
        {
            pressedStepKeys_ |= key;
            return;
        }
        if ((pressedStepKeys_ & key) == 0)
            return;
        pressedStepKeys_ &= ~key;
        const auto& hold = host_->state().stepKeyHold(n);
        if (hold.step > 0 && ! hold.edited)
            toggleTarget(hold.step); // hold + turn writes locks, so the release leaves the target alone (UID-759)
    }
    void toggleTarget(int step) { targets_.flip(step - 1); }
    void selectBar(int bar)
    {
        auto& bars = host_->state().bars;
        bars.setCount(barCount());
        bars.select(bar);
    }

    // --- bottom row ---
    void activate(int control, int segment)
    {
        switch (control)
        {
        case 0:
            setTriggerType(segment >= 0 ? segment : (triggerType() + 1) % 3);
            break;
        case 1:
        {
            const int bank = barBankStart(controls());
            const int available = barCount() - bank;
            if (available > 0)
            {
                const int current = bar() - bank;
                const int next = current < 0 ? 0 : (current + 1) % available;
                selectBar(bank + next);
            }
            break;
        }
        case 2:
            askClear();
            break;
        case 3:
            quantize();
            break;
        case 4:
            host_->command({"seq.randomizeSlices", host_->state().selectedTrack - 1, bar(), barSteps()});
            break;
        default:
            break;
        }
        focus_ = control;
    }

    // The steps an action works on: the shown bar's targets, else every step of the bar (bit n = step n + 1).
    std::uint16_t barSteps() const noexcept
    {
        const auto shown = base::stepKeyBits(targets_, firstStep());
        return shown != 0 ? shown : kBarMask;
    }

    std::uint16_t sliceSteps(const SequenceView& v) const noexcept
    {
        if (v.sliceCount == 0) // DECK cue numbers use the same cells, without a sample grid.
            return 0;
        const int first = firstStep();
        std::uint16_t mask = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
            if (v.cells[static_cast<std::size_t>(first + n)].slice >= 0)
                mask = static_cast<std::uint16_t>(mask | (1u << n));
        return mask;
    }

    bool canRandomizeSlices() const
    {
        const auto& v = view();
        return v.sliceCount > 1 && (sliceSteps(v) & barSteps()) != 0;
    }

    // A note in the overview may belong to a different bar from the step keys. Never broaden its
    // CLEAR / QUANTIZE to the entire bar under those keys.
    int editBar() const noexcept { return rollArmed() && selValid_ ? selStep_ / kStepsPerBar : bar(); }
    std::uint16_t editSteps() const noexcept
    {
        return rollArmed() && selValid_ ? static_cast<std::uint16_t>(1u << (selStep_ % kStepsPerBar)) : barSteps();
    }

    void askClear()
    {
        const auto& v = view();
        const int track = host_->state().selectedTrack - 1;
        if (host_->state().shift) // SHIFT + CLEAR: every bar of the track's pattern
        {
            int triggers = 0;
            for (int s = 0; s < std::min(v.length, base::kStepsPerPattern); ++s)
            {
                const bool on = v.generative ? v.programmed[static_cast<std::size_t>(s)]
                                             : v.cells[static_cast<std::size_t>(s)].kind != StepKind::Empty;
                triggers += on ? 1 : 0;
            }
            if (triggers == 0)
            {
                host_->showToast("No triggers to clear");
                return;
            }
            host_->command({"seq.confirmClear", track, -1, 0});
            return;
        }
        const auto mask = editSteps();
        const int page = editBar();
        int triggers = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
        {
            const auto step = static_cast<std::size_t>(page * kStepsPerBar + n);
            const bool on = v.generative ? v.programmed[step] : v.cells[step].kind != StepKind::Empty;
            triggers += (mask >> n & 1u) != 0 && on ? 1 : 0;
        }
        if (triggers == 0)
        {
            host_->showToast("No triggers to clear");
            return;
        }
        // The domain asks "Clear N triggers on track T, bar B?" (CANCEL / CLEAR) and clears on CLEAR.
        host_->command({"seq.confirmClear", track, page, mask});
    }

    void quantize()
    {
        const auto& v = view();
        if (v.noteTrack) // its notes have times of their own: the QUANTIZE dialog
        {
            openQuantizePopup(*host_, host_->state().selectedTrack - 1,
                              rollArmed() && selValid_ ? base::stepBit(selStep_) : targets_);
            return;
        }
        const auto mask = editSteps();
        const int page = editBar();
        int moved = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
        {
            const auto step = static_cast<std::size_t>(page * kStepsPerBar + n);
            moved += (mask >> n & 1u) != 0 && v.stepOffsets[step] ? 1 : 0;
        }
        host_->command({"seq.quantize", host_->state().selectedTrack - 1, page, mask});
        char text[48];
        std::snprintf(text, sizeof text, "Quantized %d trigger%s", moved, moved == 1 ? "" : "s");
        host_->showToast(text);
    }

    bool touchAt(const hal::ControlEvent& e, UiContext& ctx)
    {
        const float x = touch::x(e), y = touch::y(e);
        const auto& tv = view();
        const bool roll = rollShown(tv);
        if (e.value == touch::kUp)
        {
            if (roll && rollDown_)
            {
                rollUp(ctx.nowMs);
                return true;
            }
            if (host_->state().sequenceStepTouched && touchStep_ > 0)
            {
                if (heldByTouch_)
                    host_->state().setTouchStepHeld(0);
                else if (! holdDue(ctx.nowMs))
                    toggleTarget(touchStep_);
            }
            host_->state().sequenceStepTouched = false;
            touchStep_ = 0;
            heldByTouch_ = false;
            pressed_ = -1;
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (roll && rollDown_)
            {
                rollDrag(x, y);
                return true;
            }
            return false;
        }
        if (e.value != touch::kDown)
            return false;
        rollDown_ = false; // a popup may have taken the previous lift
        if (tv.noteTrack && ! host_->state().shift) // STEP | ROLL | GENERATE
        {
            const RectF sw = modeSwitch(roll);
            if (const int seg = segmentAt(sw, 3, x, y); seg >= 0)
            {
                lastTapMs_ = -10000;
                if (seg == 2)
                    host_->open("track.generate");
                else if (roll != (seg == 1))
                {
                    clearRollSelection(); // STEP's multi-selection and ROLL's single note have different targets
                    auto& mode = tv.drumPadRoot >= 0 ? drumRollMode_ : rollMode_;
                    showingRoll_ = mode = seg == 1;
                }
                return true;
            }
        }
        else if (const int seg = segmentAt(kModeSwitch, 2, x, y); ! host_->state().shift && seg >= 0)
        {
            if (seg == 1)
                host_->open("track.generate");
            return true;
        }
        if (roll)
        {
            if (rollDown(x, y))
                return true;
        }
        else if (const int n = StepGrid::stepAt(x, y); n > 0)
        {
            touchStep_ = firstStep() + n;
            host_->state().sequenceStepTouched = true;
            touchAtMs_ = ctx.nowMs;
            heldByTouch_ = false;
            return true;
        }
        const auto& row = drewSliceRow_ ? kSliceRow : roll ? kRollRow : kBottomRow;
        // SHIFT and sample loads can change the next frame's buttons before the current frame leaves the display.
        if (const int b = segmentAt(row.bar, drawnBars_.count, x, y); b >= 0)
        {
            if (b < drawnBars_.available)
            {
                selectBar(drawnBars_.first + b);
                focus_ = 1;
            }
            return true;
        }
        const auto& v = tv;
        const auto slices = sliceSteps(v);
        // The sample can finish loading between the last frame and a tap. Wait for the new button layout.
        if ((slices != 0) != drewSliceRow_)
            return false;
        if (const int seg = segmentAt(row.triggerType, static_cast<int>(std::size(kTypes)), x, y); seg >= 0)
            activate(0, seg);
        else if (contains(row.clear, x, y))
        {
            pressed_ = 2;
            activate(2, -1);
        }
        else if (contains(row.quantize, x, y))
        {
            pressed_ = 3;
            activate(3, -1);
        }
        else if (slices != 0 && contains(kRandomize, x, y))
        {
            if (v.sliceCount > 1 && (slices & barSteps()) != 0)
            {
                pressed_ = 4;
                activate(4, -1);
            }
        }
        else
            return false;
        return true;
    }

    static bool flashOn(double nowMs) noexcept { return std::fmod(nowMs, 500.0) < 250.0; } // 2 Hz (UID-755)
    bool holdDue(double nowMs) const noexcept
    {
        return host_ != nullptr && host_->state().sequenceStepTouched && touchStep_ > 0 && ! heldByTouch_ &&
               nowMs - touchAtMs_ >= kLongPressMs;
    }
    void syncHold(double nowMs) const
    {
        if (holdDue(nowMs))
        {
            heldByTouch_ = true;
            host_->state().setTouchStepHeld(touchStep_); // a long-press holds the step
        }
    }

    ScreenHost* host_;
    mutable StepGridModel model_ {};
    mutable SequenceControls strip_;
    mutable std::array<std::uint8_t, base::kStepsPerPattern> rollSpeeds_ {};
    mutable bool rollsRead_ = false;
    mutable std::uint16_t scope_ = 0, flashTargets_ = 0;
    mutable std::uint64_t project_ = 0;
    mutable bool drawnPlaying_ = false;
    mutable base::StepMask targets_; // bit s = pattern step s (0-based) is a target
    bool rollMode_ = false;
    mutable bool drumRollMode_ = true; // a drum track starts on ROLL, with its own STEP/ROLL choice
    mutable std::uint16_t rollTrack_ = 0;
    mutable bool showingRoll_ = false; // the strip uses the most recently drawn view
    mutable bool drumRoll_ = false;    // … of a drum plug-in's track
    mutable PianoRollModel roll_ {};
    mutable bool rollUserView_ = false; // the pitch view is the user's (pan / zoom), not the fit
    mutable bool revealPitch_ = false; // bring the next step-key selection or NOTE edit into view once
    mutable bool oneBar_ = false;
    mutable int selStep_ = 0, selSlot_ = 0; // ROLL: the selected note (0-based step, chord slot or kWholeChord)
    mutable bool selValid_ = false;
    mutable bool rollDown_ = false;
    bool rollMoved_ = false, rollZoom_ = false, rollLane_ = false;
    int laneTarget_ = 0, laneVelocity_ = 0, laneSent_ = 0; // the velocity lane's drag: noteArg, the velocity it began
                                                           // at (0 = no note), the last one sent
    float laneFrom_ = 0;
    int downFirstStep_ = 0, downLength_ = 0;
    float rollDownX_ = 0, rollDownY_ = 0;
    float zoomRowH_ = PianoRollModel::kDefaultRowH, zoomY_ = 0, zoomAnchor_ = 60;
    mutable double lastTapMs_ = -10000; // ROLL: the last note tap (a second one removes the note)
    int lastTapStep_ = -1, lastTapSlot_ = -1;
    int focus_ = 0;             // TRIGGER TYPE has the focus on entry (mockup)
    int pressed_ = -1;
    mutable std::uint32_t pressedStepKeys_ = 0;
    mutable int touchStep_ = 0;
    double touchAtMs_ = 0;
    mutable bool heldByTouch_ = false;
    mutable std::size_t drawnSliceCount_ = 0;
    mutable bool drewSliceRow_ = false;
    mutable BarButtons drawnBars_ {};
    mutable std::array<std::array<char, 24>, kTargetColumns> columnText_ {};
    mutable std::array<char, 24> loopText_ {};
    mutable std::array<char, 16> rollLenText_ {}, rollNoteText_ {}; // ROLL: LENGTH / NOTE value texts
    mutable std::optional<RollNote> stripNote_; // … and the note they show (selectedNote)
    mutable bool stripNoteRead_ = false;
};

std::unique_ptr<Widget> makeSequenceBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SequenceBody>(a);
}
} // namespace

void registerSequence(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("StepGrid", &makeSequenceBody);
    screens.add(ScreenSpec {.id = "track.sequence",
                            .title = "SEQUENCE",
                            .parent = "track.menu",
                            .body = BodyTemplate::Grid,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "StepGrid",
                            .strip = kStepStrip});
}
} // namespace gui::screens
