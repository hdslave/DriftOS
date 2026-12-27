// OUTPUT SETTING (07-ui-design/screens/mixer.md "Layout — OUTPUT SETTING", UID-558…563; UI-275…278; MIX-030/031/040,
// FX-012; v1 ui/screens/output/OutputScreen.cpp). Template rail+content+meters2, context bar menu (MIXER lit),
// breadcrumb HOME › MIXER › OUTPUT SETTING. The routing values are parameters (routing.assign, routing.headphone per
// scene; track.output, track.thruBypass per track).
//   - 16 ChannelStrips in the output variant (OUT ASSIGN badge at y 152); the HP and MASTER bus meters at the right.
//     The note in rail slot 2 describes the bus FX and links the XY FX destination to its own page.
//   - ASSIGN MODE and HP CUE open ListPopups (UI-275); the cue list holds only the entries valid in the current mode
//     (UI-276); a mode change that invalidates the cue sets it to MASTER with a Toast (MIX-040, UID-562).
//   - Knobs VOLUME · PAN · OUT ASSIGN | HEADPHONES · — · MASTER (UID-558). OUT ASSIGN walks the mode's list (UI-277).
//     On a THRU track knob 5 binds THRU BYPASS (MIX-051).
//   - While a step is held, columns 4–6 are disabled (UID-563).
//   - The touch faders work as MIXER's: a touch on a strip's meter selects its track, and on the selected track a touch
//     and drag moves its VOLUME from where it was (gui/screens/mixer/FaderTouch.h).
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/popups/OutputButton.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/FaderTouch.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/screens/mixer/LiveStrip.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kTracks = base::kTracks;

constexpr RectF kInfo {16, 270, L::railNarrowW, 102}; // rail slot 2 on the narrow rail
constexpr int kRailOutput = 0, kRailAssign = 2, kRailCue = 3;
constexpr RectF kOutputButton = L::railItem(kRailOutput, false, L::railNarrowW);
// OUT ASSIGN / HP CUE entries per ASSIGN MODE (03-ui/enumerations.md "Routing and outputs"; catalogue order).
constexpr int kOutM6[] = {0, 2, 3, 4, 7, 8, 9, 10, 11, 12}, kOut8[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
constexpr int kCueM6[] = {0, 2, 3, 4, 7, 8, 9, 10, 11, 12}, kCue8[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

constexpr StripSpec kStrip {"TRACK {track}",
                            {"track.volume", "track.pan", "track.output", "project.headphoneVolume", "",
                             "project.masterVolume"},
                            1u << 3};
constexpr StripSpec kThruStrip {"TRACK {track}",
                                {"track.volume", "track.pan", "track.output", "project.headphoneVolume",
                                 "track.thruBypass", "project.masterVolume"},
                                1u << 3};

class OutputBody final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit OutputBody(const BodyArgs& a) noexcept : host_(a.host) {}
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    int assignMode() const noexcept { return host_ != nullptr ? iv("routing.assign") & 1 : 0; }
    static std::span<const int> outList(int mode) noexcept
    {
        return mode == 0 ? std::span<const int>(kOutM6) : std::span<const int>(kOut8);
    }
    static std::span<const int> cueList(int mode) noexcept
    {
        return mode == 0 ? std::span<const int>(kCueM6) : std::span<const int>(kCue8);
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        rebind();
        drawInfo(dl, ctx);
        for (int t = 1; t <= kTracks; ++t)
            ChannelStrip::draw(dl, ctx, strip(t));
        // HP (as in HP CUE): HEADPHONES / PHONES do not fit the compact pair's 48 lpx pitch.
        const auto phones = bus(ctx, "phones", phonesRedraw_, "project.headphoneVolume", 6.0206f);
        Meter::drawBusPair(dl, ctx, "HP", phones, "MASTER",
                           bus(ctx, "master", masterRedraw_, "project.masterVolume"));
        drawnUsbOutputs_ = popups::usbOutputCount(sources());
        drawnLiveSerial_ = liveStripSerial(host_->values());
    }

    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        if (popups::usbOutputCount(sources()) != drawnUsbOutputs_)
            return true;
        const auto& f = host_->feeds();
        if (masterRedraw_.dirty(f.master(), nowMs) || phonesRedraw_.dirty(f.phones(), nowMs))
            return true;
        for (int t = 1; t <= kTracks; ++t)
            if (f.track(t).peakNeedsRedraw())
                return true;
        return liveStripSerial(host_->values()) != drawnLiveSerial_; // a heard value moved (the strips' live marks)
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int t = host_->state().selectedTrack + e.value;
            if (t < 1)
                return false; // back into the rail (HP CUE)
            host_->selectTrack(std::min(t, kTracks));
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
            return true; // no second level on a strip: a push never leaves the screen
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }

    // --- RailOwner ---------------------------------------------------------------------------------------------------
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return true;
        if (index == kRailOutput)
            outputPopup();
        else if (index == kRailAssign)
            assignModePopup();
        else if (index == kRailCue)
            cuePopup();
        return true;
    }
    bool railDraw(int index, const RailItemSpec&, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        if (index != kRailOutput || host_ == nullptr)
            return false;
        const int t = host_->state().selectedTrack;
        popups::OutputButtonModel m;
        m.internal = internalLabel(t, railText_[2]);
        m.usb = iv("track.directOut", t);
        m.present = popups::usbOutputPresent(sources(), m.usb);
        m.focused = st.focused;
        popups::drawOutputButton(dl, ctx, kOutputButton, m);
        return true;
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (index == kRailAssign)
            st.value = label("routing.assign", railText_[0]);
        else if (index == kRailCue)
            st.value = label("routing.headphone", railText_[1]);
    }
    std::optional<int> detentsBeforeRail() const override
    {
        return host_ == nullptr ? 0 : host_->state().selectedTrack - 1;
    }
    bool railFocusEnter() override
    {
        if (host_ == nullptr)
            return false;
        host_->selectTrack(1);
        return true;
    }

    // --- StripOwner --------------------------------------------------------------------------------------------------
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (host_ == nullptr)
            return;
        if (host_->state().stepHeld > 0 && column0 >= 3)
            c.disabled = true; // UID-563: the global columns are not lockable
        if (column0 == 2 && c.spec != nullptr)
        {
            c.stepped = true;
            const int v = iv("track.output", host_->state().selectedTrack);
            if (assignMode() == 1 && v == 0)
                c.valueText = "OUT1-2"; // 8CH: "--" is OUT1-2 (our choice)
        }
    }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        if (column0 != 2 || host_ == nullptr)
            return false;
        const int t = host_->state().selectedTrack;
        const auto list = outList(assignMode());
        int v = iv("track.output", t);
        if (assignMode() == 1 && v == 0)
            v = 1;
        int i = 0;
        while (i < static_cast<int>(list.size()) && list[static_cast<std::size_t>(i)] < v)
            ++i;
        i = std::clamp(i + detents, 0, static_cast<int>(list.size()) - 1);
        setTrackParam(*host_, "track.output", t, static_cast<float>(list[static_cast<std::size_t>(i)]));
        return true;
    }

