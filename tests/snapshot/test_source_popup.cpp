// THRU SOURCE (gui/popups/SourcePopup.cpp, "track.source"): the GUI's copy of the input code space matches the
// model's; the popup lists INTERNAL's LINE IN and the chosen USB interface by name with its channels, the rotary walks
// devices and channels, a push chooses; TRACK MENU's SOURCE names the side, the device and the channel; the sampling
// screens' SOURCE chip opens the same popup for sampling.source (code 3 = RESAMPLE, MASTER OUT).
#include "snapshot/Fixture.h"

#include "base/rt/CaptureHub.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/sampling/SamplingParts.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/utility/SettingsList.h"
#include "model/InputCodes.h"

#include "gui/core/Layout.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;
namespace pp = gui::popups;
constexpr int kThruTrack = 11; // homeTracks' THRU

struct SourceFixture : snapshot::ShellFixture
{
    pp::InputSourcesView inputs;

    SourceFixture()
    {
        views[std::string(pp::kInputSourcesView)] = &inputs;
        shell->state().selectedTrack = kThruTrack;
        values.set("track.type", shell->state().trackScope(kThruTrack), 1); // THRU
        settle();
    }
    int source() { return static_cast<int>(std::lround(values.get("track.input", shell->state().trackScope()))); }
    void setSource(int code) { values.set("track.input", shell->state().trackScope(), static_cast<float>(code)); }
    void send(hal::ControlEvent e)
    {
        now += 1;
        shell->dispatch(e, now);
        settle();
    }
    void turn(int detents) { send({Kind::Turn, Control::Selector, static_cast<std::int16_t>(detents)}); }
    void push() { send({Kind::Press, Control::SelectorPush, 100}); }
    void back() { send({Kind::Press, Control::Back, 100}); }
    void shiftTurn(int detents)
    {
        shell->state().shift = true;
        turn(detents);
        shell->state().shift = false;
    }
    bool drewText(std::string_view t)
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
};
} // namespace

TEST_CASE("source popup: the GUI's input codes are the model's", "[gui][popup][source]")
{
    for (int code = 0; code <= model::input::kSamplerCodeMax; ++code)
    {
        const auto m = model::input::decode(code);
        const auto g = pp::decodeSource(code);
        INFO("code " << code);
        CHECK(g.usb == m.usb);
        CHECK(g.mono == m.mono);
        CHECK(g.usbFirst == m.usbFirst);
        CHECK(g.usbLast == m.usbLast);
    }
    CHECK(pp::kSourceCodeMax == model::input::kCodeMax);
    CHECK(pp::kSourceSamplerMax == model::input::kSamplerCodeMax);
    for (int code = 0; code <= pp::kSourceSamplerMax; ++code)
    {
        INFO("code " << code);
        CHECK(pp::sourceTrack(code) == model::input::trackOf(code) + 1);
        CHECK(pp::sourceInternal(code) == model::input::internalSource(code));
        CHECK(pp::clampSource(code, pp::SourceUse::Sampling) == code);
        CHECK(pp::clampSource(code, pp::SourceUse::Thru) == std::min(code, pp::kSourceCodeMax));
    }
    for (int ch = 1; ch <= model::input::kMaxUsbInputs; ++ch)
    {
        CHECK(model::input::decode(pp::usbMonoCode(ch)).usbFirst == ch);
        CHECK(model::input::decode(pp::usbMonoCode(ch)).mono);
    }
}

