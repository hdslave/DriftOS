// Three ways to prepare a voicing, with the same audition, target and commit controls.
#include "gui/screens/miditrack/ChordView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"

#include <algorithm>
#include <array>
#include <cstdio>

namespace gui::screens
{
namespace
{
using Action = ChordAction;
constexpr StripSpec strip{"NOTE", {"chords.1", "chords.2", "chords.3", "chords.4", "chords.5", "chords.6"}};
constexpr RectF played{16, 214, 620, 74}, result{644, 214, 620, 74};
constexpr std::array<int, 12> white{0, -1, 1, -1, 2, 3, -1, 4, -1, 5, -1, 6};
constexpr std::array noteNames{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

RectF keyRect(int semitone)
{
    const int pitch = semitone % 12;
    const float left = 108 + 532.0f * static_cast<float>(semitone / 12);
    if (white[pitch] >= 0)
        return {left + 76.0f * static_cast<float>(white[pitch]), 298, 73, 192};
    return {left + 76.0f * static_cast<float>(white[pitch - 1] + 1) - 25, 298, 48, 112};
}

struct Hit
{
    RectF rect;
    Action action;
    int value;
    std::string_view text;
    bool selected = false, disabled = false;
};

template <class Add> void buttons(const ChordView& v, Add add)
{
    add(Hit{{16, 152, 210, 54}, Action::Mode, 0, "ONE NOTE", ! v.more && v.mode == 0});
    add(Hit{{234, 152, 234, 54}, Action::Mode, 1, "BUILD CHORD", ! v.more && v.mode == 1});
    add(Hit{{476, 152, 226, 54}, Action::Mode, 2, "CHORD PADS", ! v.more && v.mode == 2});
    add(Hit{{710, 152, 178, 54}, Action::More, 0, v.more ? "DONE" : "MORE", v.more});
    add(Hit{{896, 152, 172, 54}, Action::Undo, 0, "UNDO"});
    add(Hit{{1076, 152, 188, 54}, Action::Play, 0, v.activeStep >= 0 ? "STOP" : "PLAY"});
    if (v.more)
    {
        add(Hit{{16, 298, 412, 58}, Action::Default, 0, "SET TRACK DEFAULT", false, ! v.canWrite});
        add(Hit{{436, 298, 410, 58}, Action::Copy, 0, "COPY NOTES"});
        add(Hit{{854, 298, 410, 58}, Action::Paste, 0, "PASTE NOTES"});
        add(Hit{{16, 364, 412, 58}, Action::TransposeKeys, 0, "TRANSPOSE ON KEYS", v.transposeKeys});
        add(Hit{{436, 364, 410, 58}, Action::Root, 0, "AUTO ROOT", v.root == "Auto"});
        add(Hit{{854, 364, 410, 58}, Action::Numbers, 0, v.numbers ? "SHOW NAMES" : "SHOW MIDI"});
        add(Hit{{16, 430, 412, 60}, Action::Clear, 0, "CLEAR STEP", false, ! v.occupied()});
        add(Hit{{436, 430, 410, 60}, Action::Reset, 0, "RESET KNOBS"});
        add(Hit{{854, 430, v.mono ? 252.0f : 410.0f, 60}, Action::AutoBuild, 0,
                v.autoBuild ? "AUTO BUILD ON" : "AUTO BUILD OFF", v.autoBuild});
        if (v.mono)
            add(Hit{{1114, 430, 150, 60}, Action::Mono, 0, v.policy, true});
    }
    else if (v.mode == 2)
    {
        for (int i = 0; i < base::kPads; ++i)
            add(Hit{{16 + 230.0f * static_cast<float>(i % 4), 298 + 49.0f * static_cast<float>(3 - i / 4), 224, 45},
                    Action::Pad,
                    i,
                    v.pads[i],
                    v.selectedPad == i});
        add(Hit{{940, 298, 324, 45}, Action::Bank, 0, v.bank});
        add(Hit{{940, 347, 324, 45}, Action::Keep, 0, "KEEP"});
        add(Hit{{940, 396, 324, 45}, Action::Overlay, 0, v.kept ? "KEPT 9-16" : "ALL 16", v.kept});
        add(Hit{{940, 445, 324, 45}, Action::Reset, 0, "ORIGINAL"});
    }
    else
    {
        add(Hit{{16, 298, 84, 92}, Action::Octave, -1, "OCT -", false, v.octave == 0});
        add(Hit{{1180, 298, 84, 92}, Action::Octave, 1, "OCT +", false, v.octave == 9});
        add(Hit{{16, 398, 84, 92}, Action::Reset, 0, "RESET"});
        add(Hit{{1180, 398, 84, 92}, Action::Numbers, 0, "MIDI", v.numbers});
    }
    add(Hit{{16, 570, 118, 62}, Action::Bar, -1, "< BAR", false, v.bar == 0});
    add(Hit{{142, 570, 118, 62}, Action::Bar, 1, "BAR >", false, (v.bar + 1) * base::kStepsPerBar >= v.length});
    add(Hit{{268, 570, 238, 62}, Action::Result, 0, v.transposeKeys ? "SHAPE" : "AUDITION"});
    add(Hit{{514, 570, 750, 62}, Action::Write, 0, v.write, true, ! v.canWrite});
}

RectF stepRect(int i)
{
    return {16 + 78.0f * static_cast<float>(i), 500, 74, 60};
}

class EditorBody final : public Widget, public StripOwner
{
public:
    explicit EditorBody(const BodyArgs& a) : host_(a.host) {}
    RectF bounds() const noexcept override { return {16, layout::contentTop, 1248, layout::contentH}; }
    const ChordView* state() const { return host_ ? host_->viewAs<ChordView>("chords") : nullptr; }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        const auto it = std::find(strip.columns.begin(), strip.columns.end(), key);
        if (it == strip.columns.end())
            return nullptr;
        const auto i = static_cast<std::size_t>(it - strip.columns.begin());
        auto& spec = columns_[i];
        spec.kind = ColumnSpec::Kind::Integer;
        spec.minValue = -128;
        spec.maxValue = 128;
        if (const auto* v = state())
            spec.label = v->labels[i];
        return &spec;
    }
    void stripColumn(int i, ParamColumnModel& column) const override
    {
        if (const auto* v = state())
        {
            columns_[i].label = v->labels[i];
            column.spec = &columns_[i];
            column.stepped = true;
            column.valueText = v->values[i];
        }
    }
    bool stripTurn(int i, const ColumnSpec&, int detents, bool) override { return act(Action::Turn, i, detents); }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto* v = state();
        if (! v)
            return;
        drawnStep_ = v->activeStep;
        drawnCursor_ = v->step;
        const auto& p = ctx.palette;
        buttons(*v,
                [&](Hit hit)
                {
                    Button::draw(dl, ctx, hit.rect,
                                 {hit.text, hit.selected ? ButtonStyle::Primary : ButtonStyle::Plain, hit.disabled});
                });
        const auto compare = [&](RectF r, std::string_view label, std::string_view notes, std::uint32_t colour)
        {
            dl.fill(r, p.surface2, 6);
            dl.fill({r.x, r.y + 4, 6, r.h - 8}, colour, 2);
            dl.text(r.x + 22, CapMid{r.y + 22}, Align::Left, TextStyleId::BodyStrong, colour, label, 0,
                    {r.x, r.right()});
            dl.text(r.x + 22, CapMid{r.y + 54}, Align::Left, TextStyleId::Body, p.text1, notes, 0, {r.x, r.right()});
        };
        compare(played, v->played, v->sourceNotes, p.warn);
        compare(result, v->result, v->resultNotes, v->canWrite ? p.play : p.rec);
        if (! v->more && v->mode != 2)
            for (int layer = 0; layer < 2; ++layer)
                for (int i = 0; i < 24; ++i)
                {
                    const bool black = white[i % 12] < 0;
                    if (black != (layer == 1))
                        continue;
                    const auto r = keyRect(i);
                    const int key = v->octave * 12 + i;
                    if (key > 127)
                    {
                        dl.fill(r, p.surface1, 4);
                        continue;
                    }
                    const auto fill = v->input[key] ? p.warn : black ? p.surface3 : p.text1;
                    dl.fill(r, fill, 4);
                    if (v->output[key])
                    {
                        dl.fill({r.x + 4, r.bottom() - 15, r.w - 8, 11}, p.bg, 3);
                        dl.fill({r.x + 6, r.bottom() - 13, r.w - 12, 7}, p.play, 2);
                    }
                    if (! black || v->input[key] || v->output[key])
                    {
                        char text[12];
                        if (v->numbers)
                            std::snprintf(text, sizeof text, "%d", key);
                        else
                            std::snprintf(text, sizeof text, "%s%d", noteNames[i % 12], key / 12);
                        dl.text(r.x + r.w / 2, CapMid{r.bottom() - 32}, Align::Centre, TextStyleId::Caption,
                                black && ! v->input[key] ? p.text1 : p.bg, text);
                    }
                }
        for (int i = 0; i < base::kStepsPerBar; ++i)
        {
            const int step = v->bar * base::kStepsPerBar + i;
            const auto r = stepRect(i);
            dl.fill(r, step >= v->length ? p.surface1 : v->steps[i].empty() ? p.surface2 : p.surface3, 5);
            if (step == v->step || step == v->activeStep)
                dl.stroke(r, step == v->step ? p.warn : p.play, 3, 5);
            char text[12];
            std::snprintf(text, sizeof text, "%02d", step + 1);
            dl.text(r.x + 37, CapMid{r.y + 17}, Align::Centre, TextStyleId::Caption,
                    step >= v->length ? p.text3 : p.text1, text);
            dl.text(r.x + 37, CapMid{r.y + 42}, Align::Centre, TextStyleId::Caption, p.play, v->steps[i], 0,
                    {r.x + 2, r.right() - 2});
        }
    }

