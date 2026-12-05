// UTILITY › DISPLAY › TOUCH BUTTON RESPONSE (ui.touchRelease; the setting after tristantinus's SP-16 APP): ON
// TOUCH, the header's, the rail's and a message's buttons act on the touch (UID-155); ON RELEASE, they show pressed on
// the touch and act on the lift inside them. A lift elsewhere, a screen change or a popup taking the finger cancels.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/widgets/Message.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace
{
void touch(snapshot::ShellFixture& fx, float x, float y, std::int16_t value)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
    e.value = value;
    fx.now += 10;
    fx.shell->dispatch(e, fx.now);
}
void down(snapshot::ShellFixture& fx, float x, float y) { touch(fx, x, y, gui::touch::kDown); }
void drag(snapshot::ShellFixture& fx, float x, float y) { touch(fx, x, y, gui::touch::kDrag); }
void up(snapshot::ShellFixture& fx, float x, float y) { touch(fx, x, y, gui::touch::kUp); }

int railTaps(const snapshot::ShellFixture& fx)
{
    return static_cast<int>(std::count_if(fx.log.begin(), fx.log.end(),
                                          [](const std::string& l) { return l.starts_with("INPUT rail"); }));
}

// The Classic header's PROJECT key (snapshot.header: its face starts 29 lpx in on HOME, keys 58 tall from y 58).
constexpr float kKeyX = 40, kKeyY = 97;

snapshot::ShellFixture& onRelease(snapshot::ShellFixture& fx, bool release)
{
    fx.shell->state().skin = gui::theme::Skin::Classic;
    fx.values.set("ui.touchRelease", 0, release ? 1.0f : 0.0f);
    fx.settle();
    return fx;
}
} // namespace

TEST_CASE("touch response: the setting is ON TOUCH by default, ON RELEASE its other choice, under DISPLAY",
          "[snapshot][touchresponse]")
{
    namespace u = gui::screens::utility;
    const auto* s = u::findSetting("ui.touchRelease");
    REQUIRE(s != nullptr);
    CHECK(s->defaultValue == 0.0f);
    CHECK(s->column.label == "TOUCH BUTTON RESPONSE");
    char text[16];
    s->column.formatValue(0, text, sizeof text);
    CHECK(std::string(text) == "ON TOUCH");
    s->column.formatValue(1, text, sizeof text);
    CHECK(std::string(text) == "ON RELEASE");
    CHECK(s->column.maxValue == 1.0f);
    snapshot::TableSource values;
    const u::UtilityView desktop {};
    const auto rows = u::rowLabels("utility.display", values, &desktop);
    CHECK(std::find(rows.begin(), rows.end(), "TOUCH BUTTON RESPONSE") != rows.end());
}

TEST_CASE("touch response: a header key acts on the touch (ON TOUCH) or on the lift inside it (ON RELEASE)",
          "[snapshot][touchresponse]")
{
    SECTION("ON TOUCH: the touch opens PROJECT")
    {
        snapshot::ShellFixture fx;
        onRelease(fx, false);
        down(fx, kKeyX, kKeyY);
        fx.settle();
        CHECK(fx.shell->current().id == "project");
    }
    SECTION("ON RELEASE: nothing on the touch, PROJECT on the lift inside the key")
    {
        snapshot::ShellFixture fx;
        onRelease(fx, true);
        down(fx, kKeyX, kKeyY);
        fx.settle();
        CHECK(fx.shell->current().id == "home");
        drag(fx, kKeyX, 400); // off the key and back: the lift decides
        drag(fx, kKeyX + 4, kKeyY);
        up(fx, kKeyX + 4, kKeyY);
        fx.settle();
        CHECK(fx.shell->current().id == "project");
    }
    SECTION("ON RELEASE: a lift outside the key does nothing")
    {
        snapshot::ShellFixture fx;
        onRelease(fx, true);
        down(fx, kKeyX, kKeyY);
        drag(fx, kKeyX, 400);
        up(fx, kKeyX, 400);
        fx.settle();
        CHECK(fx.shell->current().id == "home");
        up(fx, kKeyX, kKeyY); // a second lift (no touch held) does nothing either
        fx.settle();
        CHECK(fx.shell->current().id == "home");
    }
    SECTION("ON RELEASE: a lift on another header key does nothing")
    {
        snapshot::ShellFixture fx;
        onRelease(fx, true);
        down(fx, kKeyX, kKeyY);
        up(fx, 1200, kKeyY); // the header's far end: not the key that took the touch
        fx.settle();
        CHECK(fx.shell->current().id == "home");
    }
    SECTION("ON RELEASE: the key shows pressed while held, and a screen change under the finger cancels it")
    {
        snapshot::ShellFixture fx;
        onRelease(fx, true);
        CHECK(fx.shell->contextBar().model().pressed == -1);
        down(fx, kKeyX, kKeyY);
        fx.settle();
        CHECK(fx.shell->contextBar().model().pressed >= 0);
        REQUIRE(fx.shell->open("utility"));
        fx.settle();
        CHECK(fx.shell->contextBar().model().pressed == -1); // the new screen's key in that slot is not pressed
        up(fx, kKeyX, kKeyY);
        fx.settle();
        CHECK(fx.shell->current().id == "utility");
    }
    SECTION("ON RELEASE: a new touch drops a key whose lift was lost")
    {
        snapshot::ShellFixture fx;
        onRelease(fx, true);
        down(fx, kKeyX, kKeyY); // the lift never arrives
        down(fx, 640, 20);      // the status row: a touch that holds nothing
        up(fx, kKeyX, kKeyY);   // its lift lands on the key
        fx.settle();
        CHECK(fx.shell->current().id == "home");
    }
}