TEST_CASE("source popup: the texts name the side, the channel and STEREO / MONO", "[gui][popup][source]")
{
    char b[32];
    CHECK(pp::sourceChannel(0, b, sizeof b) == "L/R STEREO");
    CHECK(pp::sourceChannel(3, b, sizeof b) == "L+R MONO");
    CHECK(pp::sourceChannel(pp::usbPairCode(3), b, sizeof b) == "IN 3/4 STEREO");
    CHECK(pp::sourceChannel(pp::usbMonoCode(6), b, sizeof b) == "IN 6 MONO");
    pp::sourceShort(2, b, sizeof b);
    CHECK(std::string(b) == "LINE IN R");
    pp::sourceShort(pp::usbPairCode(1), b, sizeof b);
    CHECK(std::string(b) == "USB 1/2");

    pp::InputSourcesView v;
    v.lineInputs = 1;
    CHECK(pp::sourcePresent(&v, 1));
    CHECK_FALSE(pp::sourcePresent(&v, 0));
    CHECK_FALSE(pp::sourcePresent(&v, pp::usbMonoCode(1)));
    v.state = pp::InputSourcesView::State::Running;
    v.usbInputs = 4;
    CHECK(pp::sourcePresent(&v, pp::usbPairCode(3)));
    CHECK_FALSE(pp::sourcePresent(&v, pp::usbMonoCode(5)));
    CHECK(pp::sourcePresent(nullptr, pp::usbMonoCode(32))); // unknown: nothing is marked
}

TEST_CASE("source popup: walk to the USB interface's pair and choose it", "[gui][popup][source]")
{
    SourceFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::Running;
    fx.inputs.usbInputs = 6;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK(fx.drewText("SOURCE"));
    CHECK(fx.drewText("INT"));
    CHECK(fx.drewText("LINE IN"));
    CHECK(fx.drewText("L/R STEREO"));

    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("THRU SOURCE \xC2\xB7 TRACK 11"));
    CHECK(fx.drewText("Scarlett 8i6 USB"));
    CHECK(fx.drewText("CONNECTED \xC2\xB7 6 INPUTS"));
    CHECK(fx.drewText("LINE IN L+R (SUMMED)"));

    fx.shiftTurn(1); // EXTERNAL: its channels on the right
    CHECK(fx.drewText("STEREO PAIRS"));
    CHECK(fx.drewText("IN 5/6"));
    CHECK_FALSE(fx.drewText("IN 7/8")); // the interface has 6 inputs
    fx.push();                          // into the channels: IN 1/2
    fx.turn(1);                         // IN 3/4
    fx.push();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.source() == pp::usbPairCode(3));
    CHECK(fx.drewText("USB"));
    CHECK(fx.drewText("Scarlett 8i6 USB"));
    CHECK(fx.drewText("IN 3/4 STEREO"));
    char b[32];
    CHECK(fx.values.label("track.input", fx.shell->state().trackScope(), b, sizeof b) == "USB 3/4");
}

TEST_CASE("source popup: the rotary walks INTERNAL's channels, BACK changes nothing", "[gui][popup][source]")
{
    SourceFixture fx;
    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    fx.turn(2); // LINE IN L/R → L → R
    fx.back();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.source() == 0);
    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    fx.turn(3); // … L+R
    fx.push();
    CHECK(fx.source() == 3);
}

TEST_CASE("source popup: an unplugged interface keeps its channels and marks the source", "[gui][popup][source]")
{
    SourceFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::NotConnected;
    fx.setSource(pp::usbMonoCode(10));
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK(fx.drewText("IN 10 MONO"));
    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    CHECK(fx.drewText("NOT CONNECTED"));
    CHECK(fx.drewText("IN 10")); // opened on the current channel, beyond the 8 offered offline
    fx.turn(-1);                 // IN 9
    fx.push();
    CHECK(fx.source() == pp::usbMonoCode(9));
}

TEST_CASE("source popup: a long interface name steps down a size before it is shortened", "[gui][popup][source]")
{
    // At the title size USB AUDIO INTERFACE read "USB AUDI…NTERFACE" on its tile.
    for (const auto skin : {gui::theme::Skin::Classic, gui::theme::Skin::DriftOS})
    {
        CAPTURE(static_cast<int>(skin));
        SourceFixture fx;
        fx.shell->state().skin = skin;
        fx.inputs.interfaceName = "USB AUDIO INTERFACE";
        fx.inputs.state = pp::InputSourcesView::State::NotConnected;
        REQUIRE(fx.shell->open(pp::kSourcePopup));
        fx.settle();
        const auto b = fx.shell->topPopup()->bounds();
        int drawn = 0;
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "USB AUDIO INTERFACE" && c.rect.x < b.x + 304)
            {
                ++drawn;
                CHECK(c.rect.x + snapshot::measure(c.style, "USB AUDIO INTERFACE") <= b.x + 304 - 32);
            }
        CHECK(drawn == 1);
    }
}