    bool dirty(double) const override
    {
        const auto* v = state();
        return v && (v->activeStep != drawnStep_ || v->step != drawnCursor_);
    }
    bool handle(const hal::ControlEvent& event, UiContext&) override
    {
        const auto* v = state();
        if (! v)
            return false;
        if (hal::isStep(event.control) && event.kind == hal::ControlEvent::Kind::Press)
            return act(Action::Step, v->bar * base::kStepsPerBar + hal::indexOf(event.control) - 1);
        if ((v->padLock || (v->mode == 2 && ! v->more)) && hal::isPad(event.control))
        {
            const int pad = hal::indexOf(event.control) - 1;
            if (event.kind == hal::ControlEvent::Kind::Press || event.kind == hal::ControlEvent::Kind::Release)
                return host_->command({"chords.pad", pad, event.source,
                                       event.kind == hal::ControlEvent::Kind::Release ? 0
                                       : event.value > 0 ? event.value : 100});
        }
        if (touch::isTouch(event) && event.value == touch::kUp)
            return act(Action::Release, -1);
        if (event.control == hal::Control::Selector && event.kind == hal::ControlEvent::Kind::Turn)
            return act(Action::Step, std::clamp(v->step + event.value, 0, v->length - 1));
        if (! touch::isTouch(event) || event.value != touch::kDown)
            return false;
        const float x = touch::x(event), y = touch::y(event);
        if (contains(played, x, y))
            return act(Action::Played);
        if (contains(result, x, y))
            return act(Action::Result);
        if (! v->more && v->mode != 2)
            for (int layer = 1; layer >= 0; --layer)
                for (int i = 0; i < 24; ++i)
                    if ((white[i % 12] < 0) == (layer == 1) && contains(keyRect(i), x, y))
                        return act(Action::Key, v->octave * 12 + i);
        for (int i = 0; i < base::kStepsPerBar; ++i)
            if (contains(stepRect(i), x, y))
                return act(Action::Step, v->bar * base::kStepsPerBar + i);
        Hit chosen{{}, Action::Close, 0, {}};
        buttons(*v,
                [&](Hit hit)
                {
                    if (! hit.disabled && contains(hit.rect, x, y))
                        chosen = hit;
                });
        return chosen.action != Action::Close && act(chosen.action, chosen.value);
    }

private:
    bool act(Action a, int n = 0, int by = 0)
    {
        return host_ && host_->command({"chords.edit", static_cast<int>(a), n, by});
    }
    ScreenHost* host_;
    mutable int drawnStep_ = -1, drawnCursor_ = -1;
    mutable std::array<ColumnSpec, base::kKnobs> columns_{};
};
std::unique_ptr<Widget> makeChords(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<EditorBody>(a);
}
} // namespace

void registerChords(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ChordEditor", &makeChords);
    screens.add(ScreenSpec{.id = "track.chords",
                           .title = "CHORD MODE",
                           .parent = "track.menu",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "ChordEditor",
                           .strip = strip});
}
} // namespace gui::screens
