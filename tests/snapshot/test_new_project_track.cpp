// CREATE NEW and the selected track: a new project starts on track 1 (bug report: "when creating a new project on
// drift 0.6, it defaults to track 11 instead of 1"). The name dialog's CREATE button sits over HOME's track 11 tile.
// What CREATE NEW, OPEN and IMPORT SCENE ask or refuse when takes are unsaved or on their way.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/widgets/LoadingWave.h"
#include "gui/widgets/Progress.h"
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
    std::vector<scr::ProjectEntry> entries;
    std::string current;
    std::string currentPath() const override { return current; }
    int scans = 0;
    std::vector<scr::ProjectEntry> list(scr::ProjectSort order) override
    {
        ++scans;
        auto rows = entries;
        scr::sortProjects(rows, order);
        return rows;
    }
    std::vector<scr::ProjectEntry> scenePacks() override
    {
        ++scans;
        return entries;
    }
    const std::string& currentName() const override { return name_; }
    bool hasFile() const override { return saved; }
    bool saved = true;
    std::vector<std::string> usbTargets(std::string&) override { return {"My stick"}; }
    scr::SaveTarget destination = scr::SaveTarget::Save;
    std::string written;
    bool delay = false;
    Listed pending;
    void requestList(scr::ProjectSort sort, bool scenes, Listed done) override
    {
        if (delay)
            pending = std::move(done);
        else
            ProjectSource::requestList(sort, scenes, std::move(done));
    }
    bool exists(std::string_view) override { return false; }
    std::string problem; // SAVE TO's stick is not in
    std::string saveProblem() override { return problem; }
    void createIn(scr::SaveTarget target, const std::string& name, std::function<void(bool, std::string)> done) override
    {
        destination = target;
        create(name, std::move(done));
    }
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
        ++opened;
        done(true, {}, {});
    }
    std::string blocked() const override { return running; }
    std::string importBlocked(int scene) const override
    {
        askedScene = scene;
        return running;
    }
    bool unsavedTakes() const override { return takes; }
    std::string running;         // why the project may not change
    mutable int askedScene = -2; // importBlocked's last scene
    bool takes = false;
    void save(scr::SaveTarget target, const std::string& name, std::function<void(float)>,
              std::function<void(bool, std::string)> done) override
    {
        destination = target;
        written = name;
        done(true, {});
    }
    bool remove(const scr::ProjectEntry&, std::string&) override { return true; }
    bool rename(const scr::ProjectEntry&, const std::string&, std::string&) override { return true; }
    bool duplicate(const scr::ProjectEntry&, std::string&) override { return true; }

    int created = 0, opened = 0;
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

void turn(snapshot::ShellFixture& fx, std::int16_t detents)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Turn;
    e.control = hal::Control::Selector;
    e.value = detents;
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

namespace
{
bool shows(const snapshot::ShellFixture& fx, std::string_view text)
{
    for (const auto& cmd : fx.dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd).find(text) != std::string_view::npos)
            return true;
    return false;
}
constexpr std::string_view kLost = "Unsaved changes to Groove will be lost.";
constexpr std::string_view kKept = "Its recordings stay in the Recordings folder.";
} // namespace

TEST_CASE("CREATE NEW and OPEN say once what is lost, and that unsaved recordings keep their files",
          "[snapshot][newproject][take-project]")
{
    const bool changed = GENERATE(false, true), takes = GENERATE(false, true);
    CAPTURE(changed, takes);
    FakeSource source;
    source.unsaved = changed;
    source.takes = takes;
    source.entries.push_back({"Next", {}, 1, 1, false, {}, "/next"});
    scr::ProjectView view {&source};
    snapshot::ShellFixture fx;
    fx.views["project"] = &view;
    REQUIRE(fx.shell->open("project.open"));
    fx.settle();
    push(fx); // OPEN: always a question
    fx.settle();
    CHECK(shows(fx, "Open Next?"));
    CHECK(shows(fx, kLost) == changed);
    CHECK(shows(fx, kKept) == (changed && takes));
    push(fx); // OPEN, the one answer it needs
    fx.settle();
    CHECK(source.opened == 1);

    REQUIRE(fx.shell->open("project"));
    fx.settle();
    push(fx); // CREATE NEW: the question only with unsaved changes, else the name dialog
    fx.settle();
    CHECK(shows(fx, "Create a new project?") == changed);
    CHECK(shows(fx, kLost) == changed);
    CHECK(shows(fx, kKept) == (changed && takes));
    CHECK(shows(fx, "Name of the new project:") == ! changed);
}

