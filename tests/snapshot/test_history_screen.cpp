// UNDO / REDO (gui/screens/history): SHIFT + the UTILITY key, what the list shows, how a step is picked and gone to, and
// that nothing runs which the player has not seen. Each theme's page is written as <artifacts>/history-<state>-<theme>.ppm
// for a person to look at.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/history/HistoryView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using gui::screens::HistoryView;

namespace
{
constexpr float kTop = 200, kRowH = 48; // the list

struct HistoryRig : snapshot::ShellFixture
{
    explicit HistoryRig(int steps = 0, int undone = 0)
    {
        for (int i = steps; i-- > 0;)
            history.steps.push_back({"EDIT " + std::to_string(i + 1), "SCENE 01 \xC2\xB7 TRACK 3", "1 \xE2\x86\x92 2"});
        history.undone = undone;
        history.changes = 1;
        views[std::string(gui::screens::kHistoryView)] = &history;
        onCommand = [this](const gui::UiCommand& c) {
            if (c.id != gui::screens::kHistoryGo)
                return false;
            went.push_back(c.a);
            go(std::clamp(c.a, -most, most));
            return std::abs(c.a) <= most;
        };
    }
    void go(int steps)
    {
        history.undone = std::clamp(history.undone - steps, 0, static_cast<int>(history.steps.size()));
        ++history.changes;
    }
    void add(std::string name) // a new edit
    {
        history.steps.erase(history.steps.begin(), history.steps.begin() + history.undone);
        history.undone = 0;
        history.steps.insert(history.steps.begin(), {std::move(name), "", ""});
        ++history.changes;
    }
    void key(hal::Control control, hal::ControlEvent::Kind kind, int value = 0)
    {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = control;
        e.value = static_cast<std::int16_t>(value);
        now += 10;
        shell->dispatch(e, now);
    }
    void turn(int detents)
    {
        key(hal::Control::Selector, hal::ControlEvent::Kind::Turn, detents);
        settle();
    }
    void push()
    {
        key(hal::Control::SelectorPush, hal::ControlEvent::Kind::Press);
        key(hal::Control::SelectorPush, hal::ControlEvent::Kind::Release);
    }
    void shift(bool down) { key(hal::Control::Shift, down ? hal::ControlEvent::Kind::Press : hal::ControlEvent::Kind::Release); }
    void finger(int phase, float x, float y)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = static_cast<std::int16_t>(phase);
        now += 10;
        shell->dispatch(e, now);
    }
    void tap(float x, float y)
    {
        finger(gui::touch::kDown, x, y);
        finger(gui::touch::kUp, x, y);
        settle();
    }
    void tapRow(int place) { tap(300, kTop + kRowH * (static_cast<float>(place) + 0.5f)); }
    void utilityKey()
    {
        const auto r = gui::layout::menuButton(4);
        tap(r.x + r.w / 2, r.y + r.h / 2);
    }
    void open()
    {
        REQUIRE(shell->open(gui::screens::kHistoryScreen));
        settle();
    }
    std::string_view page() const { return shell->current().id; }
    // Where a text stands; -1: nowhere.
    float yOf(std::string_view text)
    {
        for (const auto& c : settle().commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return c.rect.y;
        return -1;
    }
    bool drew(std::string_view text) { return yOf(text) >= 0; }
    // The place of a row in the list (0 = the top one); -1: not shown.
    int placeOf(std::string_view text)
    {
        const float y = yOf(text);
        return y < kTop ? -1 : static_cast<int>((y - kTop) / kRowH);
    }
    HistoryView history;
    std::vector<int> went;
    int most = 100; // steps that may run at once: past them one is refused
};
} // namespace

TEST_CASE("snapshot.history: SHIFT + the UTILITY key opens UNDO / REDO and closes it", "[snapshot][history]")
{
    HistoryRig fx(3);
    const bool onRelease = GENERATE(false, true);
    fx.values.set("ui.touchRelease", 0, onRelease ? 1.0f : 0.0f);
    fx.settle();
    const std::string from = GENERATE("home", "mixer", "utility");
    CAPTURE(onRelease, from);
    REQUIRE((from == "home" || fx.shell->open(from)));
    fx.settle();

    fx.shift(true);
    fx.utilityKey();
    CHECK(fx.page() == gui::screens::kHistoryScreen);
    CHECK(fx.drew("UNDO / REDO"));
    fx.utilityKey();
    CHECK(fx.page() == from);
    fx.utilityKey();
    fx.shift(false);
    REQUIRE(fx.page() == gui::screens::kHistoryScreen);
    fx.key(hal::Control::Back, hal::ControlEvent::Kind::Press);
    fx.key(hal::Control::Back, hal::ControlEvent::Kind::Release);
    CHECK(fx.page() == from);

    fx.utilityKey(); // without SHIFT the key is UTILITY's
    CHECK(fx.page() == "utility");
}

