// MIDI track screens (07-ui-design/screens/midi-track.md, UID-800…811; 03-ui/screens.md MIDI NOTE / CC1 / CC2;
// MID-040…050; v1 ui/screens/miditrack). Screen ids `track.note`, `track.cc1`, `track.cc2` over the midi.*
// parameters. The NOTE strip follows the selected track, with no chord columns for an AS-1.
//   - MIDI NOTE: the PianoKeyboard (two octaves in bands, the overview C0–B9 with the shown window framed, ‹ ›); NOTE
//     in the track colour, NOTE2–8 at 60 % with their index. Knobs NOTE, VELOCITY, LENGTH, NOTE2, NOTE3, NOTE4 —
//     NOTE2–8 are semitones from NOTE (`+7`; −127 ~ OFF ~ +127, the manual's MIDI NOTE settings), so a new NOTE
//     moves the chord. Rotary: the window by octaves; a tap on a key sets NOTE, SHIFT + tap puts the key on the
//     first free chord note (NOTE2–8). With step keys held the keyboard shows the last one's notes and a key goes to
//     the held steps as their own (a lock); the track's notes stay. A TORAIZ AS-1 track has no chord (manual p.41):
//     knobs 4–6 blank, no chord keys, SHIFT + tap does nothing.
//   - MIDI CC1 / CC2: six CcCards (CC1: Pitch Bend, After Touch, CC #7, #1, #2, #10 — numbers 3–6 programmable; CC2:
//     #71…#76) with ACTIVE toggles; knobs = the six values (an inactive card's column `text-3`, still editable).
//     Rotary: the card focus; push toggles ACTIVE; SHIFT + push (or a second tap) opens the CC NUMBER list (the popup
//     over the card's number parameter, e.g. `midi.cc1.p3.cc`; miditrack/Commands.md); SHIFT + turn on a column steps that card's CC
//     number.
//     On a PLUGIN track knob 2 is the same VELOCITY switch as on HOME and TRACK SETTING.
// The popups SELECT CH, BANK SELECT and PROG CHANGE that TRACK MENU's MIDI cards open belong to the popup stack.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/miditrack/CcPicker.h"
#include "gui/screens/miditrack/MidiXy.h"
#include "gui/screens/miditrack/MidiCcStrip.h"
#include "gui/screens/miditrack/SynthPresetView.h"
#include "gui/widgets/TrackTile.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/CcCard.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/PianoKeyboard.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kCards = base::kKnobs;
constexpr int kPlugin = 4; // trackMode: PLUGIN
constexpr int kChordNotes = base::kMidiNotesPerStep;

constexpr StripSpec kNoteStrip {"NOTE",
                                {"midi.note", "midi.velocity", "midi.length", "midi.note2", "midi.note3", "midi.note4"}};
constexpr StripSpec kAs1NoteStrip {"NOTE", {"midi.note", "midi.velocity", "midi.length", "", "", ""}};
constexpr StripSpec kPluginNoteStrip {
    "NOTE", {"midi.note", "env.velocitySensitive", "midi.length", "midi.note2", "midi.note3", "midi.note4"}};
constexpr std::array<std::string_view, kChordNotes> kNoteIds = {{"midi.note", "midi.note2", "midi.note3", "midi.note4",
    "midi.note5", "midi.note6", "midi.note7", "midi.note8"}};

// The value of a track parameter of the selected track, `fallback` while the ParamSource does not know it.
float value(ScreenHost& h, std::string_view id, float fallback)
{
    return trackParam(h, id, h.state().selectedTrack, fallback);
}
void setValue(ScreenHost& h, std::string_view id, float v)
{
    setTrackParam(h, id, h.state().selectedTrack, v);
}

