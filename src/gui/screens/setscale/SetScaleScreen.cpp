// SET SCALE and SET SCALE (MIDI) (07-ui-design/screens/playback.md "SET SCALE"; UID-711…714; PAD-010…013, PAD-020,
// MID-046; v1 ui/screens/setscale). Template rail+content, context bar trackContext. Rail SCALE (OptionSelector → the
// SCALE list popup with its mini degree strips); body ScaleMap (the 4 × 16 degree map with the pads' window framed) +
// PadMap (4 × 4 pads in pad order).
//   Sample tracks  `track.playback.setScale` (HOME › TRACK MENU › PLAYBACK › SET SCALE): scale.type, pads labelled with
//                  their semitone offsets; strip AREA (knob 1), TIME STRETCH (2), KEY SHIFT (3) (manual p.25–28).
//   MIDI / AS-1    `track.setScaleMidi` (HOME › TRACK MENU › SET SCALE): midi.scale.type, pads labelled with their note
//                  names from ROOT (scales::midiPadNote); strip AREA (knob 1), ROOT NOTE (knob 3, the manual's 1.4).
// The scale tables are the engine's (model/Scales.h through params/Display.h). The SCALE list is a popup of the popup
// stack: popup ids "scale.type" / "midi.scale.type" (setscale/Commands.md).
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/ScaleMap.h"

#include "params/Display.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
namespace
{
namespace L = layout;
namespace sc = ::params::display::scales;

constexpr std::string_view kMidiDegreeOffset = "midi.scale.degreeOffset";
// Use equal distances from zero on the display and clamp edits to the playable range below.
constexpr ColumnSpec kMidiAreaColumn {.label = "AREA", .kind = ColumnSpec::Kind::Integer,
                                      .minValue = -sc::kMaxMidiAreaDegree, .maxValue = sc::kMaxMidiAreaDegree,
                                      .bipolar = true, .coarseStep = sc::kMidiAreaStep, .fineStep = sc::kMidiAreaStep};
constexpr ColumnSpec kPadColumn {.label = "PAD", .kind = ColumnSpec::Kind::Integer,
                                 .minValue = 1, .maxValue = base::kPads};
constexpr ColumnSpec kDrumNoteColumn {.label = "MIDI NOTE", .kind = ColumnSpec::Kind::Integer,
                                      .minValue = 0, .maxValue = sc::kDrumOff};
constexpr StripSpec kDrumStrip {"DRUM MAP", {"midi.drum.pad", "", "midi.drum.note", "", "", ""}};

std::string_view drumKey(int pad) noexcept
{
    return params::spec(static_cast<params::ParamId>(static_cast<int>(params::ParamId::DrumNote1) + pad)).key;
}

class SetScaleBody final : public Widget, public RailOwner, public StripOwner
{
public:
    SetScaleBody(const BodyArgs& a, bool midi) noexcept : host_(a.host), midi_(midi) {}
    RectF bounds() const noexcept override { return {224, L::contentTop, 1040, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        if (! focusSet_) // the rail's SCALE holds the focus on entry (the rotary has nothing else to reach)
        {
            focusSet_ = true;
            if (ctx.focus.focused < 0)
                ctx.focus.focused = 0;
        }
        auto& h = *host_;
        const int t = h.state().selectedTrack;
        const auto col = padInk(h, t);
        const auto selected = static_cast<int>(std::lround(trackParam(h, typeKey(), t)));
        const bool drums = midi_ && selected == sc::kDrumMap;
        if (drums != drumStrip_)
        {
            h.bindStrip(drums ? &kDrumStrip : nullptr);
            drumStrip_ = drums;
        }
        if (drums)
        {
            std::array<int, base::kPads> notes {};
            for (int i = 0; i < base::kPads; ++i)
                notes[static_cast<std::size_t>(i)] = drumNote(i);
            PadMapModel pads;
            pads.midi = true;
            pads.colour = col;
            pads.selectedDegree = pad_;
            pads.drumNotes = notes;
            PadMap::draw(dl, ctx, pads);
            return;
        }
        const int type = std::clamp(selected, 0, sc::kScales - 1);
        const std::uint16_t mask = sc::scaleMask(type);
        const int area = std::clamp(static_cast<int>(std::lround(trackParam(h, areaKey(), t))), sc::kMinWindow,
                                    sc::kMaxWindow);
        PadMapModel pm;
        pm.mask = mask;
        pm.area = area;
        pm.colour = col;
        pm.midi = midi_;
        if (midi_)
        {
            pm.rootNote = static_cast<int>(std::lround(trackParam(h, "midi.scale.root", t, 60)));
            pm.degreeOffset = static_cast<int>(std::lround(trackParam(h, kMidiDegreeOffset, t)));
        }
        else
            pm.keyShift = static_cast<int>(std::lround(trackParam(h, "scale.key", t)));
        // The selected key (the manual's 1.6): the pitch the last SCALE pad played, wherever AREA / SCALE / ROOT
        // put it now (not shown when the scale lacks it); the root until a pad is pressed.
        drawnKey_ = h.state().tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))].scaleKey;
        if (drawnKey_ != TrackSummary::kNoKey)
            pm.selectedDegree = sc::degreeOf(
                drawnKey_ - (midi_ ? std::clamp(pm.rootNote, 0, 127)
                                   : std::clamp(pm.keyShift, sc::kMinKeyShift, sc::kMaxKeyShift)),
                mask);
        ScaleMapModel sm;
        sm.mask = mask;
        sm.area = area;
        sm.degreeOffset = pm.degreeOffset;
        sm.colour = col;
        sm.selectedDegree = pm.selectedDegree;
        ScaleMap::draw(dl, ctx, sm);
        PadMap::draw(dl, ctx, pm);
    }
    bool dirty(double) const override // a SCALE pad press selects another key (the pads bypass the shell)
    {
        return host_ != nullptr && host_->state().selected().scaleKey != drawnKey_;
    }

    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (index != 0 || host_ == nullptr)
            return false;
        host_->open(typeKey()); // the SCALE list popup over the scale parameter (CHROMATIC first, current ✓)
        return true;
    }

    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        if (key == kMidiDegreeOffset)
            return &kMidiAreaColumn;
        if (key == "midi.drum.pad")
            return &kPadColumn;
        return key == "midi.drum.note" ? &kDrumNoteColumn : nullptr;
    }

    void stripColumn(int column, ParamColumnModel& model) const override
    {
        if (! drumStrip_)
        {
            if (midi_ && column == 0)
                model.value = static_cast<float>(midiArea());
            return;
        }
        if (column == 0)
            model.value = static_cast<float>(pad_ + 1);
        else if (column == 2)
        {
            model.value = static_cast<float>(drumNote(pad_));
            if (model.value == sc::kDrumOff)
                model.valueText = "OFF";
        }
    }

    bool stripTurn(int column, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (! drumStrip_)
        {
            if (! midi_ || column != 0)
                return false;
            const int area = std::clamp(static_cast<int>(spec.step(static_cast<float>(midiArea()), detents, fine)),
                                        sc::kMinMidiAreaDegree, sc::kMaxMidiAreaDegree);
            setTrackParam(*host_, kMidiDegreeOffset, host_->state().selectedTrack, area - midiPage() * sc::kPads);
            return true;
        }
        if (column == 0)
            pad_ = std::clamp(pad_ + detents, 0, base::kPads - 1);
        else if (column == 2)
            setTrackParam(*host_, drumKey(pad_), host_->state().selectedTrack,
                          spec.step(static_cast<float>(drumNote(pad_)), detents, fine));
        else
            return false;
        return true;
    }

    bool handle(const hal::ControlEvent& event, UiContext&) override
    {
        if (! drumStrip_ || ! touch::isTouch(event) || event.value != touch::kDown)
            return false;
        const int pad = PadMap::padAt(touch::x(event), touch::y(event));
        if (pad < 0)
            return false;
        pad_ = pad;
        return true;
    }

