// SEQUENCE (07-ui-design/screens/sequence.md; UI-245…249, UI-345, UID-750…761; v1 ui/screens/sequence). Template
// grid, context bar trackContext, no rail: StepGrid + StepRuler of the selected track's shown bar, then TRIGGER TYPE
// (seq.triggerType), BAR, CLEAR TRIGGERS, QUANTIZE and RANDOMIZE SLICES when the bar has sequenced slices;
// knob strip OFF SET · RETRIGGER CNT · RETRIGGER SPD | SHIFT · SHIFT AREA · TRANSPOSE (separator after column 3).
// With SHIFT held, columns 2 and 3 set CONDITION and PROBABILITY. A held step or selected targets get their
// own locks. With neither selected, the knobs edit the track defaults.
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
//     steps of the bar when none) without asking, with a toast (UID-758); in ROLL it opens the QUANTIZE dialog
//     (grid · swing · APPLY: command `seq.quantizeNotes`).
//   - POLYMETER (ported from tristantinus's SP-16 APP): SHIFT held shows RESET · RATE · LENGTH on columns 4–6, the
//     pattern's RESET and the selected track's RATE and loop length (commands `seq.reset`, `seq.rate`, `seq.loop`);
//     the steps outside the track's loop are dimmed and the playhead walks the track's own loop.
//   - GENERATE (model/Generative.h): the STEP | GENERATE mode switcher inside the panel, or a tap on the strip tab,
//     opens the dedicated GENERATE screen (track.generate). When GENERATE is active on the track, the grid shows the
//     rhythm that will play and the status line shows the active Euclidean / Wogglebug patch.
//   - ROLL (note tracks only: MIDI / AS-1 / PLUGIN): the STEP | ROLL | GENERATE switcher shows the piano roll instead
//     of the grid (PianoRoll.h): the pattern or one bar of stored triggers and chords. A tap
//     selects a note (an empty tap adds the step's note at that pitch), a double-tap removes it, a drag pans the
//     pitches, a drag on the keys' strip zooms them, a tap there refits them. The SELECTOR push removes the selected
//     note; the step keys select the notes of their bar's steps. SHIFT moves the selected note a step per detent
//     (fine: its micro timing; no selection: the whole pattern, as in STEP mode), LENGTH its gate, NOTE its pitch;
//     AREA moves the pads by four degrees. Columns 2 and 3 edit retriggers. A tap on the velocity lane opens AUTOMATION. Touch holds the step only
//     in STEP mode. A recorded note's bar grows to the playhead while its pad or key is held, then takes the held
//     length on release. QUANTIZE opens the dialog (grid and swing), applying to the selected note's step, the
//     targets, else all played bars. The roll shows the stored triggers; GENERATE paints the grid only.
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
#include "params/Params.h"
#include "params/Display.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>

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
constexpr int kPressZoomOut = 5, kPressFit = 6, kPressZoomIn = 7;
constexpr std::string_view kRanges[] = {"ALL", "1 BAR"};
constexpr RectF kRollSwitch{880, 456, 384, 56}; // STEP | ROLL | GENERATE (a segment as wide as the STEP switch's)
// The roll follows the OpenSP encoders. STEP retains the polymeter controls.
namespace sc = params::display::scales;
constexpr ColumnSpec kAreaColumn {.label = "AREA", .kind = ColumnSpec::Kind::Integer,
                                  .minValue = -sc::kMaxMidiAreaDegree, .maxValue = sc::kMaxMidiAreaDegree,
                                  .bipolar = true, .coarseStep = sc::kMidiAreaStep, .fineStep = sc::kMidiAreaStep};
constexpr ColumnSpec kRollVelocity {.label = "VELOCITY", .kind = ColumnSpec::Kind::Integer,
                                    .minValue = 1, .maxValue = 127, .coarseStep = 1, .fineStep = 1};
const StripSpec kRollStrip {"SEQUENCE",
                            {"midi.scale.degreeOffset", "seq.retriggerCount", "seq.retriggerSpeed", "seq.shift", "seq.shiftArea",
                             "seq.transpose"},
                            1u << 3,
                            {"midi.scale.degreeOffset", "seq.condition", "seq.probability", "seq.shift", "seq.shiftArea",
                             "seq.transpose"},
                            "SEQUENCE SHIFT", 0x39};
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