// ---- MIDI NOTE ------------------------------------------------------------------------------------------------------
constexpr RectF kChordButton {16, 596, 320, 36};
class MidiNoteBody final : public Widget, public StripOwner, public LeaveGuard
{
public:
    explicit MidiNoteBody(const BodyArgs& a) : host_(a.host) {}
    ~MidiNoteBody() override { releaseKey(); }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }
    bool mayLeave(std::string_view) override
    {
        releaseKey();
        draggingOverview_ = false;
        return true;
    }

    PianoKeyboardModel model() const
    {
        const int step = stepsHaveNotes() ? host_->state().heldPatternStep() : 0;
        auto m = notesOf(step);
        const int octave = m.notes[0] / 12; // C0 = 0
        const auto scope = host_->state().trackScope();
        const bool changedTrack = scope != noteScope_;
        const bool letGo = std::exchange(noteStep_, step) != 0 && step == 0; // the window stays where the keys were
        if (window_ < 0 || changedTrack ||
            (m.notes[0] != lastNote_ && ! letGo && (octave < window_ || octave > window_ + 1)))
            window_ = std::clamp(octave - 1, 0, PianoKeyboard::kLastWindow);
        noteScope_ = scope;
        lastNote_ = m.notes[0];
        m.firstOctave = window_;
        m.focusedNote = m.notes[0];
        m.colour = padInk(*host_, host_->state().selectedTrack);
        return m;
    }
    const StripSpec* contextualStrip() const override
    {
        if (host_ == nullptr)
            return nullptr;
        const int mode = trackMode(*host_, host_->state().selectedTrack);
        if (mode == kPlugin)
            return &kPluginNoteStrip;
        return usesAs1(*host_) ? &kAs1NoteStrip : &kNoteStrip;
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ != nullptr)
        {
            PianoKeyboard::draw(dl, ctx, model());
            Button::draw(dl, ctx, kChordButton, {"CHORD MODE", ButtonStyle::Primary});
        }
    }
    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            (void) model();
            window_ = std::clamp(window_ + e.value, 0, PianoKeyboard::kLastWindow);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
            return true;
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            const bool handled = keyHeld_ || draggingOverview_;
            releaseKey();
            draggingOverview_ = false;
            return handled;
        }
        if (e.value == touch::kDrag)
        {
            if (! draggingOverview_ || overviewScope_ != host_->state().trackScope())
                return false;
            const int travel = static_cast<int>(std::lround((x - overviewX_) / PianoKeyboard::kOverviewOctave));
            window_ = std::clamp(overviewStart_ + travel, 0, PianoKeyboard::kLastWindow);
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        releaseKey();
        draggingOverview_ = false;
        if (contains(kChordButton, x, y))
            return host_->open("track.chords");
        const auto m = model();
        if (contains(PianoKeyboard::kOverview, x, y))
        {
            const float octaveAt = (x - PianoKeyboard::kOverview.x) / PianoKeyboard::kOverviewOctave;
            if (octaveAt < static_cast<float>(window_) || octaveAt >= static_cast<float>(window_ + 2))
                window_ = std::clamp(static_cast<int>(std::lround(octaveAt - 1.0f)), 0, PianoKeyboard::kLastWindow);
            overviewX_ = x;
            overviewStart_ = window_;
            overviewScope_ = noteScope_;
            draggingOverview_ = true;
            return true;
        }
        const int note = PianoKeyboard::noteAt(m, x, y);
        if (note < 0)
            return false;
        setKey(note, host_->state().shift);
        const int velocity = static_cast<int>(std::lround(value(*host_, "midi.velocity", 100.0f)));
        keyHeld_ = host_->command({"note.audition", host_->state().trackScope(), note, velocity > 0 ? velocity : 100});
        return true;
    }

