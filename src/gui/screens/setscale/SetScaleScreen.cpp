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
#include "gui/widgets/Button.h"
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
constexpr float kStretchResample = 1.0f, kStretchMasterTempo = 2.0f, kStretchTwoBand = 5.0f;
constexpr int kSamplePitchLimit = 24, kMasterTempoPitchLimit = 12;
// Use equal distances from zero on the display and clamp edits to the playable range below.
constexpr ColumnSpec kMidiAreaColumn {.label = "AREA", .kind = ColumnSpec::Kind::Integer,
                                      .minValue = -sc::kMaxMidiAreaDegree, .maxValue = sc::kMaxMidiAreaDegree,
                                      .bipolar = true, .coarseStep = sc::kMidiAreaStep, .fineStep = sc::kMidiAreaStep};
constexpr ColumnSpec kPadColumn {.label = "PAD", .kind = ColumnSpec::Kind::Integer,
                                 .minValue = 1, .maxValue = base::kPads};
constexpr ColumnSpec kDrumNoteColumn {.label = "MIDI NOTE", .kind = ColumnSpec::Kind::Integer,
                                      .minValue = 0, .maxValue = sc::kDrumOff};
constexpr StripSpec kDrumStrip {"DRUM MAP", {"midi.drum.pad", "", "midi.drum.note", "", "", ""}};
constexpr RectF kMapButton {224, 152, 304, 64};

std::string_view drumKey(int pad) noexcept
{
    return params::spec(static_cast<params::ParamId>(static_cast<int>(params::ParamId::DrumNote1) + pad)).key;
}

class SetScaleBody final : public Widget, public RailOwner, public StripOwner, public LeaveGuard
{
public:
    SetScaleBody(const BodyArgs& a, bool midi) noexcept : host_(a.host), midi_(midi) {}
    ~SetScaleBody() override { releasePad(); }
    RectF bounds() const noexcept override { return {224, L::contentTop, 1040, L::contentH}; }
    bool mayLeave(std::string_view) override
    {
        releasePad();
        areaDrag_ = {};
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        auto& h = *host_;
        const int t = h.state().selectedTrack;
        const auto col = padInk(h, t);
        const int selected = scaleType();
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
            const auto* map = h.viewAs<DrumMapView>("midi.drumMap");
            if (map != nullptr)
                pads.drumNames = map->names;
            Button::draw(dl, ctx, kMapButton, {"MAP"});
            if (map != nullptr && ! map->mapName.empty())
                dl.text(kMapButton.x, CapMid{kMapButton.bottom() + 28}, Align::Left, TextStyleId::Body,
                        ctx.palette.text1, map->mapName, 0, {kMapButton.x, kMapButton.right()});
            PadMap::draw(dl, ctx, pads);
            return;
        }
        auto pm = currentScale(selected);
        pm.colour = col;
        pm.selectedDegree = cursor_;
        ScaleMap::draw(dl, ctx, {.mask = pm.mask, .area = pm.area, .degreeOffset = pm.degreeOffset, .colour = col,
                                 .selectedDegree = pm.selectedDegree, .followSelection = cursorMoved_});
        PadMap::draw(dl, ctx, pm);
    }

    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (index == 1 && host_ != nullptr)
            return host_->open("track.chords");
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
            setTrackParam(*host_, kMidiDegreeOffset, host_->state().selectedTrack, area - areaPage() * sc::kPads);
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

    bool stripReset(int, std::string_view key) override
    {
        if (key != kMidiDegreeOffset)
            return false;
        const ParamSource::ParamEdit edits[] = {{"midi.scale.area", 0}, {kMidiDegreeOffset, 0}};
        host_->values().setParams(host_->state().trackScope(), edits);
        return true;
    }

    bool handle(const hal::ControlEvent& event, UiContext&) override
    {
        using Kind = hal::ControlEvent::Kind;
        if (host_ == nullptr)
            return false;
        if (event.control == hal::Control::Selector && event.kind == Kind::Turn)
        {
            const int type = scaleType();
            if (! midi_ || type != sc::kDrumMap)
            {
                const auto model = currentScale(type);
                cursor_ = boundedDegree(cursor_ + event.value, model);
                cursorMoved_ = true;
            }
            return true;
        }
        if (! touch::isTouch(event))
            return false;
        const float x = touch::x(event), y = touch::y(event);
        if (event.value == touch::kUp)
        {
            const bool handled = areaDrag_.id != 0 || padHeld_;
            areaDrag_ = {};
            releasePad();
            return handled;
        }
        if (event.value == touch::kDrag)
            return dragArea(y);
        if (event.value != touch::kDown)
            return false;
        areaDrag_ = {};
        releasePad();
        const int type = scaleType();
        const bool drums = midi_ && type == sc::kDrumMap;
        if (drums && contains(kMapButton, x, y))
            return host_->command({"midi.drumMap"});
        const auto& state = host_->state();
        if (! drums && contains(ScaleMap::kPanel, x, y))
        {
            areaDrag_ = {ParamSource::nextGesture(), state.trackScope(), state.popupSerial, y,
                         midi_ ? midiArea() : areaPage(), type};
            return true;
        }
        const int pad = PadMap::padAt(x, y);
        if (pad < 0)
            return false;
        int note;
        if (drums)
        {
            pad_ = pad;
            note = drumNote(pad);
        }
        else
        {
            const auto m = currentScale(type);
            cursor_ = sc::midiFirstPadDegree(m.area, m.degreeOffset) + pad;
            cursorMoved_ = true;
            note = midi_ ? sc::midiPadNote(pad, m.mask, m.rootNote, m.area, m.degreeOffset)
                         : sc::padSemitones(pad, m.mask, m.keyShift, m.area);
        }
        if (! midi_ || (note >= 0 && note <= 127))
        {
            const int velocity = midi_ ? static_cast<int>(std::lround(trackParam(*host_, "midi.velocity",
                                                                                state.selectedTrack, 100))) : 100;
            padHeld_ = host_->command({"note.audition", state.trackScope(), note, velocity > 0 ? velocity : 100});
        }
        return true;
    }