TEST_CASE("snapshot.history: the steps are listed around NOW, and the page says what a push does", "[snapshot][history]")
{
    HistoryRig fx(5, 2);
    fx.open();
    CHECK(fx.placeOf("EDIT 5") == 0);
    CHECK(fx.placeOf("+2") == 0);
    CHECK(fx.placeOf("+1") == 1);
    CHECK(fx.placeOf("NOW") == 2);
    CHECK(fx.placeOf("EDIT 3") == 3);
    CHECK(fx.placeOf("-1") == 3);
    CHECK(fx.placeOf("-3") == 5);
    CHECK(fx.drew("UNDO 1 STEP")); // the next one is picked

    SECTION("the selector goes to any of them, NOW is no step")
    {
        fx.turn(2);
        CHECK(fx.drew("UNDO 3 STEPS"));
        fx.turn(9);
        CHECK(fx.drew("UNDO 3 STEPS"));
        fx.turn(-1);
        fx.push();
        CHECK(fx.went == std::vector {-2});
        CHECK(fx.drew("REDO 1 STEP")); // the step it went to stays picked: a second push brings it back
        fx.push();
        CHECK(fx.went == std::vector {-2, 1});
        fx.go(1);
        fx.went.clear();
        CHECK(fx.drew("UNDO 1 STEP"));
        fx.turn(-1);
        CHECK(fx.drew("REDO 1 STEP"));
        fx.turn(-1);
        CHECK(fx.drew("REDO 2 STEPS"));
        fx.push();
        CHECK(fx.went == std::vector {2});
        CHECK(fx.placeOf("NOW") == 0);
        CHECK(fx.placeOf("EDIT 5") == 1);
        CHECK(fx.drew("UNDO 1 STEP"));
        fx.push();
        CHECK(fx.went == std::vector {2, -1});
    }
    SECTION("a tap picks a step, a tap on the picked one goes there")
    {
        fx.tapRow(5);
        CHECK(fx.went.empty());
        CHECK(fx.drew("UNDO 3 STEPS"));
        fx.tapRow(2); // NOW
        CHECK(fx.drew("UNDO 3 STEPS"));
        fx.tapRow(5);
        CHECK(fx.went == std::vector {-3});
        CHECK(fx.placeOf("NOW") == 5);
        CHECK(fx.drew("REDO 1 STEP"));
    }
    SECTION("so does the key in the title row")
    {
        fx.tapRow(0);
        CHECK(fx.drew("REDO 2 STEPS"));
        fx.tap(1128, 176);
        CHECK(fx.went == std::vector {2});
    }
    SECTION("nothing left to undo: the next step to redo is picked")
    {
        fx.go(-3);
        CHECK(fx.placeOf("NOW") == 5);
        CHECK(fx.drew("REDO 1 STEP"));
    }
}

TEST_CASE("snapshot.history: the list follows the edits, and no step runs that was not on the screen",
          "[snapshot][history]")
{
    HistoryRig fx(4);
    fx.open();
    fx.turn(2);
    REQUIRE(fx.drew("UNDO 3 STEPS"));

    SECTION("a new edit is at the top and picked")
    {
        fx.add("NEW");
        CHECK(fx.placeOf("NEW") == 1);
        CHECK(fx.drew("UNDO 1 STEP"));
    }
    SECTION("a push, the key and a tap before the next frame do nothing")
    {
        fx.add("NEW");
        fx.push();
        CHECK(fx.went.empty());
        fx.add("NEWER");
        fx.finger(gui::touch::kDown, 1128, 176);
        fx.finger(gui::touch::kUp, 1128, 176);
        CHECK(fx.went.empty());
        fx.settle();
        fx.push();
        CHECK(fx.went == std::vector {-1});
    }
    SECTION("an edit while the finger is down: its lift picks and runs nothing")
    {
        const float y = kTop + kRowH * 3.5f; // the picked step
        fx.finger(gui::touch::kDown, 300, y);
        fx.add("NEW");
        fx.settle();
        fx.finger(gui::touch::kUp, 300, y);
        CHECK(fx.went.empty());
        CHECK(fx.drew("UNDO 1 STEP"));
    }
    SECTION("while a pass is recorded no step runs")
    {
        fx.history.recording = true;
        ++fx.history.changes;
        CHECK(fx.drew("RECORDING"));
        fx.push();
        fx.tap(1128, 176);
        CHECK(fx.went.empty());
    }
}