private:
    void releaseKey()
    {
        if (keyHeld_)
            host_->command({"note.audition"});
        keyHeld_ = false;
    }

    bool as1() const
    {
        return usesAs1(*host_);
    }
    // The page stays open when a track of another type is selected. There a step's note is no pitch: a DECK track's
    // recalls a hot cue.
    bool stepsHaveNotes() const
    {
        const int mode = trackMode(*host_, host_->state().selectedTrack);
        return mode == kPlugin || mode == kExternalMidi;
    }
    // The notes of a pattern step (from 1; its own before the track's) or, with 0, of the track. NOTE2–8 are offsets
    // from NOTE (0 = OFF). An AS-1 track plays no chord: NOTE alone.
    PianoKeyboardModel notesOf(int step) const
    {
        PianoKeyboardModel m;
        const auto scope = host_->state().trackScope();
        const auto own = [&](std::string_view id, float& v) {
            return step > 0 && host_->values().lockOf(id, scope, step, v);
        };
        float root = value(*host_, kNoteIds[0], 60.0f);
        m.locked = own(kNoteIds[0], root);
        m.notes[0] = static_cast<int>(std::lround(root));
        if (as1())
            return m;
        for (std::size_t k = 1; k < kNoteIds.size(); ++k)
        {
            float interval = value(*host_, kNoteIds[k], 0.0f);
            own(kNoteIds[k], interval);
            const int offset = static_cast<int>(std::lround(interval)), note = m.notes[0] + offset;
            if (offset != 0 && note >= 0 && note <= 127)
                m.notes[k] = note;
        }
        return m;
    }
    // A tapped key becomes NOTE, or with `chord` (SHIFT, UID-802) the first free chord note: the held steps' own, or
    // the track's while none is held. A held key past the pattern's end has no step to write on.
    void setKey(int note, bool chord)
    {
        const auto edit = [&](int step) -> ParamSource::LockEdit {
            if (! chord)
                return {kNoteIds[0], step, static_cast<float>(note)};
            const auto keys = notesOf(step).notes;
            const auto free = std::find(keys.begin() + 1, keys.end(), -1);
            if (note == keys[0] || as1() || free == keys.end())
                return {};
            return {kNoteIds[static_cast<std::size_t>(free - keys.begin())], step, static_cast<float>(note - keys[0])};
        };
        auto& state = host_->state();
        const auto steps = stepsHaveNotes() ? state.heldPatternSteps() : base::StepMask {};
        if (steps.none())
        {
            if (const auto e = edit(0); ! e.key.empty())
                setValue(*host_, e.key, e.value);
            return;
        }
        state.markStepKeysEdited(); // their release leaves the steps as they are
        if (state.heldStepsMoved()) // the pattern changed under the hold
        {
            host_->showToast("Release step to change target");
            return;
        }
        std::array<ParamSource::LockEdit, base::kStepsPerPattern> edits {};
        std::size_t count = 0;
        for (int s = 0; s < std::min(state.patternSteps, base::kStepsPerPattern); ++s)
            if (steps[s])
                if (const auto e = edit(s + 1); ! e.key.empty())
                    edits[count++] = e;
        if (count > 0)
            host_->values().setLocks(state.trackScope(), {edits.data(), count});
    }
    ScreenHost* host_;
    mutable int window_ = -1, lastNote_ = -1, noteStep_ = 0;
    mutable std::uint16_t noteScope_ = 0;
    std::uint16_t overviewScope_ = 0;
    bool keyHeld_ = false, draggingOverview_ = false;
    float overviewX_ = 0;
    int overviewStart_ = 0;
};