private:
    void releasePad()
    {
        if (padHeld_)
            host_->command({"note.audition"});
        padHeld_ = false;
    }

    bool dragArea(float y)
    {
        const auto& state = host_->state();
        if (areaDrag_.id == 0 || areaDrag_.scope != state.trackScope() || areaDrag_.popup != state.popupSerial ||
            areaDrag_.type != scaleType())
        {
            areaDrag_ = {};
            return false;
        }
        const float pitch = ScaleMap::kPitch * (midi_ ? 1 : sc::kPads / sc::kMidiAreaStep);
        const int rows = static_cast<int>(std::lround((areaDrag_.y - y) / pitch));
        const int area = midi_ ? std::clamp(areaDrag_.area + rows * sc::kMidiAreaStep,
                                           sc::kMinMidiAreaDegree, sc::kMaxMidiAreaDegree)
                               : std::clamp(areaDrag_.area + rows, sc::kMinWindow, sc::kMaxWindow);
        const ParamSource::ParamEdit edit {midi_ ? kMidiDegreeOffset : areaKey(),
                                           static_cast<float>(midi_ ? area - areaPage() * sc::kPads : area)};
        host_->values().setParams(areaDrag_.scope, {&edit, 1}, areaDrag_.id);
        return true;
    }

    int scaleType() const
    {
        return static_cast<int>(std::lround(trackParam(*host_, typeKey(), host_->state().selectedTrack)));
    }

    PadMapModel currentScale(int type) const
    {
        auto& h = *host_;
        const int t = h.state().selectedTrack;
        PadMapModel m;
        m.mask = sc::scaleMask(type);
        m.area = areaPage();
        m.midi = midi_;
        if (midi_)
        {
            m.rootNote = std::clamp(static_cast<int>(std::lround(trackParam(h, "midi.scale.root", t, 60))), 0, 127);
            m.degreeOffset = static_cast<int>(std::lround(trackParam(h, kMidiDegreeOffset, t)));
        }
        else
            m.keyShift = std::clamp(static_cast<int>(std::lround(trackParam(h, "scale.key", t))),
                                    sc::kMinKeyShift, sc::kMaxKeyShift);
        const auto scope = h.state().trackScope();
        if (scope != cursorScope_ || type != cursorScale_)
        {
            cursorScope_ = scope;
            cursorScale_ = type;
            cursor_ = 0;
            cursorMoved_ = false;
        }
        cursor_ = boundedDegree(cursor_, m);
        return m;
    }

    int boundedDegree(int degree, const PadMapModel& m) const
    {
        const float stretch = midi_ ? 0.0f : trackParam(*host_, "playback.stretch", host_->state().selectedTrack);
        if (stretch == kStretchResample)
            return 0;
        const int sampleLimit =
            stretch == kStretchMasterTempo || stretch == kStretchTwoBand ? kMasterTempoPitchLimit : kSamplePitchLimit;
        const int first = sc::midiFirstPadDegree(m.area, m.degreeOffset);
        const int minPitch = midi_ ? -m.rootNote : -sampleLimit - m.keyShift;
        const int maxPitch = midi_ ? 127 - m.rootNote : sampleLimit - m.keyShift;
        // Stock MIDI covers the scale map. Extended pad areas can reach farther.
        const int low = midi_ ? std::min(-24, first) : minPitch;
        const int high = midi_ ? std::max(27, first + base::kPads - 1) : maxPitch;
        degree = std::clamp(degree, low, high);
        while (sc::degreeSemitones(degree, m.mask) < minPitch)
            ++degree;
        while (sc::degreeSemitones(degree, m.mask) > maxPitch)
            --degree;
        return degree;
    }

    int areaPage() const
    {
        return std::clamp(static_cast<int>(std::lround(trackParam(*host_, areaKey(), host_->state().selectedTrack))),
                          sc::kMinWindow, sc::kMaxWindow);
    }
    int midiArea() const
    {
        const auto offset = std::lround(trackParam(*host_, kMidiDegreeOffset, host_->state().selectedTrack));
        return sc::midiFirstPadDegree(areaPage(), static_cast<int>(offset));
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
    mutable bool drumStrip_ = false;
    int pad_ = 0;
    mutable int cursor_ = 0;
    mutable int cursorScale_ = -1;
    mutable std::uint16_t cursorScope_ = 0;
    mutable bool cursorMoved_ = false;
    bool padHeld_ = false;
    struct AreaDrag
    {
        std::uint64_t id = 0;
        std::uint16_t scope = 0;
        std::uint32_t popup = 0;
        float y = 0;
        int area = 0, type = 0;
    } areaDrag_;
};

std::unique_ptr<Widget> makeScaleMap(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<SetScaleBody>(a, s.id == "track.setScaleMidi");
}

constexpr RailItemSpec kScaleRail[] = {
    {.kind = RailItemSpec::Kind::Option, .label = "SCALE", .binds = "scale.type", .selectorFocusable = false},
    {.kind = RailItemSpec::Kind::Button, .label = "CHORDS", .opens = "track.chords"}};
constexpr RailItemSpec kScaleMidiRail[] = {
    {.kind = RailItemSpec::Kind::Option, .label = "SCALE", .binds = "midi.scale.type", .selectorFocusable = false},
    {.kind = RailItemSpec::Kind::Button, .label = "CHORDS", .opens = "track.chords"}};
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