TEST_CASE("source popup: no interface chosen says where to choose one", "[gui][popup][source]")
{
    SourceFixture fx;
    fx.inputs.lineInputs = 0;
    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    CHECK(fx.drewText("NO INPUT ON THIS DEVICE"));
    CHECK(fx.drewText("NOT AVAILABLE"));
    fx.shiftTurn(1);
    CHECK(fx.drewText("NO INTERFACE"));
    CHECK(fx.drewText("NO USB AUDIO INTERFACE CHOSEN"));
    fx.push(); // nothing to enter
    fx.push();
    CHECK(fx.shell->popupDepth() == 1);
    CHECK(fx.source() == 0);
}

namespace
{
// SAMPLING/EDIT and LIVE SAMPLING with a "sampling" view (the session's SOURCE) and the commands they send.
struct SamplingFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::SamplingView sampling;
    pp::InputSourcesView inputs;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // "id a b c"
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    SamplingFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        views["sampling"] = &sampling;
        views[std::string(pp::kInputSourcesView)] = &inputs;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~SamplingFixture() { shell.reset(); }
    SamplingFixture(const SamplingFixture&) = delete;
    SamplingFixture& operator= (const SamplingFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void send(hal::ControlEvent e)
    {
        now += 1;
        shell->dispatch(e, now);
        settle();
    }
    void turn(int detents) { send({Kind::Turn, Control::Selector, static_cast<std::int16_t>(detents)}); }
    void push() { send({Kind::Press, Control::SelectorPush, 100}); }
    void tap(float x, float y)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        send({Kind::Touch, Control::Screen, gui::touch::kDown, 0, 0, lx, ly});
        send({Kind::Touch, Control::Screen, gui::touch::kUp, 0, 0, lx, ly});
    }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
    bool sentCommand(std::string_view s) const { return std::find(sent.begin(), sent.end(), s) != sent.end(); }
};
} // namespace

TEST_CASE("source popup: SAMPLING/EDIT's SOURCE chip opens SAMPLING SOURCE, RESAMPLE is MASTER OUT",
          "[gui][popup][source]")
{
    SamplingFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::Running;
    fx.inputs.usbInputs = 6;
    REQUIRE(fx.shell->open("sampling.edit"));
    fx.settle();
    CHECK(fx.drewText("LINE IN \xC2\xB7 L/R STEREO"));
    CHECK(fx.drewText("INTERNAL")); // the strip's SOURCE: its device under the value
    fx.tap(1120, 184);              // the chip (right-aligned at the editor's top right)
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("SAMPLING SOURCE"));
    CHECK(fx.drewText("MASTER OUT"));
    CHECK_FALSE(fx.drewText("LINE IN L+R (SUMMED)"));
    fx.turn(3); // LINE IN L/R → L → R → MASTER OUT
    fx.push();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.sentCommand("sampling.set 0 3 0"));

    fx.sampling.settings[gui::screens::kSmpSource] = static_cast<float>(pp::usbPairCode(5));
    fx.settle();
    CHECK(fx.drewText("Scarlett 8i6 USB \xC2\xB7 IN 5/6 STEREO"));
    CHECK(fx.drewText("Scarlett 8i6 USB"));
}