private:
    int iv(std::string_view key, int track = 1) const noexcept
    {
        return static_cast<int>(std::lround(trackParam(*host_, key, track)));
    }
    const popups::InputSourcesView* sources() const noexcept
    {
        return host_->viewAs<popups::InputSourcesView>(popups::kInputSourcesView);
    }
    // Track t's OUT ASSIGN as the OUTPUT button shows it ("OUT3-4", "5", "--"; "OUT1-2" for "--" in 8CH).
    std::string_view internalLabel(int t, std::array<char, 24>& buf) const noexcept
    {
        if (assignMode() == 1 && iv("track.output", t) == 0)
            return "OUT1-2";
        return trackLabel(*host_, "track.output", t, buf.data(), static_cast<int>(buf.size()));
    }
    std::string_view label(std::string_view key, std::array<char, 24>& buf) const noexcept
    {
        return host_ != nullptr ? trackLabel(*host_, key, host_->state().selectedTrack, buf.data(),
                                             static_cast<int>(buf.size()))
                                : std::string_view {};
    }
    void rebind() const
    {
        const bool thru = trackMode(*host_, host_->state().selectedTrack) == 2;
        if (thru == thruBound_ && bound_)
            return;
        thruBound_ = thru;
        bound_ = true;
        host_->bindStrip(thru ? &kThruStrip : &kStrip);
    }

    ChannelStripModel strip(int t) const noexcept
    {
        ChannelStripModel m;
        m.track = t;
        m.variant = ChannelStripModel::Variant::Output;
        auto& h = *host_;
        const auto& s = h.state().tracks[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        const int colour = padColour(h, t);
        const auto& palette = theme::palette(h.state().skin);
        m.colour = theme::trackColour(palette, colour);
        m.colourDim = theme::trackColour(palette, colour, true);
        m.hasContent = s.hasContent;
        m.selected = t == h.state().selectedTrack;
        m.faderDb = volumeDb(trackParam(h, "track.volume", t, 100));
        m.pan = trackParam(h, "track.pan", t) / 64.0f;
        m.mute = trackFlag(h, "track.mute", t) || s.muted;
        m.midi = midiMixed(h, t); // an EXTERNAL MIDI track playing AUDIO IN has an output
        // The badge carries the short form (`3-4`, `5`), the knob the full one (`OUT3-4`).
        auto& buf = outText_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        const int out = iv("track.output", t);
        std::string_view l = assignMode() == 1 && out == 0
                                 ? std::string_view("OUT1-2")
                                 : trackLabel(h, "track.output", t, buf.data(), static_cast<int>(buf.size()));
        if (l.substr(0, 3) == "OUT")
            l.remove_prefix(3);
        if (const int usb = iv("track.directOut", t); usb != 0)
        {
            l = popups::usbOutputShort(usb, buf.data(), buf.size());
            m.usbOut = true;
            m.usbAbsent = ! popups::usbOutputPresent(sources(), usb);
        }
        m.outAssign = l.empty() ? std::string_view("--") : l;
        const auto& lv = h.feeds().track(t);
        for (int ch = 0; ch < 2; ++ch)
        {
            m.levelDb[ch] = lv.db[ch];
            m.peakDb[ch] = lv.peakDb[ch];
        }
        liveStrip(h, t, m); // the heard VOLUME and PAN (gui/screens/mixer/LiveStrip.h)
        m.motionLane = motionMark(h, t, {"track.volume", "track.pan"}, m.motion);
        return m;
    }

    void drawInfo(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kInfo, tk::radiusM);
        dl.stroke(kInfo, p.border, tk::borderHairline, tk::radiusM);
        static constexpr std::string_view lines[] = {"Send and Master", "FX feed MASTER.", "Set the XY FX",
                                                     "destination on", "the XY FX page."};
        for (int i = 0; i < 5; ++i)
            dl.text(28, 285 + 18.0f * static_cast<float>(i), Align::Left, TextStyleId::Caption, p.text2, lines[i]);
    }

    // HP: the headphones after HP CUE and their level (the master's on a device without them), with the level's fader
    // marker; MASTER the master with project.masterVolume's. The headphones' law is the faders' halved: 127 is 0 dB
    // there (mix::HeadphoneRouter).
    MeterModel bus(const UiContext& ctx, std::string_view binds, MeterRedraw& redraw, std::string_view level,
                   float underDb = 0.0f) const
    {
        auto m = Meter::bus(binds, &host_->feeds(), &host_->state(), ctx.nowMs);
        redraw.record(m);
        m.faderDb = std::max(volumeDb(trackParam(*host_, level, 1, 100)) - underDb, EngineFeeds::kSilenceFloorDb);
        return m;
    }

    // OUTPUT: the internal outputs (the track's OUT ASSIGN), or one of the interface's pairs and channels.
    void outputPopup()
    {
        static constexpr std::string_view kUsbLabels[] = {"USB 1-2", "USB 3-4", "USB 5-6", "USB 7-8", "USB 1", "USB 2",
                                                          "USB 3",   "USB 4",   "USB 5",   "USB 6",   "USB 7", "USB 8"};
        if (host_->values().spec("track.directOut") == nullptr)
            return;
        const int t = host_->state().selectedTrack;
        const auto* v = sources();
        const bool running = v != nullptr && v->state == popups::InputSourcesView::State::Running;
        groupText_ = v != nullptr && ! v->interfaceName.empty() ? "USB · " + v->interfaceName : "USB INTERFACE";
        std::snprintf(titleText_.data(), titleText_.size(), "OUTPUT · TRACK %d", t);
        ListRequest req;
        req.title = titleText_.data();
        req.grouped = true;
        const int current = iv("track.directOut", t);
        internalText_ = "OUT ASSIGN · " + std::string(internalLabel(t, railText_[2]));
        req.items.push_back({internalText_, "INTERNAL", {}, 0});
        for (int k = popups::kUsbOutputOff + 1; k <= popups::kUsbOutputMax; ++k)
        {
            int first = 0, last = 0;
            popups::usbOutputChannels(k, first, last);
            const bool has = ! running || last <= v->usbOutputs; // not running: any (it plays once it runs)
            req.items.push_back({kUsbLabels[static_cast<std::size_t>(k - 1)], groupText_, {}, k, has});
        }
        req.current = current; // item k is value k
        req.onChoose = [this, t](int, const ListItem& it)
        { setTrackParam(*host_, "track.directOut", t, static_cast<float>(it.value)); };
        host_->showList(std::move(req));
    }

    void assignModePopup()
    {
        static constexpr std::string_view kModes[] = {"M + 6CH", "8CH"}; // routing.assign's labels
        if (host_->values().spec("routing.assign") == nullptr)
            return;
        ListRequest req;
        req.title = "ASSIGN MODE";
        for (int k = 0; k < 2; ++k)
            req.items.push_back({kModes[k], {}, {}, k});
        req.current = assignMode();
        req.onChoose = [this](int, const ListItem& it)
        {
            const int mode = it.value & 1;
            setTrackParam(*host_, "routing.assign", 1, static_cast<float>(mode));
            // MIX-040 / UI-276: a cue that the new mode does not offer becomes MASTER.
            const int cue = iv("routing.headphone");
            const auto valid = cueList(mode);
            if (std::find(valid.begin(), valid.end(), cue) == valid.end())
            {
                setTrackParam(*host_, "routing.headphone", 1, 0.0f);
                ToastRequest t;
                t.text = "HP CUE set to MASTER";
                host_->showToast(std::move(t));
            }
        };
        host_->showList(std::move(req));
    }

    void cuePopup()
    {
        static constexpr std::string_view kCueLabels[] = {"MASTER", "OUT1-2", "OUT3-4", "OUT5-6", "OUT7-8",
                                                          "1",      "2",      "3",      "4",      "5",
                                                          "6",      "7",      "8"};
        if (host_->values().spec("routing.headphone") == nullptr)
            return;
        ListRequest req;
        req.title = "HP CUE";
        const int cue = iv("routing.headphone");
        for (const int k : cueList(assignMode()))
        {
            if (k == cue)
                req.current = static_cast<int>(req.items.size());
            req.items.push_back({kCueLabels[static_cast<std::size_t>(k)], {}, {}, k});
        }
        req.onChoose = [this](int, const ListItem& it)
        { setTrackParam(*host_, "routing.headphone", 1, static_cast<float>(it.value)); };
        host_->showList(std::move(req));
    }

    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            fader_.end();
            return true;
        }
        if (e.value == touch::kDrag && fader_.track() > 0)
        {
            if (const auto fy = fader_.drag(y, markerY(127), markerY(0)))
                setFaderFromY(fader_.track(), *fy);
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        fader_.end();
        for (int t = 1; t <= kTracks; ++t)
        {
            const auto r = ChannelStrip::rect(t);
            if (! contains({r.x - 2, r.y, ChannelStrip::kPitch, r.h}, x, y))
                continue;
            const bool wasSelected = host_->state().selectedTrack == t;
            host_->selectTrack(t);
            std::uint8_t mark = 0; // an M badge: RECORDED MOTION on its lane, SHIFT = clear it (the app asks)
            if (const int lane = motionMark(*host_, t, {"track.volume", "track.pan"}, mark);
                lane >= 0 && contains(ChannelStrip::motionBadge(t, false, false), x, y))
                host_->command({"motion.open", t - 1, lane, host_->state().shift ? 1 : 0});
            else if (contains(ChannelStrip::meterRect(t), x, y) && wasSelected)
            {
                // The selected track's fader: a drag moves it from its marker (UID-561). Another track's only selects.
                fader_.begin(t, y, markerY(trackParam(*host_, "track.volume", t, 100)));
            }
            return true;
        }
        return false;
    }
    // The y of the fader marker for a 0–127 volume (volumeIndexAtY reads it back).
    static float markerY(float volume) noexcept
    {
        return meterY(volumeDb(volume), ChannelStrip::kMeterTop, ChannelStrip::kMeterBottom, ChannelStrip::kMeterTopDb);
    }
    void setFaderFromY(int t, float y)
    {
        setTrackParam(*host_, "track.volume", t, static_cast<float>(volumeIndexAtY(y)));
    }

    ScreenHost* host_;
    FaderTouch fader_;
    mutable bool thruBound_ = false, bound_ = false;
    mutable std::array<std::array<char, 24>, 3> railText_{};
    std::array<char, 24> titleText_{};
    std::string groupText_, internalText_;
    mutable std::array<std::array<char, 16>, base::kTracks> outText_ {};
    mutable int drawnUsbOutputs_ = 0;
    mutable MeterRedraw masterRedraw_;
    mutable MeterRedraw phonesRedraw_;
    mutable std::uint32_t drawnLiveSerial_ = 0; // the live serial the strips' marks were drawn at
};

std::unique_ptr<Widget> makeOutput(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<OutputBody>(a);
}

// Slot 1 is OUTPUT (the body draws it), slot 2 a hole (the info note the body draws); ASSIGN MODE and HP CUE at the
// bottom.
constexpr RailItemSpec kRail[] = {{RailItemSpec::Kind::Button, "OUTPUT"},
                                  {RailItemSpec::Kind::Button, ""},
                                  {RailItemSpec::Kind::Option, "ASSIGN MODE", {}, "routing.assign"},
                                  {RailItemSpec::Kind::Option, "HP CUE", {}, "routing.headphone"}};
} // namespace

void registerOutput(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("OutputStrips", &makeOutput);
    screens.add(ScreenSpec {.id = "mixer.output",
                            .title = "OUTPUT SETTING",
                            .parent = "mixer",
                            .body = BodyTemplate::RailContentMeters2,
                            .contextBar = ContextBarKind::Menu,
                            .rail = kRail,
                            .bodyComponent = "OutputStrips",
                            .strip = kStrip});
}
} // namespace gui::screens