TEST_CASE("A take on its way refuses CREATE NEW, OPEN and IMPORT SCENE before their question",
          "[snapshot][newproject][take-project]")
{
    FakeSource source;
    source.unsaved = source.takes = true;
    source.running = "Stop the take";
    source.entries.push_back({"Next", {}, 1, 1, false, {}, "/next"});
    scr::ProjectView view {&source};
    snapshot::ShellFixture fx;
    fx.views["project"] = &view;
    const auto refused = [&] {
        fx.settle();
        CHECK(shows(fx, "Stop the take"));
        CHECK_FALSE(shows(fx, kLost));
        CHECK_FALSE(shows(fx, "Name of the new project:"));
        CHECK_FALSE(shows(fx, "Import Next"));
    };
    REQUIRE(fx.shell->open("project"));
    fx.settle();
    push(fx); // CREATE NEW
    refused();
    push(fx); // OK
    fx.settle();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(source.created == 0);

    REQUIRE(fx.shell->open("project.open"));
    fx.settle();
    push(fx);
    refused();
    push(fx); // OK
    fx.settle();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(source.opened == 0);

    REQUIRE(fx.shell->open("project.importScene"));
    fx.settle();
    push(fx);
    refused();
    CHECK(fx.shell->popupDepth() == 0); // a toast, as IMPORT SCENE's results
    CHECK(source.askedScene == -1);     // the current scene

    fx.now += 10000; // the toast has gone
    REQUIRE(fx.shell->open("sceneManager"));
    fx.settle();
    touch(fx, 1168, 568, gui::touch::kDown); // FILE
    touch(fx, 1168, 568, gui::touch::kUp);
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    source.scans = 0;
    turn(fx, 1); // IMPORT SCENE
    push(fx);
    refused();
    CHECK(fx.shell->popupDepth() == 0); // no list of scene files
    CHECK(source.scans == 0);
    CHECK(source.askedScene == fx.shell->state().scene - 1);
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

TEST_CASE("Project table keeps unavailable scene counts last and reverses time", "[file-workflows]")
{
    std::vector<scr::ProjectEntry> rows {
        {"Empty", {}, 10, 0, false, {}, "/empty"},
        {"Package", {}, 30, std::nullopt, true, "USB", "/package"},
        {"Set", {}, 20, 4, true, "USB", "/set"},
    };
    scr::sortProjects(rows, scr::ProjectSort::Scenes);
    CHECK(rows.front().name == "Set");
    CHECK(rows.back().name == "Package");
    scr::sortProjects(rows, scr::ProjectSort::Scenes, true);
    CHECK(rows.front().name == "Empty");
    CHECK(rows.back().name == "Package");
    scr::sortProjects(rows, scr::ProjectSort::Sequence);
    CHECK(rows.front().name == "Package");
    scr::sortProjects(rows, scr::ProjectSort::Sequence, true);
    CHECK(rows.front().name == "Empty");
}

TEST_CASE("Project table sorts in place, scrolls without opening and keeps the selected path", "[file-workflows]")
{
    snapshot::ShellFixture fx;
    FakeSource source;
    scr::ProjectView view {&source};
    fx.views["project"] = &view;
    for (int i = 1; i <= 12; ++i)
    {
        auto name = "Set " + std::to_string(i);
        source.entries.push_back({name, static_cast<std::uintmax_t>(i * 50), i, 13 - i, false, {}, "/" + name});
    }
    REQUIRE(fx.shell->open("project.open"));
    fx.settle();
    const auto tap = [&](float x, float y) {
        touch(fx, x, y, gui::touch::kDown);
        touch(fx, x, y, gui::touch::kUp);
        fx.settle();
    };
    const auto shows = [&](std::string_view text) {
        for (const auto& cmd : fx.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == text)
                return true;
        return false;
    };
    REQUIRE(shows("Set 12"));
    CHECK(shows("600 B"));
    CHECK(shows("TIME ⌄"));
    CHECK_FALSE(shows("MODIFIED"));
    CHECK_FALSE(shows("Set 1"));
    touch(fx, 380, 270, gui::touch::kDown);
    touch(fx, 680, 270, gui::touch::kDrag);
    touch(fx, 680, 270, gui::touch::kUp);
    fx.settle();
    CHECK_FALSE(fx.shell->topPopup());
    CHECK(shows("Set 12"));
    touch(fx, 380, 270, gui::touch::kDown);
    touch(fx, 380, 112, gui::touch::kDrag);
    touch(fx, 380, 112, gui::touch::kUp);
    fx.settle();
    CHECK_FALSE(fx.shell->topPopup());
    CHECK(shows("Set 1"));
    tap(180, 224); // A-Z, follow Set 12 down to the end
    CHECK(shows("Set 12"));
    CHECK_FALSE(shows("Set 2"));
    tap(180, 224); // Z-A
    CHECK(shows("Set 12"));
    CHECK_FALSE(shows("Set 2"));
    tap(765, 224); // smallest first, follow Set 12 down to the end
    CHECK(shows("Set 12"));
    CHECK(shows("600 B"));
    CHECK_FALSE(shows("Set 2"));
    tap(980, 224);
    tap(1150, 224);
    CHECK(shows("LOCATION ⌃"));
    tap(615, 224); // TIME, newest first
    CHECK(shows("TIME ⌄"));
    CHECK(shows("Set 12"));
    tap(615, 224);
    CHECK(shows("TIME ⌃"));
    CHECK(shows("Set 12")); // selection follows the path
    tap(615, 224); // restore file order
    CHECK(source.scans == 1);
    tap(950, 178);
    CHECK(source.scans == 2);
    tap(1170, 178);
    REQUIRE(fx.shell->topPopup());
    CHECK(shows("DUPLICATE"));
    CHECK(shows("OPEN"));
}

TEST_CASE("OPEN PROJECT: SHIFT + turn goes through the projects eight at a time", "[file-workflows][fast-scroll]")
{
    snapshot::ShellFixture fx;
    FakeSource source;
    scr::ProjectView view {&source};
    fx.views["project"] = &view;
    for (int i = 1; i <= 30; ++i)
    {
        const auto name = (i < 10 ? "Set 0" : "Set ") + std::to_string(i);
        source.entries.push_back({name, {}, 1, 31 - i, false, {}, "/" + name}); // Set 01 is the newest
    }
    const auto focused = [&]
    {
        fx.settle();
        std::string name;
        for (const auto& cmd : fx.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && cmd.style == gui::TextStyleId::BodyStrong &&
                fx.dl.textOf(cmd).starts_with("Set "))
                name = std::string(fx.dl.textOf(cmd));
        return name;
    };
    REQUIRE(fx.shell->open("project.open"));
    const auto first = focused();
    REQUIRE((first == "Set 01" || first == "Set 30"));
    const auto nth = [&](int row)
    {
        const int i = first == "Set 01" ? row + 1 : 30 - row;
        return (i < 10 ? "Set 0" : "Set ") + std::to_string(i);
    };
    turn(fx, 1);
    CHECK(focused() == nth(1));
    turn(fx, -1);
    fx.shell->state().shift = true;
    turn(fx, 1);
    CHECK(focused() == nth(8));
    turn(fx, 2);
    CHECK(focused() == nth(24));
    turn(fx, 1); // the end, no wrap
    CHECK(focused() == nth(29));
    turn(fx, -1);
    CHECK(focused() == nth(21));
    turn(fx, -5);
    CHECK(focused() == nth(0));
}

TEST_CASE("First SAVE can go straight to a USB stick by touch", "[file-workflows]")
{
    snapshot::ShellFixture fx;
    FakeSource source;
    source.saved = false;
    scr::ProjectView view {&source};
    fx.views["project"] = &view;
    REQUIRE(fx.shell->open("project"));
    fx.settle();
    for (int i = 0; i < 2 && ! fx.shell->topPopup(); ++i)
    {
        touch(fx, 250, 306, gui::touch::kDown);
        touch(fx, 250, 306, gui::touch::kUp);
        fx.settle();
    }
    REQUIRE(fx.shell->topPopup());
    REQUIRE(fx.shell->typeText("Outside"));
    const auto usb = gui::layout::dialogButton(2);
    touch(fx, usb.x + usb.w / 2, usb.y + usb.h / 2, gui::touch::kDown);
    touch(fx, usb.x + usb.w / 2, usb.y + usb.h / 2, gui::touch::kUp);
    fx.settle();
    CHECK(source.destination == scr::SaveTarget::SaveTo);
    CHECK(source.written == "Outside");
    touch(fx, 250, 218, gui::touch::kDown); // return the remembered menu focus to CREATE NEW
    touch(fx, 250, 218, gui::touch::kUp);
}

TEST_CASE("Without SAVE TO's stick, SAVE and CREATE NEW say so and offer INTERNAL", "[file-workflows][save-to]")
{
    const bool saving = GENERATE(true, false), agree = GENERATE(true, false);
    CAPTURE(saving, agree);
    snapshot::ShellFixture fx;
    FakeSource source;
    source.saved = false;
    source.problem = "No USB stick: insert it, or set SAVE TO to INTERNAL";
    source.destination = scr::SaveTarget::SaveTo; // neither of the two that can follow
    scr::ProjectView view {&source};
    fx.views["project"] = &view;
    REQUIRE(fx.shell->open("project"));
    fx.settle();
    const float row = saving ? 306.0f : 218.0f;
    for (int i = 0; i < 2 && ! fx.shell->topPopup(); ++i)
    {
        touch(fx, 250, row, gui::touch::kDown);
        touch(fx, 250, row, gui::touch::kUp);
        fx.settle();
    }
    REQUIRE(fx.shell->topPopup());
    push(fx); // the name's SAVE or CREATE
    fx.settle();
    CHECK(shows(fx, "No USB stick"));
    CHECK(shows(fx, "SAVE TO INTERNAL"));
    CHECK(source.written.empty());
    CHECK(source.created == 0);
    if (! agree)
        turn(fx, -1); // CANCEL
    push(fx);
    fx.settle();
    CHECK(source.destination == (agree ? scr::SaveTarget::Internal : scr::SaveTarget::SaveTo));
    CHECK(source.created == (agree && ! saving ? 1 : 0));
    CHECK(source.written.empty() == ! (agree && saving));
    if (fx.shell->current().id == "project")
    {
        touch(fx, 250, 218, gui::touch::kDown); // return the remembered menu focus to CREATE NEW
        touch(fx, 250, 218, gui::touch::kUp);
        fx.shell->home();
    }
}

TEST_CASE("Leaving an open project scan drops the late results", "[file-workflows]")
{
    snapshot::ShellFixture fx;
    FakeSource source;
    source.delay = true;
    scr::ProjectView view {&source};
    fx.views["project"] = &view;
    REQUIRE(fx.shell->open("project.open"));
    fx.settle();
    REQUIRE(source.pending);
    fx.shell->home();
    fx.settle();
    source.pending({});
    fx.settle();
    CHECK(fx.shell->current().id == "home");
    CHECK_FALSE(fx.shell->topPopup());
}

TEST_CASE("Loading waveform animates by elapsed time and respects reduced motion", "[loading-wave]")
{
    gui::LoadingWave wave {108, 52};
    gui::DrawList draw;
    const auto sprite = [&](double time, bool reduced) {
        draw.clear();
        wave.draw(draw, gui::tokens::classic, time, reduced, {0, 0, 174, 84});
        REQUIRE(draw.commands().size() == 1);
        const auto* image = draw.commands().front().image;
        REQUIRE(image);
        REQUIRE(image->pixels);
        return std::vector<std::uint32_t>(image->pixels, image->pixels + image->width * image->height);
    };
    const auto first = sprite(0, false);
    CHECK_FALSE(wave.dirty(12));
    CHECK(wave.dirty(40));
    CHECK(sprite(40, false) != first);
    CHECK(sprite(4000, false) == first);
    CHECK(sprite(4080, false) == sprite(80, false));
    CHECK(sprite(120, true) == first);
    CHECK_FALSE(wave.dirty(260));

    snapshot::ShellFixture fx;
    bool cancelled = false;
    auto* progress = fx.shell->showProgress({"READING FOLDER", "Drums", true, [&] { cancelled = true; }});
    REQUIRE(progress);
    progress->setIndeterminate();
    CHECK_FALSE(progress->visibleAt(fx.now + 100));
    fx.settle();
    CHECK(progress->dirty(fx.now + 40));
    const auto bounds = progress->bounds();
    touch(fx, bounds.right() - 90, bounds.bottom() - 48, gui::touch::kDown);
    CHECK(cancelled);
    CHECK_FALSE(fx.shell->topPopup());
}

TEST_CASE("Loading waveform on project scans lets touch cancel and retry", "[loading-wave]")
{
    FakeSource source;
    source.delay = true;
    scr::ProjectView view {&source};
    snapshot::ShellFixture fx;
    fx.views["project"] = &view;
    REQUIRE(fx.shell->open("project.open"));
    fx.settle();
    REQUIRE(source.pending);
    auto abandoned = std::move(source.pending);
    touch(fx, 640, 508, gui::touch::kDown);
    touch(fx, 640, 508, gui::touch::kUp);
    fx.settle();
    touch(fx, 960, 174, gui::touch::kDown);
    touch(fx, 960, 174, gui::touch::kUp);
    REQUIRE(source.pending);
    abandoned({});
    source.pending({});
    fx.settle();
    CHECK(fx.shell->current().id == "project.open");
    CHECK_FALSE(fx.shell->topPopup());
}

TEST_CASE("DELETE PROJECT: selector batches skip the open project with and without SHIFT",
          "[file-workflows][fast-scroll]")
{
    FakeSource source;
    for (int i = 1; i <= 30; ++i)
    {
        const auto name = (i < 10 ? "Set 0" : "Set ") + std::to_string(i);
        source.entries.push_back({name, {}, 31 - i, 1, false, {}, "/" + name});
    }
    const auto target = [&](int direction, bool grouped, bool shift)
    {
        scr::ProjectView view {&source};
        snapshot::ShellFixture fx;
        fx.views["project"] = &view;
        REQUIRE(fx.shell->open("project.delete"));
        fx.settle();
        if (direction < 0)
            turn(fx, 29); // start at the last project
        if (shift)
            fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::Shift, 1}, ++fx.now);
        if (grouped)
            turn(fx, 2 * direction);
        else
        {
            turn(fx, direction);
            fx.settle();
            turn(fx, direction);
        }
        if (shift)
            fx.shell->dispatch({hal::ControlEvent::Kind::Release, hal::Control::Shift}, ++fx.now);
        fx.settle();
        push(fx);
        fx.settle();
        REQUIRE(fx.shell->topPopup() != nullptr);
        for (const auto& cmd : fx.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd).starts_with("Move Set "))
                return std::string(fx.dl.textOf(cmd));
        return std::string();
    };
    source.current = "/Set 09"; // the first page skips the open project and lands on Set 10
    CHECK(target(1, false, true) == "Move Set 18 to the Trash?");
    CHECK(target(1, true, true) == "Move Set 18 to the Trash?");
    source.current = "/Set 22"; // backwards from Set 30, the first page lands on Set 21
    CHECK(target(-1, false, true) == "Move Set 13 to the Trash?");
    CHECK(target(-1, true, true) == "Move Set 13 to the Trash?");
    source.current = "/Set 02";
    CHECK(target(1, false, false) == "Move Set 04 to the Trash?");
    CHECK(target(1, true, false) == "Move Set 04 to the Trash?");
    source.current = "/Set 29";
    CHECK(target(-1, false, false) == "Move Set 27 to the Trash?");
    CHECK(target(-1, true, false) == "Move Set 27 to the Trash?");
}