TEST_CASE("source popup: the sampler records one track: RESAMPLE's ONE TRACK lists the 16 with their names; THRU has "
          "no tracks", "[gui][popup][source][track-source]")
{
    SamplingFixture fx;
    fx.shell->state().tracks[4].name = "Vocoder";
    const int t = (fx.shell->state().selectedTrack - 1) & 15;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    const auto r = gui::layout::railItem(1, true);
    fx.tap(r.x + r.w / 2, r.y + r.h / 2);
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("ONE TRACK"));
    fx.shell->state().shift = true;
    fx.turn(1); // INTERNAL → EXTERNAL
    CHECK_FALSE(fx.drewText("TRACK 1 OUT"));
    CHECK(fx.drewText("NO USB AUDIO INTERFACE CHOSEN"));
    fx.turn(1); // → ONE TRACK
    fx.shell->state().shift = false;
    fx.settle();
    CHECK(fx.drewText("TRACK 1 OUT"));
    CHECK(fx.drewText("TRACK 5 OUT"));
    CHECK(fx.drewText("Vocoder"));
    fx.push();  // into the tracks
    fx.turn(4); // TRACK 5
    fx.push();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.sentCommand("live.source " + std::to_string(t) + " " + std::to_string(pp::trackCode(5)) + " 0"));

    fx.sampling.liveSources[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(pp::trackCode(5));
    fx.settle();
    CHECK(fx.drewText("TRACK 5 OUT")); // the rail button and the knob's sub-readout
    CHECK_FALSE(fx.drewText("/!\\ TRACK 5 OUT"));
    fx.tap(r.x + r.w / 2, r.y + r.h / 2); // opens on it
    REQUIRE(fx.shell->popupDepth() == 1);
    fx.turn(1);
    fx.push();
    CHECK(fx.sentCommand("live.source " + std::to_string(t) + " " + std::to_string(pp::trackCode(6)) + " 0"));

    // The longest one fits the rail button.
    fx.sampling.liveSources[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(pp::trackCode(16));
    fx.settle();
    int inRail = 0;
    for (const auto& c : fx.dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "TRACK 16 OUT" && c.rect.x < r.right() &&
            c.rect.y < r.bottom())
        {
            ++inRail;
            CHECK(c.rect.x + snapshot::measure(c.style, "TRACK 16 OUT") <= r.right() - 4);
        }
    CHECK(inRail == 1);
    fx.tap(r.x + r.w / 2, r.y + r.h / 2); // … and its row in the picker, which opens scrolled to it
    REQUIRE(fx.shell->popupDepth() == 1);
    const float rowsX = fx.shell->topPopup()->bounds().x + 304;
    int inRows = 0;
    for (const auto& c : fx.dl.commands())
        inRows += c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "TRACK 16 OUT" && c.rect.x > rowsX ? 1 : 0;
    CHECK(inRows == 1);
    fx.shell->state().shift = true;
    fx.turn(-1); // EXTERNAL with a track in use: no interface, so no channels
    fx.shell->state().shift = false;
    fx.settle();
    CHECK(fx.drewText("NO USB AUDIO INTERFACE CHOSEN"));
    fx.send({Kind::Press, Control::Back, 100});
    REQUIRE(fx.shell->popupDepth() == 0);

    // SAMPLING/EDIT's, the same.
    fx.sampling.settings[gui::screens::kSmpSource] = static_cast<float>(pp::trackCode(16));
    REQUIRE(fx.shell->open("sampling.edit"));
    fx.settle();
    CHECK(fx.drewText("RESAMPLE \xC2\xB7 TRACK 16 OUT"));
    CHECK(fx.drewText("INPUT NOT HEARD")); // MONITOR LEVEL does nothing here

    SourceFixture thru;
    REQUIRE(thru.shell->open(pp::kSourcePopup));
    thru.settle();
    CHECK_FALSE(thru.drewText("ONE TRACK"));
    for (int i = 0; i < 3; ++i)
        thru.shiftTurn(1);
    CHECK_FALSE(thru.drewText("TRACK 1 OUT"));
}

TEST_CASE("source popup: the SOURCE knob goes from RESAMPLE to the tracks, then to USB", "[gui][source][track-source]")
{
    std::vector<int> order;
    float v = 0.0f;
    for (int i = 0; i <= pp::kSourceSamplerMax; ++i)
    {
        order.push_back(static_cast<int>(v));
        v = gui::screens::sampling::stepSource(v, 1);
    }
    CHECK(static_cast<int>(v) == pp::kSourceCodeMax); // the end stays: USB 32
    REQUIRE(order.size() == 68);
    CHECK(order[3] == pp::kSourceLineSum);
    CHECK(order[4] == pp::trackCode(1));
    CHECK(order[19] == pp::trackCode(16));
    CHECK(order[20] == pp::kSourceUsbFirst);
    auto sorted = order;
    std::sort(sorted.begin(), sorted.end());
    CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end()); // each once
    CHECK(gui::screens::sampling::stepSource(static_cast<float>(pp::kSourceUsbFirst), -1) ==
          static_cast<float>(pp::trackCode(16)));
    CHECK(gui::screens::sampling::stepSource(0.0f, -5) == 0.0f);
}

