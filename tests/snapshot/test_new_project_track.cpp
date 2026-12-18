// CREATE NEW and the selected track: a new project starts on track 1 (bug report: "when creating a new project on
// drift 0.6, it defaults to track 11 instead of 1"). The name dialog's CREATE button sits over HOME's track 11 tile.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/project/ProjectSource.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <string>

namespace
{
namespace scr = gui::screens;

class FakeSource final : public scr::ProjectSource
{
public:
    std::vector<scr::ProjectEntry> list(scr::ProjectSort) override { return {}; }
    const std::string& currentName() const override { return name_; }
    bool hasFile() const override { return true; }
    bool exists(std::string_view) override { return false; }
    std::string validateName(std::string_view utf8) const override
    {
        return utf8.empty() ? std::string("Enter a name") : std::string();
    }
    bool dirty() const override { return unsaved; }
    void create(const std::string& name, std::function<void(bool, std::string)> done) override
    {
        if (refuse)
            return done(false, "Cannot create the project at this path");
        name_ = name;
        ++created;
        done(true, {});
    }
    void open(const scr::ProjectEntry&, std::function<void(float)>,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        done(true, {}, {});
    }
    void save(scr::SaveTarget, const std::string&, std::function<void(float)>,
              std::function<void(bool, std::string)> done) override
    {
        done(true, {});
    }
    bool remove(const scr::ProjectEntry&, std::string&) override { return true; }
    bool rename(const scr::ProjectEntry&, const std::string&, std::string&) override { return true; }
    bool duplicate(const scr::ProjectEntry&, std::string&) override { return true; }

    int created = 0;
    bool unsaved = false, refuse = false;

private:
    std::string name_ = "Groove";
};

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

void push(snapshot::ShellFixture& fx)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Press;
    e.control = hal::Control::SelectorPush;
    fx.now += 10;
    fx.shell->dispatch(e, fx.now);
    e.kind = hal::ControlEvent::Kind::Release;
    fx.now += 10;
    fx.shell->dispatch(e, fx.now);
}
} // namespace

TEST_CASE("new project: the CREATE button is over HOME's track 11 tile", "[snapshot][newproject]")
{
    namespace L = gui::layout;
    const auto create = L::dialogButton(1);
    const float cx = create.x + create.w / 2, cy = create.y + create.h / 2;
    const auto tile = L::trackTile(11);
    CHECK(cx >= tile.x);
    CHECK(cx < tile.x + tile.w);
    CHECK(cy >= tile.y);
    CHECK(cy < tile.y + tile.h);
}

TEST_CASE("new project: CREATE NEW starts on track 1", "[snapshot][newproject]")
{
    for (const bool release : {false, true})
        for (const int before : {1, 5, 11, 16})
        {
            INFO("ON RELEASE " << release << ", track " << before << " selected before");
            snapshot::ShellFixture fx;
            FakeSource source;
            scr::ProjectView view{&source};
            fx.views["project"] = &view;
            fx.values.set("ui.touchRelease", 0, release ? 1.0f : 0.0f);
            fx.settle();
            fx.shell->selectTrack(before);
            REQUIRE(fx.shell->state().selectedTrack == before);
            REQUIRE(fx.shell->open("project"));
            fx.settle();
            push(fx); // CREATE NEW (the first row)
            fx.settle();
            REQUIRE(fx.shell->popupDepth() == 1);
            const auto create = gui::layout::dialogButton(1);
            const float cx = create.x + create.w / 2, cy = create.y + create.h / 2;
            touch(fx, cx, cy, gui::touch::kDown);
            touch(fx, cx, cy, gui::touch::kUp);
            fx.settle();
            CHECK(source.created == 1);
            CHECK(fx.shell->current().id == "home");
            CHECK(fx.shell->state().selectedTrack == 1);
        }
}

TEST_CASE("new project: CREATE NEW over unsaved changes starts on track 1 too", "[snapshot][newproject]")
{
    snapshot::ShellFixture fx;
    FakeSource source;
    source.unsaved = true;
    scr::ProjectView view{&source};
    fx.views["project"] = &view;
    fx.shell->selectTrack(11);
    REQUIRE(fx.shell->open("project"));
    fx.settle();
    push(fx); // CREATE NEW: the caution first
    fx.settle();
    push(fx); // OK
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    push(fx); // CREATE (the dialog's primary)
    fx.settle();
    CHECK(source.created == 1);
    CHECK(fx.shell->current().id == "home");
    CHECK(fx.shell->state().selectedTrack == 1);
}

TEST_CASE("new project: a CREATE NEW that fails keeps the selected track", "[snapshot][newproject]")
{
    snapshot::ShellFixture fx;
    FakeSource source;
    source.refuse = true;
    scr::ProjectView view{&source};
    fx.views["project"] = &view;
    fx.shell->selectTrack(7);
    REQUIRE(fx.shell->open("project"));
    fx.settle();
    push(fx); // CREATE NEW
    fx.settle();
    push(fx); // CREATE
    fx.settle();
    CHECK(source.created == 0);
    CHECK(fx.shell->current().id == "project");
    CHECK(fx.shell->state().selectedTrack == 7);
}

// A second tap on CREATE (the screen still showed the dialog while the project was written, so the tap waited in the
// input queue), or a bounce of the same tap, reaches the shell before HOME's first frame: it is ignored.
TEST_CASE("new project: a second tap on CREATE before HOME is drawn does not select track 11", "[snapshot][newproject]")
{
    snapshot::ShellFixture fx;
    FakeSource source;
    scr::ProjectView view{&source};
    fx.views["project"] = &view;
    fx.shell->selectTrack(5);
    REQUIRE(fx.shell->open("project"));
    fx.settle();
    push(fx); // CREATE NEW
    fx.settle();
    const auto create = gui::layout::dialogButton(1);
    const float cx = create.x + create.w / 2, cy = create.y + create.h / 2;
    touch(fx, cx, cy, gui::touch::kDown); // CREATE
    touch(fx, cx, cy, gui::touch::kUp);
    touch(fx, cx, cy, gui::touch::kDown); // the second tap, queued behind the first
    touch(fx, cx + 4, cy, gui::touch::kDrag);
    touch(fx, cx, cy, gui::touch::kUp);
    CHECK(fx.shell->current().id == "home");
    CHECK(fx.shell->state().selectedTrack == 1);
    CHECK(fx.shell->popupDepth() == 0); // not TRACK MENU either
    fx.settle();
    // Once HOME is on screen, a tap there selects as before.
    touch(fx, cx, cy, gui::touch::kDown);
    touch(fx, cx, cy, gui::touch::kUp);
    CHECK(fx.shell->state().selectedTrack == 11);
}

// The guard is only for a popup that closed on the touch: on a screen the finger sees, taps act at once.
TEST_CASE("new project: HOME's tiles still select on consecutive taps", "[snapshot][newproject]")
{
    snapshot::ShellFixture fx;
    const auto t3 = gui::layout::trackTile(3), t9 = gui::layout::trackTile(9);
    touch(fx, t3.x + t3.w / 2, t3.y + t3.h / 2, gui::touch::kDown);
    touch(fx, t3.x + t3.w / 2, t3.y + t3.h / 2, gui::touch::kUp);
    CHECK(fx.shell->state().selectedTrack == 3);
    touch(fx, t9.x + t9.w / 2, t9.y + t9.h / 2, gui::touch::kDown);
    touch(fx, t9.x + t9.w / 2, t9.y + t9.h / 2, gui::touch::kUp);
    CHECK(fx.shell->state().selectedTrack == 9);
}