int formatShift(const void*, float, char* buf, int n) noexcept // a relative control: each detent rotates one step
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "\xE2\x80\xB9 \xE2\x80\xBA");
}
// Column 4: v1's seq.shift (relative; no model value behind it).
const ColumnSpec kShiftColumn = [] {
    ColumnSpec c;
    c.label = "SHIFT";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1000;
    c.maxValue = 1000;
    c.format = &formatShift;
    return c;
}();

// POLYMETER's SHIFT columns (screen-owned: the values live in the pattern, which has no parameter scope).
constexpr const char* kResetNames[] = {"FREE", "PATTERN", "1 BAR", "2 BARS", "4 BARS", "8 BARS", "16 BARS"};
constexpr const char* kRateNames[] = {"1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4"};
constexpr int kResets = 7, kRates = 6;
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
    draw::controlFace(dl, p, r, p.surface2, tk::radiusS, false);
    const int segs = threeWay ? 3 : 2;
    const float w = r.w / static_cast<float>(segs);
    const auto seg = [&](int i) { return RectF {r.x + w * i + 3, r.y + 3, w - 6, r.h - 6}; };
    const auto label = [&](int i, std::string_view text, bool lit, std::uint32_t ink) {
        if (lit)
            dl.fill(seg(i), p.accent, tk::radiusXs);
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
    explicit SequenceBody(const BodyArgs& a) noexcept : host_(a.host)
    {
        if (host_ == nullptr)
            return;
        auto& st = host_->state();
        if (st.sequenceEntry != UiState::SequenceEntry::Automatic)
        {
            rollTrack_ = st.trackScope();
            rollMode_ = drumRollMode_ = st.sequenceEntry == UiState::SequenceEntry::Roll;
            st.sequenceEntry = UiState::SequenceEntry::Automatic;
        }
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
        SegmentedModel page {items, bar() - bank, disabled, follow ? "BAR / FOLLOW" : "BAR", 0, focus_ == 1};
        Segmented::draw(dl, ctx, row.bar, page);
        Button::draw(dl, ctx, row.clear, {"CLEAR", ButtonStyle::Plain, false, pressed_ == 2, focus_ == 2, host_ && host_->state().shift ? "ALL BARS" : "TRIGGERS"});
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
            if (rollArmed() && (selValid_ || (focus_ == 3 && e.value > 0)))
            {
                const auto& v = view();
                const int next = selectedIndex(v) + e.value;
                if (next < 0)
                {
                    clearRollSelection();
                    focus_ = 3;
                    return true;
                }
                if (next < static_cast<int>(v.notes.size()))
                {
                    const auto& n = v.notes[static_cast<std::size_t>(next)];
                    if (oneBar_ && n.step / kStepsPerBar != bar())
                        oneBar_ = false;
                    selectNote(n.step, n.slot);
                    return true;
                }
                clearRollSelection();
            }
            const int last = (canRandomizeSlices() ? 5 : 4) - (host_->state().shift ? 1 : 0);
            focus_ = std::clamp(focus_ + e.value, 0, last);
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
        // ROLL binds its own strip (the same keys): the source flip rebinds LENGTH / NOTE in and out.
        return rollArmed() ? &kRollStrip : nullptr;
    }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        // ROLL: SHIFT AREA's place is the note's gate, TRANSPOSE's its pitch (no view reads: the last frame's flag).
        if (key == "midi.scale.degreeOffset" && rollArmed())
            return &kAreaColumn;
        if (key == "seq.retriggerCount" && rollArmed() && selValid_ && selSlot_ >= base::kMidiNotesPerStep)
            return &kRollVelocity;
        if (key == "seq.shiftArea" && rollArmed())
            return &kRollLengthColumn;
        if (key == "seq.transpose" && rollArmed())
            return &kRollNoteColumn;
        return key == "seq.shift"        ? &kShiftColumn
               : key == "seq.reset"      ? &kResetColumn
               : key == "seq.rate"       ? &kRateColumn
               : key == "seq.loopLength" ? (strip_.maxBars > kBarsPerBank ? &kLoopColumn : &kStockLoopColumn)
                                         : nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (rollArmed() && column == 0 && host_)
        {
            c.value = static_cast<float>(area());
            return;
        }
        if (c.spec == &kRollVelocity)
        {
            for (const auto& note : view().notes)
                if (note.slot == selSlot_)
                    c.value = static_cast<float>(note.velocity);
            return;
        }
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
        return column == kColShift && &spec == &kShiftColumn ? 0 : -1; // SHIFT moves the steps one place per detent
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
        if (c.spec != &kResetColumn && c.spec != &kRateColumn && ! isLoopColumn(c.spec))
            return false;
        const auto& v = strip_;
        if (c.spec == &kResetColumn)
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
        if (host_ == nullptr || (&spec != &kResetColumn && &spec != &kRateColumn && ! isLoopColumn(&spec)))
            return false;
        const auto& v = strip_;
        const int track = host_->state().selectedTrack - 1;
        if (&spec == &kResetColumn)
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
        m.liveNotes = v.liveNotes;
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
        for (const auto& n : v.liveNotes)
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

    int selectedIndex(const SequenceView& v) const noexcept
    {
        if (! selValid_)
            return -1;
        for (std::size_t i = 0; i < v.notes.size(); ++i)
            if (v.notes[i].step == selStep_ && v.notes[i].slot == selSlot_)
                return static_cast<int>(i);
        return -1;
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

    // The strip's selected note, null without one: its columns share one read of the pattern (contextualStrip).
    const RollNote* selectedNote() const
    {
        if (! selValid_)
            return nullptr;
        if (! stripNoteRead_)
        {
            const auto& v = view();
            const int idx = selectedIndex(v);
            stripNote_ = idx >= 0 ? std::optional(v.notes[static_cast<std::size_t>(idx)]) : std::nullopt;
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

    // The commands' address of a chord's note: the step and its slot, −1 = every note of the step.
    static constexpr int noteArg(int step, int slot) noexcept { return step | ((slot + 1) << 8); }

    bool rollColumn(ParamColumnModel& c) const
    {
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

    int page() const
    {
        return static_cast<int>(std::lround(trackParam(*host_, "midi.scale.area", host_->state().selectedTrack)));
    }
    int area() const
    {
        return sc::midiFirstPadDegree(page(), static_cast<int>(std::lround(
            trackParam(*host_, "midi.scale.degreeOffset", host_->state().selectedTrack))));
    }
    bool rollTurn(int column, const ColumnSpec& spec, int detents, bool fine)
    {
        if (host_ == nullptr || ! rollArmed())
            return false;
        if (column == 0)
        {
            if (fine)
                host_->command({"seq.shift", host_->state().selectedTrack - 1, -1, detents});
            else
            {
                const auto scope = host_->state().trackScope();
                auto& values = host_->values();
                const int next = std::clamp(area() + detents * sc::kMidiAreaStep, sc::kMinMidiAreaDegree, sc::kMaxMidiAreaDegree);
                values.set("midi.scale.degreeOffset", scope, static_cast<float>(next - page() * sc::kPads));
            }
            return true;
        }
        if (&spec == &kRollVelocity)
        {
            const auto& v = view();
            const auto idx = selectedIndex(v);
            if (idx >= 0)
                host_->command({"seq.eventVelocity", host_->state().selectedTrack - 1, selSlot_,
                                v.notes[static_cast<std::size_t>(idx)].velocity + detents});
            return true;
        }
        if (&spec == &kRollLengthColumn)
        {
            const float step = fine ? spec.fineStep : spec.coarseStep;
            const float v = spec.clamp(rollLength() + static_cast<float>(detents) * step);
            if (selValid_ && selSlot_ >= base::kMidiNotesPerStep)
                host_->command({"seq.eventLength", host_->state().selectedTrack - 1, selSlot_, static_cast<int>(std::lround(v * 120.f))});
            else if (selValid_)
                host_->command({"seq.rollLength", host_->state().selectedTrack - 1, noteArg(selStep_, selSlot_),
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
        if (column == kColShift) // SHIFT (the SHIFT page's RESET takes the loopTurn path above)
        {
            rollShiftTurn(detents, fine);
            return true;
        }
        return false;
    }

    void rollNoteTurn(int detents)
    {
        if (! selValid_)
            return;
        const auto& v = view();
        const int idx = selectedIndex(v);
        if (idx < 0)
        {
            clearRollSelection();
            return;
        }
        const auto note = v.notes[static_cast<std::size_t>(idx)];
        const auto scope = host_->state().trackScope();
        revealPitch_ = true;
        if (note.slot >= base::kMidiNotesPerStep)
        {
            host_->command({"seq.eventPitch", host_->state().selectedTrack - 1, note.slot, note.note + detents});
            return;
        }
        int pitch = std::clamp(static_cast<int>(note.note) + detents, 0, note.slot == 0 ? 119 : 127);
        const auto taken = [&](int p) {
            return std::any_of(v.notes.begin(), v.notes.end(), [&](const auto& other) {
                return other.step == note.step && other.slot != note.slot && other.note == p;
            });
        };
        while (taken(pitch))
        {
            pitch += detents > 0 ? 1 : -1;
            if (pitch < 0 || pitch > (note.slot == 0 ? 119 : 127))
                return;
        }
        if (note.slot == 0)
        {
            // Chord voices are intervals from the root. Rebase them to preserve their audible pitches.
            std::array<ParamSource::LockEdit, base::kMidiNotesPerStep> edits {};
            std::size_t count = 0;
            edits[count++] = {"midi.note", note.step + 1, static_cast<float>(pitch)};
            for (const auto& other : v.notes)
                if (other.step == note.step && other.slot > 0 && count < edits.size())
                    edits[count++] = {kNoteLockKeys[static_cast<std::size_t>(other.slot)], note.step + 1,
                                      static_cast<float>(other.note - pitch)};
            host_->values().setLocks(scope, {edits.data(), count});
            return;
        }
        float root = 0;
        if (! host_->values().lockOf("midi.note", scope, note.step + 1, root))
            root = trackParam(*host_, "midi.note", host_->state().selectedTrack, 60);
        int offset = pitch - static_cast<int>(std::lround(root));
        if (offset == 0) // a chord member at the root would read as OFF: step past it
        {
            pitch = std::clamp(pitch + (detents >= 0 ? 1 : -1), 0, 127);
            offset = pitch - static_cast<int>(std::lround(root));
            if (offset == 0)
                return;
        }
        if (offset < -127 || offset > 127)
            return;
        host_->values().setLock(kNoteLockKeys[static_cast<std::size_t>(note.slot)], scope, note.step + 1,
                                static_cast<float>(offset));
    }

    void rollShiftTurn(int detents, bool fine) // the selected note in time (no selection: the whole pattern)
    {
        const int track = host_->state().selectedTrack - 1;
        if (! selValid_)
        {
            host_->command({fine ? "seq.transposeNotes" : "seq.shift", track, -1, detents});
            return;
        }
        const auto& v = view();
        const int idx = selectedIndex(v);
        if (idx < 0)
        {
            clearRollSelection();
            return;
        }
        const auto note = v.notes[static_cast<std::size_t>(idx)];
        const auto scope = host_->state().trackScope();
        if (note.slot >= base::kMidiNotesPerStep)
        {
            const int start = std::clamp(note.start + detents * (fine ? 1 : 120), 0, v.length * 120 - 1);
            if (host_->command({"seq.eventStart", track, note.slot, start}))
                selectNote(std::min(v.length - 1, (start + 60) / 120), note.slot);
            return;
        }
        if (fine) // micro timing (±47 of 1/48 step)
        {
            float cur = 0;
            if (! host_->values().lockOf("seq.offset", scope, note.step + 1, cur))
                cur = static_cast<float>(v.cells[static_cast<std::size_t>(note.step)].offset48);
            host_->values().setLock("seq.offset", scope, note.step + 1,
                                    std::clamp(cur + 12.f * static_cast<float>(detents), -47.0f, 47.0f));
            return;
        }
        const int to = std::clamp(note.step + detents, 0, std::max(0, v.length - 1));
        if (to == note.step)
            return;
        if (v.programmed[static_cast<std::size_t>(to)])
        {
            host_->showToast("Step occupied");
            return;
        }
        if (! host_->command({"seq.rollMove", track, note.step, to}))
        {
            host_->showToast("Step occupied");
            return;
        }
        selectNote(to, note.slot);
        if (oneBar_ && to / kStepsPerBar != bar())
            selectBar(to / kStepsPerBar);
    }

    void rollDeleteNote(int step, int slot, int idx) // the note, then its neighbour (repeated pushes clear a run)
    {
        const auto& v = view();
        if (slot == 0)
        {
            int chord = 0;
            for (const auto& n : v.notes)
                chord += n.step == step ? 1 : 0;
            if (chord > 1)
            {
                host_->showToast("Clear the step to remove its root");
                return;
            }
        }
        int nextStep = -1, nextSlot = 0;
        if (idx >= 0 && idx < static_cast<int>(v.notes.size()))
        {
            const int next = idx + 1 < static_cast<int>(v.notes.size()) ? idx + 1 : idx - 1;
            if (next >= 0)
            {
                nextStep = v.notes[static_cast<std::size_t>(next)].step;
                nextSlot = v.notes[static_cast<std::size_t>(next)].slot;
            }
        }
        if (! host_->command({"seq.rollDelete", host_->state().selectedTrack - 1, step, slot}))
            return; // a stale view: the note is already gone
        if (nextStep >= 0)
            selectNote(nextStep, slot >= base::kMidiNotesPerStep && nextSlot > slot ? nextSlot - 1 : nextSlot);
        else
            clearRollSelection();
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
        const auto note = v.notes[static_cast<std::size_t>(idx)];
        rollDeleteNote(note.step, note.slot, idx);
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

    void stepKeyRoll(int n, bool down) // the step keys select the notes of their steps (a chord's in turn)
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
            selectNote(step, slots[0]);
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
        if (m.selected < 0 && rollDown_ && rollLane_ && rollMoved_ && laneChord())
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
        const auto name = PianoRoll::noteName(n.note);
        const auto style = fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::BodyStrong}, name, pitch.w - 6);
        dl.fill(pitch, p.accentWeak, tk::radiusS);
        dl.text(pitch.x + pitch.w / 2, CapMid {484}, Align::Centre, style, p.text1, name);
        const float x = pitch.right() + 10;
        place(x, n.step, n.velocity);
        char length[24];
        std::snprintf(length, sizeof length, "LEN %.2f", m.displayLength(n) / 120.0);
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

    // What a drag in the velocity lane sets: the chord of the nearest stem, or the selected note when the finger is at
    // its stem, on the VEL label or near no other stem. A selected note outside the shown bars is left alone.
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
        if (const int idx = selectedIndex(v); idx >= 0)
        {
            const auto& n = v.notes[static_cast<std::size_t>(idx)];
            const bool shown = m.stemShown(n) || (n.step >= m.firstStep && n.step < m.firstStep + m.lengthSteps);
            if (shown &&
                (target == nullptr || target->step == n.step || x < m.laneRect().x || away(n) <= kRollDragSlop))
            {
                target = &n;
                slot = n.slot;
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

    bool laneChord() const noexcept { return laneVelocity_ > 0 && laneTarget_ >> 8 == 0; } // it sets a whole chord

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
            if (selValid_ && laneChord())
                clearRollSelection();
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
        if (selValid_ && selStep_ == note.step && selSlot_ == note.slot)
            clearRollSelection();
        else
            selectNote(note.step, note.slot);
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
        if (view().noteTrack) // the roll: the QUANTIZE dialog (grid + swing + APPLY)
        {
            openQuantizePopup(*host_, host_->state().selectedTrack - 1, targets_.any() ? editBar() : -1, editSteps());
            return;
        }
        const auto& v = view();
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
    mutable PianoRollModel roll_ {};
    mutable bool rollUserView_ = false; // the pitch view is the user's (pan / zoom), not the fit
    mutable bool revealPitch_ = false; // bring the next step-key selection or NOTE edit into view once
    mutable bool oneBar_ = false;
    mutable int selStep_ = 0, selSlot_ = 0; // ROLL: the selected note (0-based step, chord slot)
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
                            .strip = {"SEQUENCE",
                                      {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed", "seq.shift",
                                       "seq.shiftArea", "seq.transpose"},
                                      1u << 3, // separator before column 4 (KnobStrip groupMask)
                                      {"seq.offset", "seq.condition", "seq.probability", "seq.reset", "seq.rate",
                                       "seq.loopLength"},
                                      "SEQUENCE SHIFT"}}); // SHIFT held: the step chance and the track's own loop
}
} // namespace gui::screens