TEST_CASE("live retro: the waveform view's SAVE ALL LIVE TAKES saves earlier live takes after the last one leaves "
          "the track",
          "[gui][live]")
{
    SamplingFixture fx;
    fx.sampling.otherLiveUnsaved = true;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    CHECK_FALSE(fx.drewText("SAVE ALL LIVE TAKES")); // the tracks view
    fx.push();                                       // the waveform view, its tools under the waveform
    CHECK(fx.drewText("SAVE ALL LIVE TAKES"));
    fx.tap(976 + 104, 576 + 28);
    CHECK(fx.sentCommand("live.saveAll 0 0 0"));
    // The rail's SAVE is the screen's track's own take: there is none, so it does nothing.
    const auto r = gui::layout::railItem(4, true);
    fx.tap(r.x + r.w / 2, r.y + r.h / 2);
    CHECK(fx.shell->popupDepth() == 0);
    CHECK_FALSE(fx.sentCommand("live.saveTrack 0 0 0"));
}

TEST_CASE("source popup: a USB connection completes without reopening the picker", "[snapshot][source]")
{
    SourceFixture fx;
    fx.inputs.interfaceName = "USB interface";
    fx.inputs.state = pp::InputSourcesView::State::Connecting;
    REQUIRE(fx.shell->open("track.source"));
    fx.settle();
    REQUIRE(fx.shell->topPopup());
    CHECK(fx.drewText("CONNECTING\xE2\x80\xA6"));
    CHECK(fx.shell->topPopup()->dirty(fx.now + 40));
    fx.inputs.state = pp::InputSourcesView::State::Running;
    fx.inputs.usbInputs = 2;
    fx.settle();
    CHECK(fx.drewText("CONNECTED \xC2\xB7 2 INPUTS"));
    CHECK_FALSE(fx.shell->topPopup()->dirty(fx.now + 40));
}

TEST_CASE("source popup: LIVE SAMPLING's SOURCE rail button is the screen's track's input, marks an unplugged "
          "interface's source and opens the picker", "[gui][popup][source]")
{
    SamplingFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::NotConnected;
    const int t = (fx.shell->state().selectedTrack - 1) & 15; // the screen's track on entry
    fx.sampling.liveSources[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(pp::usbMonoCode(3));
    fx.sampling.settings[gui::screens::kSmpSource] = static_cast<float>(model::input::kCodeLine); // SAMPLING/EDIT's
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    CHECK(fx.drewText("SOURCE")); // the rail button: its caption and the short source
    CHECK(fx.drewText("USB 3"));
    CHECK(fx.drewText("/!\\ USB 3")); // the TRACK column's SOURCE sub-readout
    const auto r = gui::layout::railItem(1, true);
    fx.tap(r.x + r.w / 2, r.y + r.h / 2);
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("TRACK " + std::to_string(t + 1) + " SOURCE"));
    CHECK(fx.drewText("NOT CONNECTED"));
    fx.turn(-1); // IN 3 → IN 2
    fx.push();
    CHECK(fx.sentCommand("live.source " + std::to_string(t) + " " + std::to_string(pp::usbMonoCode(2)) + " 0"));
    CHECK_FALSE(std::any_of(fx.sent.begin(), fx.sent.end(), [](const std::string& m) {
        return m.starts_with("sampling.set " + std::to_string(gui::screens::kSmpSource) + " ");
    })); // SAMPLING/EDIT's SOURCE stays
}

