// BPM/QUANTIZE under AUDIO IN sync (v2, BpmQuantizeView::audioSync): the AUDIO INPUT BPM box shows the followed grid's
// tempo (and BAR once beat 1 is marked), TAP is BEAT 1 and sends sync.beatOne (on screen and the TAP key), disabled
// while the grid is searching; the BPM field shows the AUDIO badge. Renders the frame into the artifacts folder.
#include "snapshot/Fixture.h"
#include "snapshot/Snapshot.h"

#include "gui/screens/bpmquantize/BpmQuantizeView.h"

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

struct BpmFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::BpmQuantizeView bpm;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // command ids
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    BpmFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        views["bpmQuantize"] = &bpm;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sent.push_back(std::string(c.id));
            if (c.id == "seq.liveQuantize")
                bpm.liveQuantize = c.a != 0;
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
    ~BpmFixture() { shell.reset(); }
    BpmFixture(const BpmFixture&) = delete;
    BpmFixture& operator= (const BpmFixture&) = delete;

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
    long count(std::string_view id) const { return std::count(sent.begin(), sent.end(), id); }
};
} // namespace

TEST_CASE("BPM/QUANTIZE under AUDIO IN sync: the followed tempo, BEAT 1, BAR", "[gui][popup][sync]")
{
    BpmFixture fx;
    fx.shell->state().syncBadge = "AUDIO";
    fx.shell->state().bpm.format("%.1f", 128.0);
    fx.bpm.audioSync = true;
    fx.bpm.syncState = 0; // searching
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    CHECK(fx.drewText("BEAT 1"));
    CHECK_FALSE(fx.drewText("TAP"));
    CHECK(fx.drewText("AUDIO"));
    fx.tap(288, 244); // BEAT 1 while searching: nothing to mark
    CHECK(fx.count("sync.beatOne") == 0);

    fx.bpm.syncState = 1; // locked
    fx.bpm.syncBpm = 127.96f;
    fx.settle();
    CHECK(fx.drewText("128.0"));
    fx.tap(288, 244);
    CHECK(fx.count("sync.beatOne") == 1);
    fx.send({Kind::Press, Control::ExtTap, 100}); // the TAP key too
    CHECK(fx.count("sync.beatOne") == 2);
    CHECK(fx.values.get("project.tempo", 0) == Catch::Approx(120.0f)); // never the tap tempo

    fx.bpm.barMarked = true;
    fx.now += 1000; // past the TAP flash
    fx.settle();
    CHECK(fx.drewText("BAR"));
    snapshot::writePpm(snapshot::render(fx.dl), std::string(APP_ARTIFACT_DIR) + "/bpm-audio-sync.ppm");

    fx.bpm.syncState = 2; // holding: still BEAT 1
    fx.settle();
    fx.tap(288, 244);
    CHECK(fx.count("sync.beatOne") == 3);
}

TEST_CASE("BPM/QUANTIZE without AUDIO IN sync: TAP is TAP (the tap tempo), no beat-1 command", "[gui][popup][sync]")
{
    BpmFixture fx;
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    CHECK(fx.drewText("TAP"));
    CHECK_FALSE(fx.drewText("BEAT 1"));
    fx.tap(288, 244);
    CHECK(fx.count("sync.beatOne") == 0);
}

TEST_CASE("BPM/QUANTIZE: the selector changes BPM in coarse and fine steps", "[gui][popup]")
{
    BpmFixture fx;
    REQUIRE(fx.shell->open("bpmQuantize"));

    fx.send({Kind::Turn, Control::Selector, 1});
    CHECK(fx.values.get("project.tempo", 0) == Catch::Approx(121.0f));
    fx.send({Kind::Turn, Control::Selector, -1});
    CHECK(fx.values.get("project.tempo", 0) == Catch::Approx(120.0f));

    fx.send({Kind::Press, Control::Shift});
    fx.send({Kind::Turn, Control::Selector, 1});
    CHECK(fx.values.get("project.tempo", 0) == Catch::Approx(120.1f));
    fx.send({Kind::Turn, Control::Selector, -1});
    CHECK(fx.values.get("project.tempo", 0) == Catch::Approx(120.0f));
}

TEST_CASE("BPM/QUANTIZE: choose immediate or grid playback without changing the recording grid",
          "[gui][popup][timing-correct]")
{
    BpmFixture fx;
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    snapshot::writePpm(snapshot::render(fx.dl, 800, 480), std::string(APP_ARTIFACT_DIR) + "/timing-correct.ppm");
    CHECK(fx.drewText("TIMING CORRECT"));
    CHECK(fx.drewText("LIVE QNT"));
    CHECK(fx.drewText("Pads play immediately. REC snaps to the nearest grid line."));
    fx.tap(410, 664);
    CHECK(fx.bpm.liveQuantize);
    CHECK(fx.drewText("Pads and REC follow the grid."));
    fx.tap(210, 664);
    CHECK_FALSE(fx.bpm.liveQuantize);
    fx.tap(210, 664); // selecting the same mode again keeps it
    CHECK_FALSE(fx.bpm.liveQuantize);
    fx.send({Kind::Turn, Control::Selector, 1});
    CHECK(fx.bpm.liveQuantize);
    fx.bpm.recordQuantize = 0;
    fx.settle();
    CHECK(fx.drewText("Pads play immediately. REC keeps your timing."));
    fx.send({Kind::Turn, Control::Selector, -1});
    CHECK_FALSE(fx.bpm.liveQuantize);
    CHECK(fx.count("seq.recordQuantize") == 0);
}

TEST_CASE("BPM/QUANTIZE: count-in uses the saved setting and responds to touch and the selector", "[gui][popup]")
{
    BpmFixture fx;
    fx.values.set("transport.preCount", 0, 1);
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    CHECK(fx.drewText("COUNT IN"));
    CHECK(fx.values.get("transport.preCount", 0) == 1);

    for (int i = 0; i < 5; ++i)
        fx.send({Kind::Press, Control::SelectorPush});
    fx.send({Kind::Turn, Control::Selector, 1});
    CHECK(fx.values.get("transport.preCount", 0) == 2);
    fx.send({Kind::Turn, Control::Selector, 1});
    CHECK(fx.values.get("transport.preCount", 0) == 2);
    fx.tap(678, 664);
    CHECK(fx.values.get("transport.preCount", 0) == 0);
}

TEST_CASE("BPM/QUANTIZE: retrigger swing is editable by touch and the selector", "[gui][popup][swing]")
{
    BpmFixture fx;
    constexpr std::string_view key = "project.retriggerSwing";
    fx.values.set("project.swing", 0, 150);
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    CHECK(fx.drewText("RETRIGGER SWING"));
    CHECK(fx.values.get(key, 0) == 0);
    fx.send({Kind::Press, Control::SelectorPush}); // SWING
    fx.send({Kind::Press, Control::SelectorPush}); // RETRIGGER SWING
    fx.send({Kind::Turn, Control::Selector, 1});
    CHECK(fx.values.get(key, 0) == 1);
    fx.tap(992, 318);
    CHECK(fx.values.get(key, 0) == 0);
    CHECK(fx.values.get("project.swing", 0) == 150);
}