// ---- MIDI CC1 / CC2 -------------------------------------------------------------------------------------------------
class MidiCcBody final : public Widget, public StripOwner
{
public:
    MidiCcBody(const BodyArgs& a, int page) : host_(a.host), knobs_(host_), page_(page) {}
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        if (! bound_)
        {
            host_->bindStrip(&MidiCcStrip::page(page_));
            bound_ = true;
        }
        names_ = host_->viewAs<SynthCcNames>(kSynthCcNamesView);
        for (int i = 0; i < kCards; ++i)
        {
            CcCardModel m;
            m.index = i;
            m.cc = knobs_.number(page_, i);
            CcCard::nameOf(m.cc, m.name1, m.name2);
            if (extended())
            {
                const auto mode = static_cast<std::size_t>(knobs_.mode(page_, i));
                m.numberLabel = MidiCcStrip::kModes[mode];
                if (mode == 2)
                {
                    m.name1 = "Parameter";
                    m.name2 = {};
                }
            }
            if (names_ != nullptr)
            {
                const auto column = static_cast<std::size_t>(i);
                const auto name = (*names_)[static_cast<std::size_t>(page_ - 1)][column];
                if (! name.empty())
                {
                    auto& label = labels_[column];
                    label.format(name, ctx);
                    m.name1 = label.firstLine;
                    m.name2 = label.secondLine;
                }
            }
            if (m.cc < 0)
                m.cc = -1; // Pitch Bend / After Touch: no number
            m.active = knobs_.active(page_, i);
            m.focused = i == focus_;
            CcCard::draw(dl, ctx, m);
        }
    }
    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, 0, kCards - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (host_->state().shift)
                ccList(focus_);
            else
                knobs_.toggleActive(page_, focus_);
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        for (int i = 0; i < kCards; ++i)
        {
            if (contains(CcCard::card(i), x, y) &&
                host_->mapParameter(MidiCcStrip::page(page_).columns[static_cast<std::size_t>(i)],
                                    host_->state().trackScope()))
                return true;
            if (contains(CcCard::toggle(i), x, y))
            {
                knobs_.toggleActive(page_, i);
                return true;
            }
            if (contains(CcCard::card(i), x, y))
            {
                if (focus_ == i)
                    ccList(i); // the second tap: CC NUMBER (UID-806)
                focus_ = i;
                return true;
            }
        }
        return false;
    }

    void stripColumn(int index, ParamColumnModel& c) const override
    {
        knobs_.column(page_, index, c, names_);
    }
    bool stripTurn(int index, const ColumnSpec&, int detents, bool fine) override
    {
        return knobs_.turn(page_, index, detents, fine);
    }

private:
    struct CardLabel
    {
        void format(std::string_view name, const UiContext& ctx)
        {
            if (name == source && measure == &ctx.measure && scale == ctx.textScale)
                return;
            source = name;
            measure = &ctx.measure;
            scale = ctx.textScale;
            const auto width = [&ctx](std::string_view line) {
                return spacedTextWidth(ctx.measure, TextStyleId::Title, line);
            };
            const auto fit = [&ctx](std::string_view line, char* buffer, std::size_t capacity) {
                return TrackTile::middleTruncate(line, CcCard::kNameWidth, TextStyleId::Title, ctx.measure,
                                                 buffer, capacity);
            };
            secondLine = {};
            float widest = width(name);
            if (widest > CcCard::kNameWidth)
            {
                auto split = name.npos;
                for (auto space = name.find(' '); space != name.npos; space = name.find(' ', space + 1))
                {
                    const float lineWidth = std::max(width(name.substr(0, space)), width(name.substr(space + 1)));
                    if (lineWidth < widest)
                    {
                        widest = lineWidth;
                        split = space;
                    }
                }
                if (split != name.npos)
                {
                    secondLine = fit(name.substr(split + 1), second, sizeof second);
                    name = name.substr(0, split);
                }
            }
            firstLine = fit(name, first, sizeof first);
        }

        // The source name comes from the immutable catalog or a built-in MIDI guide.
        std::string_view source, firstLine, secondLine;
        const TextMeasure* measure = nullptr;
        float scale = 0;
        char first[128], second[128];
    };

    bool extended() const noexcept { return page_ >= 3; }
    void numberRange(int i, std::string_view id)
    {
        numberSpec_ = *columns::find(id);
        numberSpec_.maxValue = static_cast<float>(knobs_.numberMax(page_, i));
        numberSpec_.coarseStep = knobs_.mode(page_, i) == 2 ? 128.0f : 1.0f;
    }
    void ccList(int i)
    {
        const auto id = MidiCcStrip::numberKey(page_, i);
        if (id.empty())
            return; // Pitch Bend / After Touch have no number
        const bool synth = host_->viewAs<SynthPresetView>(kSynthPresetView) != nullptr;
        const auto current = [host = host_, scope = host_->state().trackScope(),
                              mode = trackMode(*host_, host_->state().selectedTrack)] {
            return host->state().trackScope() == scope && trackMode(*host, host->state().selectedTrack) == mode;
        };
        if (extended())
        {
            SettingRequest request;
            request.title = "MIDI CONTROLLER";
            request.rows.push_back({"TYPE", {MidiCcStrip::kModes.begin(), MidiCcStrip::kModes.end()},
                                    knobs_.mode(page_, i)});
            numberRange(i, id);
            request.rows.push_back({"NUMBER", {}, 0, &numberSpec_, static_cast<float>(knobs_.number(page_, i))});
            request.rows.push_back({"INSTRUMENT GUIDE", {}, 0, nullptr, 0, false, true, true});
            if (synth)
                request.rows.push_back({"SYNTH PARAMETERS", {}, 0, nullptr, 0, false, true, true});
            request.onCommit = [this, i, id, current](int row, int selected, float next) {
                if (!current())
                    return;
                if (row == 2)
                    host_->command({"midi.guide", page_, i});
                else if (row == 3)
                    host_->command({kSynthParameterCommand, page_, i});
                else if (row == 0)
                {
                    setValue(*host_, MidiCcStrip::modeKey(page_, i), static_cast<float>(selected));
                    numberRange(i, id);
                }
                else
                    setValue(*host_, id, std::min(next, static_cast<float>(knobs_.numberMax(page_, i))));
            };
            host_->showSetting(std::move(request));
            return;
        }
        ListRequest request;
        request.title = "MIDI CONTROLLER";
        request.items.reserve(3);
        if (synth)
            request.items.push_back({"SYNTH PARAMETERS", {}, {}, 2});
        request.items.push_back({"CC NUMBER", {}, {}, 0});
        request.items.push_back({"INSTRUMENT GUIDE", {}, {}, 1});
        request.onChoose = [this, id, i, current](int, const ListItem& item) {
            if (!current())
                return;
            if (item.value == 0)
            {
                ListRequest numbers;
                numbers.title = "CC NUMBER";
                fillCcPicker(numbers, knobs_.number(page_, i), false);
                numbers.onChoose = [host = host_, id, current](int, const ListItem& choice) {
                    if (current())
                        setValue(*host, id, static_cast<float>(choice.value));
                };
                host_->showList(std::move(numbers));
            }
            else if (item.value == 2)
                host_->command({kSynthParameterCommand, page_, i});
            else
                host_->command({"midi.guide", page_, i});
        };
        host_->showList(std::move(request));
    }

    ScreenHost* host_;
    MidiCcStrip knobs_;
    int page_;
    mutable const SynthCcNames* names_ = nullptr;
    mutable std::array<CardLabel, kCards> labels_ {};
    ColumnSpec numberSpec_ {};
    int focus_ = 0;
    mutable bool bound_ = false;
};