TEST_CASE("touch response: a rail button acts on the touch or on the lift inside it", "[snapshot][touchresponse]")
{
    // SCENE MANAGER's rail: its first item, inside both the regular and the compact rail's first slot.
    const auto r = gui::layout::railItem(0, true);
    const float x = r.x + r.w / 2, y = r.y + r.h / 2;
    for (const bool release : {false, true})
    {
        INFO("ON RELEASE " << release);
        snapshot::ShellFixture fx;
        onRelease(fx, release);
        REQUIRE(fx.shell->open("sceneManager"));
        fx.settle();
        const int before = railTaps(fx);
        down(fx, x, y);
        CHECK(railTaps(fx) == before + (release ? 0 : 1));
        up(fx, x, y);
        CHECK(railTaps(fx) == before + 1);
        down(fx, x, y); // ON RELEASE: a lift outside the item cancels it
        up(fx, x, 30);
        CHECK(railTaps(fx) == before + (release ? 1 : 2));
    }
}

TEST_CASE("touch response: a message's button acts on the touch or on the lift inside it",
          "[snapshot][touchresponse]")
{
    for (const bool release : {false, true})
    {
        INFO("ON RELEASE " << release);
        snapshot::ShellFixture fx;
        onRelease(fx, release);
        int result = -1;
        gui::MessageRequest m;
        m.title = "Delete pattern 3 of scene 1?";
        m.buttons = {{"CANCEL"}, {"DELETE", gui::ButtonStyle::Destructive}};
        m.onResult = [&](int b) { result = b; };
        fx.shell->showMessage(m);
        fx.settle();
        auto* msg = dynamic_cast<gui::Message*>(fx.shell->topPopup());
        REQUIRE(msg != nullptr);
        const gui::TextMeasure measure = &snapshot::measure;
        const auto cancel = msg->buttonRect(0, measure);
        const float cx = cancel.x + cancel.w / 2, cy = cancel.y + cancel.h / 2;
        if (release)
        {
            down(fx, cx, cy); // lit: focused, not pressed
            CHECK(result == -1);
            CHECK(msg->focusedButton() == 0);
            up(fx, cx, 20); // a lift outside cancels
            CHECK(result == -1);
            down(fx, cx, cy);
            up(fx, cx + 2, cy);
            CHECK(result == 0);
        }
        else
        {
            down(fx, cx, cy);
            CHECK(result == 0);
        }
    }
}

TEST_CASE("touch response: a popup that takes the finger cancels the header key held behind it",
          "[snapshot][touchresponse]")
{
    snapshot::ShellFixture fx;
    onRelease(fx, true);
    down(fx, kKeyX, kKeyY);
    int result = -1;
    gui::MessageRequest m;
    m.title = "Caution";
    m.buttons = {{"OK"}};
    m.onResult = [&](int b) { result = b; };
    fx.shell->showMessage(m); // a message opens under the finger
    fx.settle();
    up(fx, kKeyX, kKeyY);     // the popup takes the lift: the key behind it does not act
    CHECK(fx.shell->popupDepth() == 1);
    fx.shell->topPopup()->cancel();
    fx.settle();
    up(fx, kKeyX, kKeyY); // and a later lift does nothing either
    fx.settle();
    CHECK(fx.shell->current().id == "home");
    CHECK(result == 0);
}