TEST_CASE("snapshot.history: sixteen steps scroll, and NOW stays in view", "[snapshot][history]")
{
    HistoryRig fx(16);
    fx.open();
    CHECK(fx.placeOf("NOW") == 0);
    CHECK(fx.placeOf("EDIT 9") == 8);
    CHECK_FALSE(fx.drew("EDIT 8"));
    fx.turn(15);
    CHECK(fx.placeOf("EDIT 1") == 8);
    CHECK(fx.drew("UNDO 16 STEPS"));
    fx.push();
    CHECK(fx.went == std::vector {-16});
    CHECK(fx.placeOf("NOW") == 8);
    CHECK(fx.placeOf("EDIT 1") == 7);
    fx.go(16); // from elsewhere
    CHECK(fx.placeOf("NOW") == 0);
    CHECK(fx.placeOf("EDIT 16") == 1);

    fx.shift(true); // a screenful at a time
    fx.turn(1);
    fx.shift(false);
    CHECK(fx.drew("UNDO 10 STEPS"));

    fx.go(-4); // … where it stops at NOW
    fx.turn(-16);
    CHECK(fx.drew("REDO 4 STEPS"));
    fx.shift(true);
    fx.turn(1);
    fx.shift(false);
    CHECK(fx.drew("UNDO 1 STEP"));
    fx.go(4);
    fx.shift(true);
    fx.turn(1);
    fx.shift(false);
    REQUIRE(fx.drew("UNDO 10 STEPS"));

    // A finger scrolls without picking.
    fx.finger(gui::touch::kDown, 300, 600);
    for (int y = 560; y >= 200; y -= 40)
        fx.finger(gui::touch::kDrag, 300, static_cast<float>(y));
    fx.finger(gui::touch::kUp, 300, 200);
    CHECK(fx.placeOf("EDIT 1") == 8);
    CHECK(fx.drew("UNDO 10 STEPS"));
    CHECK(fx.went == std::vector {-16});
}

TEST_CASE("snapshot.history: the step that was gone to and NOW stay in view at the list's edges", "[snapshot][history]")
{
    HistoryRig fx(16, 16);
    fx.open();
    fx.turn(-16);
    fx.turn(8);
    REQUIRE(fx.placeOf("EDIT 8") == 8); // the last row in view
    fx.push(); // redone: it moves below NOW
    CHECK(fx.went == std::vector {8});
    CHECK(fx.placeOf("NOW") == 7);
    CHECK(fx.placeOf("EDIT 8") == 8);
    fx.go(6);
    fx.turn(15);
    fx.turn(-8);
    REQUIRE(fx.placeOf("EDIT 9") == 0); // the first row in view
    fx.push(); // undone: it moves above NOW
    CHECK(fx.went == std::vector {8, -6});
    CHECK(fx.placeOf("EDIT 9") == 0);
    CHECK(fx.placeOf("NOW") == 1);
}

TEST_CASE("snapshot.history: a jump that stops on its way leaves NOW in view", "[snapshot][history]")
{
    HistoryRig fx(16);
    fx.open();
    fx.turn(15);
    REQUIRE(fx.drew("UNDO 16 STEPS"));
    fx.most = 2;
    fx.push();
    CHECK(fx.history.undone == 2);
    CHECK(fx.placeOf("NOW") >= 0);
    CHECK(fx.drew("UNDO 14 STEPS")); // still the step the player picked
    fx.most = 7; // now both have room
    fx.push();
    CHECK(fx.history.undone == 9);
    CHECK(fx.placeOf("NOW") >= 0);
    CHECK(fx.placeOf("EDIT 1") >= 0);

    HistoryRig back(16, 16);
    back.open();
    back.turn(-16);
    REQUIRE(back.drew("REDO 16 STEPS"));
    back.most = 2;
    back.push();
    CHECK(back.history.undone == 14);
    CHECK(back.placeOf("NOW") >= 0);
}