TEST_CASE("source popup: LIVE SAMPLING's SOURCE stays shut while the screen's track's take is armed or records, or "
          "its overdub is armed or recording; another track's take leaves it open", "[gui][popup][source]")
{
    using base::capture::LiveState;
    SamplingFixture fx;
    base::capture::CaptureHub hub;
    fx.sampling.hub = &hub;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    const int t = (fx.shell->state().selectedTrack - 1) & 15; // the screen's track
    const int other = (t + 5) & 15;
    auto& lane = hub.status.lane(t);
    const auto r = gui::layout::railItem(1, true);
    const auto opens = [&](LiveState state)
    {
        lane.liveState.store(static_cast<std::int32_t>(state));
        fx.settle();
        fx.tap(r.x + r.w / 2, r.y + r.h / 2);
        const bool open = fx.shell->popupDepth() == 1;
        if (open)
            fx.send({Kind::Press, Control::Back, 100});
        REQUIRE(fx.shell->popupDepth() == 0);
        return open;
    };
    CHECK_FALSE(opens(LiveState::Armed)); // the arm took the track's input
    CHECK_FALSE(opens(LiveState::Recording));
    CHECK(opens(LiveState::Idle));
    CHECK(opens(LiveState::Done));
    // Another track's take: this track's SOURCE stays its own to set.
    hub.status.lane(other).liveState.store(static_cast<std::int32_t>(LiveState::Recording));
    CHECK(opens(LiveState::Idle));
    hub.status.lane(other).liveState.store(static_cast<std::int32_t>(LiveState::Idle));
    // An overdub of the track armed or recording: shut too; done, open again.
    using base::capture::OverdubState;
    for (const auto od : {OverdubState::Armed, OverdubState::Recording})
    {
        lane.overdubState.store(static_cast<std::int32_t>(od));
        CHECK_FALSE(opens(LiveState::Looping));
    }
    lane.overdubState.store(static_cast<std::int32_t>(OverdubState::Idle));
    CHECK(opens(LiveState::Looping));
    // SHIFT + knob 1 turns the same SOURCE (live.source): the same lock.
    const auto prefix = "live.source " + std::to_string(t) + " ";
    const auto turns = [&](LiveState state)
    {
        lane.liveState.store(static_cast<std::int32_t>(state));
        fx.settle();
        fx.sent.clear();
        fx.shell->state().shift = true;
        fx.send({Kind::Turn, Control::Knob1, 1});
        fx.shell->state().shift = false;
        return std::any_of(fx.sent.begin(), fx.sent.end(), [&](const std::string& m) { return m.starts_with(prefix); });
    };
    CHECK_FALSE(turns(LiveState::Armed));
    CHECK_FALSE(turns(LiveState::Recording));
    CHECK(turns(LiveState::Idle));
    // The rail button looks shut whenever it is: its caption dims.
    const auto caption = [&](LiveState state)
    {
        lane.liveState.store(static_cast<std::int32_t>(state));
        fx.settle();
        std::uint32_t argb = 0;
        int found = 0;
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "SOURCE" && c.rect.x >= r.x &&
                c.rect.x <= r.x + r.w && c.rect.y >= r.y && c.rect.y <= r.y + r.h)
            {
                argb = c.argb;
                ++found;
            }
        REQUIRE(found == 1);
        return argb;
    };
    const auto open = caption(LiveState::Idle);
    CHECK(caption(LiveState::Armed) != open);
    CHECK(caption(LiveState::Recording) != open);
    // A picker already open when REC lands (REC passes popups, the take arms): its choice is refused, so the take keeps
    // the input it armed with. Before REC it is taken.
    const auto chooses = [&](bool rec)
    {
        lane.liveState.store(static_cast<std::int32_t>(LiveState::Idle));
        fx.settle();
        fx.tap(r.x + r.w / 2, r.y + r.h / 2);
        REQUIRE(fx.shell->popupDepth() == 1);
        fx.sent.clear();
        if (rec)
        {
            fx.send({Kind::Press, Control::Rec, 100});
            CHECK(std::any_of(fx.sent.begin(), fx.sent.end(),
                              [](const std::string& m) { return m.starts_with("live.arm"); }));
            REQUIRE(fx.shell->popupDepth() == 1);
            lane.liveState.store(static_cast<std::int32_t>(LiveState::Armed)); // the engine has it
            fx.settle();
        }
        fx.turn(1);
        fx.push();
        if (fx.shell->popupDepth() != 0)
            fx.send({Kind::Press, Control::Back, 100});
        REQUIRE(fx.shell->popupDepth() == 0);
        return std::any_of(fx.sent.begin(), fx.sent.end(), [&](const std::string& m) { return m.starts_with(prefix); });
    };
    CHECK(chooses(false));
    CHECK_FALSE(chooses(true));
    fx.sampling.hub = nullptr;
    fx.settle();
}