std::unique_ptr<Widget> makeNote(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MidiNoteBody>(a);
}
std::unique_ptr<Widget> makeCc(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<MidiCcBody>(a, s.id.back() - '0');
}
} // namespace

void registerMidiTrack(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("PianoKeyboard", &makeNote);
    bodies.add("CcCards", &makeCc);
    bodies.add("MidiXy", +[](const ScreenSpec&, const BodyArgs& a) -> std::unique_ptr<Widget> {
        return std::make_unique<MidiXy>(a.host);
    });
    screens.add(ScreenSpec {.id = "track.midiXy",
                            .title = "MIDI XY",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "MidiXy",
                            .strip = MidiXy::strip});
    screens.add(ScreenSpec {.id = "track.note",
                            .title = "MIDI NOTE",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "PianoKeyboard",
                            .strip = {"NOTE", {}}});
    screens.add(ScreenSpec {.id = "track.cc1",
                            .title = "MIDI CC1",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "CcCards",
                            .strip = {"CC1", {}}});
    screens.add(ScreenSpec {.id = "track.cc2",
                            .title = "MIDI CC2",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "CcCards",
                            .strip = {"CC2", {}}});
    screens.add(ScreenSpec {.id = "track.cc3",
                            .title = "MIDI CC3",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "CcCards",
                            .strip = {"CC3", {}}});
    screens.add(ScreenSpec {.id = "track.cc4",
                            .title = "MIDI CC4",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "CcCards",
                            .strip = {"CC4", {}}});
}
} // namespace gui::screens