TEST_CASE("snapshot.history: the key answers where it is drawn", "[snapshot][history]")
{
    using gui::theme::Skin;
    const bool cloudPop = GENERATE(false, true);
    CAPTURE(cloudPop);
    HistoryRig fx(3);
    fx.shell->state().skin = cloudPop ? Skin::CloudPop : Skin::Classic;
    fx.open();
    fx.tap(995, 176); // left of it, or its left edge
    CHECK(fx.went.size() == (cloudPop ? 1u : 0u));
    fx.went.clear();
    fx.tap(1252, 176);
    CHECK(fx.went.size() == (cloudPop ? 0u : 1u));
}

TEST_CASE("snapshot.history: the UTILITY key shows its other sign while SHIFT is held", "[snapshot][history]")
{
    using gui::theme::Skin;
    HistoryRig fx;
    fx.shell->state().skin = GENERATE(Skin::Classic, Skin::Noir, Skin::CloudPop);
    const auto signs = [&] {
        const auto picture = snapshot::render(fx.settle(), 800, 480);
        std::vector<std::vector<std::uint32_t>> out;
        for (int key = 0; key < 5; ++key)
        {
            const auto r = gui::layout::menuButton(key);
            auto& one = out.emplace_back();
            for (int y = static_cast<int>(r.y * 0.625f) + 8; y < static_cast<int>(r.bottom() * 0.625f) - 8; ++y)
                for (int x = static_cast<int>(r.x * 0.625f) + 8; x < static_cast<int>(r.right() * 0.625f) - 8; ++x)
                    one.push_back(picture.px[static_cast<std::size_t>(y * picture.w + x)]);
        }
        return out;
    };
    const auto before = signs();
    fx.shift(true);
    const auto held = signs();
    fx.shift(false);
    for (std::size_t key = 0; key < 5; ++key)
    {
        CAPTURE(key);
        CHECK((held[key] == before[key]) == (key != 4));
    }
    CHECK(signs() == before);
}

TEST_CASE("snapshot.history: the page in every theme", "[snapshot][history]")
{
    using gui::theme::Skin;
    const auto skin = GENERATE(Skin::Classic, Skin::DriftOS, Skin::Light, Skin::Dark, Skin::Noir, Skin::CloudPop);
    CAPTURE(static_cast<int>(skin));
    const auto picture = [&](HistoryRig& fx, const std::string& name) {
        snapshot::writePpm(snapshot::render(fx.settle(), 800, 480), std::string(APP_ARTIFACT_DIR) + "/history-" + name +
                                                                        "-" + std::to_string(static_cast<int>(skin)) + ".ppm");
    };
    HistoryRig none;
    none.shell->state().skin = skin;
    none.open();
    CHECK(none.drew("NOTHING TO UNDO"));
    none.push();
    none.tap(1128, 176);
    none.turn(1);
    CHECK(none.went.empty());
    picture(none, "empty");

    HistoryRig fx;
    fx.shell->state().skin = skin;
    constexpr const char* kDot = " \xC2\xB7 ";
    const auto at = [&](std::initializer_list<std::string_view> parts) {
        std::string out;
        for (const auto part : parts)
            (out += out.empty() ? "" : kDot) += part;
        return out;
    };
    fx.history.steps = {
        {"FREQUENCY", at({"SCENE 01", "TRACK 3", "FX1 FILTER LP"}), "1.2 kHz \xE2\x86\x92 640 Hz"},
        {"STEP", at({"SCENE 01", "PATTERN 02", "TRACK 3", "STEP 13"}), "OFF \xE2\x86\x92 ON"},
        {"VOLUME", at({"SCENE 01", "TRACK 3"}), "100 \xE2\x86\x92 84"},
        {"PITCH LOCK", at({"SCENE 01", "PATTERN 02", "TRACK 12", "STEP 128"}), "NO LOCK \xE2\x86\x92 -12.0"},
        {"PASTE TRACK", at({"SCENE 04", "TRACK 9"}), ""},
        {"RECORD", at({"SCENE 01", "PATTERN 02", "3 TRACKS"}), "24 STEPS"},
        {"IMPORT AFTERTOUCH MAPPINGS", "PROJECT", ""},
        {"DELETE SCENE", "SCENE 16", ""},
        {"SELECT FX", at({"SCENE 01", "MASTER FX REVERSE REVERB"}), "NONE \xE2\x86\x92 REVERSE REVERB"},
        {"BPM", "PROJECT", "120.0 \xE2\x86\x92 128.0"},
    };
    fx.history.undone = 2;
    ++fx.history.changes;
    fx.open();
    fx.turn(2);
    picture(fx, "list");
    fx.shift(true);
    picture(fx, "shift");
    fx.shift(false);
}