private:
    int midiPage() const
    {
        return std::clamp(static_cast<int>(std::lround(trackParam(*host_, areaKey(), host_->state().selectedTrack))),
                          sc::kMinWindow, sc::kMaxWindow);
    }
    int midiArea() const
    {
        const auto offset = std::lround(trackParam(*host_, kMidiDegreeOffset, host_->state().selectedTrack));
        return sc::midiFirstPadDegree(midiPage(), static_cast<int>(offset));
    }
    int drumNote(int pad) const
    {
        return std::clamp(static_cast<int>(std::lround(trackParam(*host_, drumKey(pad), host_->state().selectedTrack,
                           sc::kDefaultDrumNotes[static_cast<std::size_t>(pad)]))), 0, static_cast<int>(sc::kDrumOff));
    }
    std::string_view typeKey() const noexcept { return midi_ ? "midi.scale.type" : "scale.type"; }
    std::string_view areaKey() const noexcept { return midi_ ? "midi.scale.area" : "scale.window"; }

    ScreenHost* host_;
    bool midi_;
    mutable bool focusSet_ = false;
    mutable bool drumStrip_ = false;
    int pad_ = 0;
    mutable int drawnKey_ = TrackSummary::kNoKey;
};

std::unique_ptr<Widget> makeScaleMap(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<SetScaleBody>(a, s.id == "track.setScaleMidi");
}

constexpr RailItemSpec kScaleRail[] = {{RailItemSpec::Kind::Option, "SCALE", {}, "scale.type"}};
constexpr RailItemSpec kScaleMidiRail[] = {{RailItemSpec::Kind::Option, "SCALE", {}, "midi.scale.type"}};
} // namespace

void registerSetScale(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ScaleMap", &makeScaleMap);
    screens.add(ScreenSpec {.id = "track.playback.setScale",
                            .title = "SET SCALE",
                            .parent = "track.playback",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kScaleRail,
                            .bodyComponent = "ScaleMap",
                            .strip = {"SET SCALE", {"scale.window", "playback.stretch", "scale.key", "track.masterKeyFollow", "", ""}}});
    screens.add(ScreenSpec {.id = "track.setScaleMidi",
                            .title = "SET SCALE",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kScaleMidiRail,
                            .bodyComponent = "ScaleMap",
                            .strip = {"SET SCALE", {kMidiDegreeOffset, "", "midi.scale.root", "track.masterKeyFollow", "", ""}}});
}
} // namespace gui::screens