TEST_CASE("source popup: UTILITY › SYNC › AUDIO IN SOURCE picks the input tap's input, inputs only",
          "[gui][popup][source]")
{
    // AUDIO INPUT BPM and the AUDIO IN sync hear one input, set here; BPM/QUANTIZE no longer has a SOURCE button and
    // the sampler's SOURCE plays no part.
    gui::screens::utility::forgetUtilityFocus();
    SourceFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::Running;
    fx.inputs.usbInputs = 6;
    fx.values.set("sync.audioSource", 0, static_cast<float>(pp::usbPairCode(3)));
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    CHECK_FALSE(fx.drewText("USB 3/4"));
    fx.back();
    REQUIRE(fx.shell->open("utility.sync"));
    fx.settle();
    CHECK(fx.drewText("USB 3/4 \xC2\xB7 Scarlett 8i6 USB"));
    fx.turn(1); // SYNC SOURCE SELECT → AUDIO IN SOURCE
    fx.push();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("AUDIO IN SOURCE"));
    CHECK_FALSE(fx.drewText("L+R MONO")); // an input tap hears the inputs only
    fx.turn(1); // IN 3/4 → IN 5/6
    fx.push();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.values.get("sync.audioSource", 0) == static_cast<float>(pp::usbPairCode(5)));
    CHECK(fx.drewText("USB 5/6 \xC2\xB7 Scarlett 8i6 USB"));
    fx.inputs.usbInputs = 4; // 5/6 gone
    fx.settle();
    CHECK(fx.drewText("USB 5/6 \xC2\xB7 Scarlett 8i6 USB (NOT CONNECTED)"));
}

TEST_CASE("SAMPLING/EDIT lets the selection move from a running take, not from one being finished", "[gui][sampling]")
{
    auto hub = std::make_unique<base::capture::CaptureHub>(); // outlives the screen, which reads it as it closes
    SamplingFixture fx;
    REQUIRE(fx.shell->open("sampling.edit"));
    fx.shell->selectTrack(3);
    fx.settle();
    REQUIRE(fx.shell->state().selectedTrack == 3);
    auto& st = hub->status;
    st.takeTrack = 2; // track 3
    st.takeScene = (fx.shell->state().scene - 1) & 15;
    fx.sampling.hub = hub.get();
    for (const auto busy : {base::capture::RecState::Standby, base::capture::RecState::Recording})
    {
        st.state = static_cast<std::int32_t>(busy);
        fx.shell->selectTrack(6); // TRACK + pad, or any other selection
        CHECK(fx.shell->state().selectedTrack == 6);
        fx.shell->selectTrack(3); // and back
        CHECK(fx.shell->state().selectedTrack == 3);
    }
    st.state = static_cast<std::int32_t>(base::capture::RecState::Done);
    fx.sampling.finishingTrack = 2;
    fx.shell->selectTrack(6);
    CHECK(fx.shell->state().selectedTrack == 3);
    fx.sampling.finishingTrack = -1;
    fx.shell->selectTrack(6);
    CHECK(fx.shell->state().selectedTrack == 6);
    fx.sampling.hub = nullptr;
}

TEST_CASE("Live rename is a direct touch target after a take", "[file-workflows]")
{
    SamplingFixture fx;
    fx.sampling.liveTrack = 1;
    fx.sampling.liveTakes = 3;
    fx.sampling.renameTracks = 1;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    fx.push();
    CHECK(fx.drewText("RENAME"));
    fx.tap(884, 172);
    CHECK(fx.sentCommand("live.rename 1 0 0"));
}
