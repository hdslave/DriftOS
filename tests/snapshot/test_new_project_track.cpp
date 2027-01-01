// CREATE NEW and the selected track: a new project starts on track 1 (bug report: "when creating a new project on
// drift 0.6, it defaults to track 11 instead of 1").
// What CREATE NEW, OPEN and IMPORT SCENE ask or refuse when takes are unsaved or on their way.
// SAVE and SAVE AS: what they ask, and the place each button stands for.
// SAVE AS PACKAGE: which player it is for, what is missing, and the plug-ins of a DriftOS package after OPEN.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/widgets/LoadingWave.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/Progress.h"
#include "gui/screens/project/ProjectSource.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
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
    std::vector<std::string> usbTargets(std::string&) override { return sticks; }
    std::vector<std::string> sticks {"My stick"};
    int stick = -1; // chosen
    void chooseUsbTarget(int index) override { stick = index; }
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
    bool offersInternal() const override { return internalOffered; }
    bool savesToInternal() const override { return internalChosen; }
    bool internalOffered = false, internalChosen = false;
    std::string validateName(std::string_view utf8) const override
    {
        return utf8.empty() ? std::string("Enter a name") : std::string();
    }
    bool dirty() const override { return unsaved; }
    std::string createNew() override
    {
        if (refuse)
            return "A take has just started";
        ++created;
        return {};
    }
    void open(const scr::ProjectEntry&, std::function<void(float)>,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        ++opened;
        done(true, {}, missingAtOpen);
    }
    std::vector<std::string> missingAtOpen;
    void savePackage(const std::string& name, std::function<void(bool, std::string)> done, scr::PackageTarget target) override
    {
        stockTarget = target;
        stockPackage = name;
        done(true, "Saved " + name + ".tpkg");
    }
    scr::PackageTarget stockTarget = scr::PackageTarget::Usb;
    bool wouldReplaceDriftPackage(scr::SaveTarget, std::string_view) override { return packageThere; }
    void saveDriftPackage(const scr::PackageRequest& request, std::function<void(scr::PackageResult)> done) override
    {
        packages.push_back(request);
        if (slow)
            running_ = std::move(done);
        else if (! notFound.empty() && ! request.anyway)
            done({false, {}, notFound});
        else
            done({true, "Saved " + request.name + ".driftos"});
    }
    scr::PackagePlugins packagePlugins() override { return plugins; }
    void installPlugins(std::function<void(bool, std::string)> done) override
    {
        ++installs;
        if (slow)
            installing_ = std::move(done);
        else
            done(true, "Installed Reverie");
    }
    void cancelPackage() override { ++cancels; }
    bool slow = false; // the test ends the job
    int cancels = 0;
    std::function<void(scr::PackageResult)> running_;
    std::function<void(bool, std::string)> installing_;
    std::string stockPackage;
    std::vector<scr::PackageRequest> packages;
    std::vector<std::string> notFound;
    bool packageThere = false;
    scr::PackagePlugins plugins;
    int installs = 0;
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
    void checkSaveSamples(SampleCheck done) override { done({}, notFound); }
    void save(scr::SaveTarget target, const std::string& name, std::function<void(float)>,
              std::function<void(bool, std::string)> done) override
    {
        destination = target;
        written = name;
        ++saves;
        done(true, notice);
    }
    bool remove(const scr::ProjectEntry&, std::string&) override { return true; }
    std::function<void(bool, std::string)> removed;
    int removals = 0;
    void requestRemove(const scr::ProjectEntry&, std::function<void(bool, std::string)> done) override
    {
        ++removals;
        removed = std::move(done);
    }
    bool rename(const scr::ProjectEntry&, const std::string&, std::string&) override { return true; }
    bool duplicate(const scr::ProjectEntry&, std::string&) override { return true; }

    int created = 0, opened = 0, saves = 0;
    std::string notice; // what the player should know of a save that worked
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

namespace
{
void tap(snapshot::ShellFixture& fx, const gui::RectF& r)
{
    touch(fx, r.x + r.w / 2, r.y + r.h / 2, gui::touch::kDown);
    touch(fx, r.x + r.w / 2, r.y + r.h / 2, gui::touch::kUp);
}

gui::RectF messageButton(snapshot::ShellFixture& fx, int index)
{
    const auto* message = dynamic_cast<gui::Message*>(fx.shell->topPopup());
    REQUIRE(message != nullptr);
    return message->buttonRect(index, &snapshot::measure);
}
constexpr gui::RectF kCreateNewRow {16, 200, 1248, 43};
} // namespace

TEST_CASE("new project: CREATE NEW opens one at once, on track 1", "[snapshot][newproject]")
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
            tap(fx, kCreateNewRow); // the first row, focused
            fx.settle();
            CHECK(fx.shell->popupDepth() == 0);
            CHECK(source.created == 1);
            CHECK(source.saves == 0); // its first SAVE names it
            CHECK(fx.shell->current().id == "home");
            CHECK(fx.shell->state().selectedTrack == 1);
        }
}

TEST_CASE("new project: CREATE NEW over unsaved changes asks once", "[snapshot][newproject]")
{
    const bool agree = GENERATE(true, false);
    CAPTURE(agree);
    snapshot::ShellFixture fx;
    FakeSource source;
    source.unsaved = true;
    scr::ProjectView view{&source};
    fx.views["project"] = &view;
    fx.shell->selectTrack(11);
    REQUIRE(fx.shell->open("project"));
    fx.settle();
    push(fx); // CREATE NEW
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(source.created == 0);
    tap(fx, messageButton(fx, agree ? 1 : 0));
    fx.settle();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(source.created == (agree ? 1 : 0));
    CHECK(fx.shell->current().id == (agree ? "home" : "project"));
    CHECK(fx.shell->state().selectedTrack == (agree ? 1 : 11));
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
    CHECK(source.created == 0);
    CHECK(fx.shell->popupDepth() == 1); // why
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
    push(fx); // CREATE NEW: the question only with unsaved changes
    fx.settle();
    CHECK(shows(fx, "Create a new project?") == changed);
    CHECK(shows(fx, kLost) == changed);
    CHECK(shows(fx, kKept) == (changed && takes));
    CHECK(source.created == (changed ? 0 : 1));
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

// A second tap on CREATE (the screen still showed the question while the old project was let go, so the tap waited in
// the input queue), or a bounce of the same tap, reaches the shell before HOME's first frame: it is ignored.
TEST_CASE("new project: a second tap on CREATE before HOME is drawn selects no track", "[snapshot][newproject]")
{
    snapshot::ShellFixture fx;
    FakeSource source;
    source.unsaved = true;
    scr::ProjectView view{&source};
    fx.views["project"] = &view;
    fx.shell->selectTrack(5);
    REQUIRE(fx.shell->open("project"));
    fx.settle();
    push(fx); // CREATE NEW
    fx.settle();
    const auto create = messageButton(fx, 1);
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
    const auto t11 = gui::layout::trackTile(11);
    touch(fx, t11.x + t11.w / 2, t11.y + t11.h / 2, gui::touch::kDown);
    touch(fx, t11.x + t11.w / 2, t11.y + t11.h / 2, gui::touch::kUp);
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

namespace
{
// PROJECT with the focus on SAVE (row 2) or SAVE AS (row 3), and pushed. The screen remembers its row between the tests:
// they start and end on the first one.
struct SaveScreen
{
    snapshot::ShellFixture fx;
    FakeSource& source;
    scr::ProjectView view;
    explicit SaveScreen(FakeSource& s, int row) : source(s), view {&s}
    {
        fx.views["project"] = &view;
        REQUIRE(fx.shell->open("project"));
        fx.settle();
        turn(fx, -20);
        turn(fx, static_cast<std::int16_t>(row));
        push(fx);
        fx.settle();
    }
    ~SaveScreen()
    {
        fx.shell->open("project");
        turn(fx, -20);
    }
    void button(int index)
    {
        tap(fx, gui::layout::dialogButton(index));
        fx.settle();
    }
};
constexpr int kSaveRow = 2, kSaveAsRow = 3, kPackageRow = 5;
} // namespace

TEST_CASE("SAVE of a project with a file asks nothing", "[file-workflows]")
{
    FakeSource source;
    source.notice = GENERATE("", "Not found, so not in the project: kick.wav.");
    SaveScreen screen(source, kSaveRow);
    CHECK(source.saves == 1);
    CHECK(source.destination == scr::SaveTarget::Save);
    CHECK(shows(screen.fx, "Saved Groove") == source.notice.empty());
    CHECK((screen.fx.shell->popupDepth() == 0) == source.notice.empty());
    if (! source.notice.empty())
        push(screen.fx); // OK
}

TEST_CASE("Manual SAVE checks for missing audio before any write and defaults to Cancel", "[file-workflows][save-to]")
{
    FakeSource source;
    const bool saveAs = GENERATE(false, true);
    const bool proceed = GENERATE(false, true);
    source.notFound = {"kick.wav", "snare.wav"};
    SaveScreen screen(source, saveAs ? kSaveAsRow : kSaveRow);
    auto& fx = screen.fx;
    if (saveAs)
        screen.button(1);
    REQUIRE(source.saves == 0);
    CHECK(shows(fx, "MISSING SAMPLES"));
    CHECK(shows(fx, "kick.wav, snare.wav"));
    REQUIRE(shows(fx, "SAVE ANYWAY"));
    if (proceed)
        turn(fx, 1);
    push(fx);
    fx.settle();
    CHECK(source.saves == (proceed ? 1 : 0));
    CHECK(fx.shell->popupDepth() == 0);
    if (proceed)
        CHECK(source.destination == (saveAs ? scr::SaveTarget::SaveAs : scr::SaveTarget::Save));
}

TEST_CASE("The first SAVE and SAVE AS can go straight to a USB stick by touch", "[file-workflows]")
{
    FakeSource source;
    source.saved = GENERATE(false, true);
    SaveScreen screen(source, source.saved ? kSaveAsRow : kSaveRow);
    REQUIRE(screen.fx.shell->topPopup());
    CHECK(shows(screen.fx, source.saved ? "Groove_2" : "Project_001"));
    REQUIRE(screen.fx.shell->typeText("Outside"));
    screen.button(2);
    CHECK(source.destination == scr::SaveTarget::SaveTo);
    CHECK(source.written == "Outside");
}

TEST_CASE("The first SAVE and SAVE AS offer the stick and INTERNAL, SAVE TO's first", "[file-workflows][save-to]")
{
    FakeSource source;
    source.internalOffered = true;
    source.internalChosen = GENERATE(false, true);
    source.saved = GENERATE(false, true);
    CAPTURE(source.internalChosen, source.saved);
    const auto place = source.saved ? scr::SaveTarget::SaveAs : scr::SaveTarget::Save; // where SAVE TO points
    SaveScreen screen(source, source.saved ? kSaveAsRow : kSaveRow);
    auto& fx = screen.fx;
    REQUIRE(fx.shell->topPopup());
    CHECK(shows(fx, "SAVE TO USB"));
    CHECK(shows(fx, "SAVE TO INTERNAL"));
    SECTION("the selector takes SAVE TO's")
    {
        push(fx);
        fx.settle();
        CHECK(source.destination == (source.internalChosen ? scr::SaveTarget::Internal : place));
    }
    SECTION("the stick")
    {
        screen.button(1);
        CHECK(source.destination == (source.internalChosen ? scr::SaveTarget::SaveTo : place));
    }
    SECTION("INTERNAL")
    {
        screen.button(2);
        CHECK(source.destination == scr::SaveTarget::Internal);
    }
    CHECK(source.saves == 1);
}

TEST_CASE("SAVE AS asks which stick when several are in", "[file-workflows][save-to]")
{
    FakeSource source;
    source.internalOffered = true;
    source.sticks = {"ONE", "TWO"};
    SaveScreen screen(source, kSaveAsRow);
    screen.button(1);
    CHECK(source.saves == 0);
    REQUIRE(shows(screen.fx, "TWO"));
    turn(screen.fx, 1);
    push(screen.fx);
    screen.fx.settle();
    CHECK(source.stick == 1);
    CHECK(source.destination == scr::SaveTarget::SaveTo);
    CHECK(source.saves == 1);
}

TEST_CASE("Without SAVE TO's stick, the first SAVE says so and offers INTERNAL", "[file-workflows][save-to]")
{
    const bool agree = GENERATE(true, false);
    CAPTURE(agree);
    FakeSource source;
    source.saved = false;
    source.internalOffered = GENERATE(false, true);
    source.sticks.clear();
    source.problem = "No USB stick: insert it, or set SAVE TO to INTERNAL";
    source.destination = scr::SaveTarget::SaveTo; // neither of the two that can follow
    SaveScreen screen(source, kSaveRow);
    auto& fx = screen.fx;
    REQUIRE(fx.shell->topPopup());
    push(fx); // the name's SAVE
    fx.settle();
    CHECK(shows(fx, "No USB stick"));
    CHECK(shows(fx, "SAVE TO INTERNAL"));
    CHECK(source.saves == 0);
    if (! agree)
        turn(fx, -1); // CANCEL
    push(fx);
    fx.settle();
    CHECK(source.destination == (agree ? scr::SaveTarget::Internal : scr::SaveTarget::SaveTo));
    CHECK(source.saves == (agree ? 1 : 0));
}

TEST_CASE("SAVE AS PACKAGE asks which player it is for, and starts on the last answer", "[file-workflows][drift-package]")
{
    FakeSource source;
    source.internalOffered = true;
    {
        SaveScreen screen(source, kPackageRow);
        auto& fx = screen.fx;
        CHECK(shows(fx, "PACKAGE PLAYS ON"));
        CHECK(shows(fx, "STOCK SP-16"));
        CHECK(shows(fx, "With its samples and plug-ins"));
        push(fx); // DRIFTOS
        fx.settle();
        CHECK(shows(fx, "Save current PROJECT as a package:"));
        screen.button(2);
        REQUIRE(source.packages.size() == 1);
        CHECK(source.packages[0].place == scr::SaveTarget::Internal);
        CHECK(source.packages[0].name == "Groove");
        CHECK_FALSE(source.packages[0].replace);
        CHECK_FALSE(source.packages[0].anyway);
        CHECK(shows(fx, "Saved Groove.driftos"));
    }
    {
        SaveScreen screen(source, kPackageRow);
        turn(screen.fx, 1); // STOCK SP-16
        push(screen.fx);
        screen.fx.settle();
        CHECK_FALSE(shows(screen.fx, "SAVE PACKAGE"));
        CHECK(shows(screen.fx, "SAVE TO USB"));
        CHECK(shows(screen.fx, "SAVE TO INTERNAL"));
        push(screen.fx);
        screen.fx.settle();
        CHECK(source.stockPackage == "Groove");
        CHECK(source.stockTarget == scr::PackageTarget::Projects);
    }
    {
        source.internalChosen = true;
        SaveScreen screen(source, kPackageRow);
        push(screen.fx); // STOCK SP-16 again
        screen.fx.settle();
        push(screen.fx);
        screen.fx.settle();
        CHECK(source.stockTarget == scr::PackageTarget::Internal);
        source.internalChosen = false;
    }
    SaveScreen screen(source, kPackageRow);
    turn(screen.fx, -1); // up from STOCK SP-16
    push(screen.fx);
    screen.fx.settle();
    push(screen.fx); // SAVE, where SAVE TO points
    screen.fx.settle();
    REQUIRE(source.packages.size() == 2);
    CHECK(source.packages[1].place == scr::SaveTarget::SaveAs);
}

TEST_CASE("SAVE AS PACKAGE names what is missing before it saves", "[file-workflows][drift-package]")
{
    const bool agree = GENERATE(false, true);
    CAPTURE(agree);
    FakeSource source;
    source.notFound = {"kick.wav", "Reverie (plug-in)"};
    source.packageThere = true;
    SaveScreen screen(source, kPackageRow);
    auto& fx = screen.fx;
    push(fx); // DRIFTOS
    fx.settle();
    push(fx); // SAVE
    fx.settle();
    CHECK(shows(fx, "Replace the existing package Groove?"));
    CHECK(source.packages.empty());
    turn(fx, 1);
    push(fx); // REPLACE
    fx.settle();
    REQUIRE(source.packages.size() == 1);
    CHECK(source.packages[0].replace);
    CHECK(shows(fx, "kick.wav, Reverie (plug-in)"));
    CHECK(shows(fx, "SAVE ANYWAY"));
    if (agree)
        turn(fx, 1);
    push(fx); // else CANCEL
    fx.settle();
    CHECK(fx.shell->popupDepth() == 0);
    REQUIRE(source.packages.size() == (agree ? 2u : 1u));
    if (agree)
    {
        CHECK(source.packages[1].anyway);
        CHECK(source.packages[1].replace);
        CHECK(shows(fx, "Saved Groove.driftos"));
    }
}

TEST_CASE("A package that is being saved can be cancelled, and only what was made is reported", "[file-workflows][drift-package]")
{
    const bool cancel = GENERATE(false, true), made = GENERATE(false, true);
    CAPTURE(cancel, made);
    FakeSource source;
    source.slow = true;
    SaveScreen screen(source, kPackageRow);
    auto& fx = screen.fx;
    push(fx); // DRIFTOS
    fx.settle();
    push(fx); // SAVE
    fx.now += 400;
    fx.settle();
    REQUIRE(source.running_);
    CHECK(shows(fx, "SAVING PACKAGE"));
    CHECK(shows(fx, "CANCEL"));
    if (cancel)
        fx.shell->topPopup()->cancel();
    fx.settle();
    CHECK(source.cancels == (cancel ? 1 : 0));
    CHECK(fx.shell->popupDepth() == (cancel ? 0 : 1));
    source.running_(made ? scr::PackageResult {true, "Saved Groove.driftos"} : scr::PackageResult {false, "It was not saved"});
    fx.settle();
    CHECK(shows(fx, "Saved Groove.driftos") == made); // it was ready just before
    CHECK(shows(fx, "It was not saved") == (! made && ! cancel));
    CHECK(fx.shell->popupDepth() == (! made && ! cancel ? 1 : 0));
}

TEST_CASE("OPEN asks before it installs the plug-ins of a package", "[file-workflows][drift-package]")
{
    FakeSource source;
    source.entries.push_back({"Next", {}, 1, 1, true, {}, "/next.driftos"});
    scr::ProjectView view {&source};
    snapshot::ShellFixture fx;
    fx.views["project"] = &view;
    const auto open = [&] {
        REQUIRE(fx.shell->open("project.open"));
        fx.settle();
        push(fx);
        fx.settle();
        push(fx); // OPEN
        fx.settle();
        REQUIRE(source.opened == 1);
        CHECK(fx.shell->current().id == "home");
    };
    SECTION("nothing to say")
    {
        open();
        CHECK(fx.shell->popupDepth() == 0);
    }
    SECTION("from a release: INSTALL is what the selector takes")
    {
        source.plugins.offered = {"Reverie 0.12.1"};
        source.missingAtOpen = {"kick.wav"};
        open();
        CHECK(shows(fx, "MISSING SAMPLES")); // first
        push(fx);
        fx.settle();
        CHECK(shows(fx, "Reverie 0.12.1"));
        CHECK_FALSE(shows(fx, "trust"));
        CHECK(source.installs == 0);
        push(fx);
        fx.settle();
        CHECK(source.installs == 1);
        CHECK(shows(fx, "Installed Reverie"));
    }
    SECTION("not from a release: it warns, and the selector takes NOT NOW")
    {
        source.plugins.offered = {"Reverie 0.12.1", "Homemade 1"};
        source.plugins.unknown = {"Homemade 1"};
        open();
        CHECK(shows(fx, "Not from a DriftOS release: Homemade 1."));
        push(fx);
        fx.settle();
        CHECK(source.installs == 0);
        CHECK(fx.shell->popupDepth() == 0);
    }
    SECTION("nothing to install: only a note")
    {
        source.plugins.other = {"Reverie 0.12.0 (saved with 0.12.1)"};
        source.plugins.absent = {"Lost"};
        open();
        CHECK(shows(fx, "Your version stays"));
        CHECK(shows(fx, "not in the package: Lost."));
        CHECK_FALSE(shows(fx, "INSTALL"));
        push(fx);
        fx.settle();
        CHECK(source.installs == 0);
        CHECK(fx.shell->popupDepth() == 0);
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
    const auto checkMotion = [](std::uint16_t width, std::uint16_t height) {
        CAPTURE(width, height);
        gui::LoadingWave wave {width, height};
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
    };
    checkMotion(52, 24);
    checkMotion(108, 52);
    checkMotion(280, 96);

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

TEST_CASE("Loading traces stay low, keep a readable centre and fade at both ends", "[loading-wave]")
{
    const auto check = [](std::uint16_t width, std::uint16_t height) {
        gui::LoadingWave wave {width, height};
        gui::DrawList draw;
        for (double ms : {0.0, 375.0, 1500.0, 2750.0, 3984.0})
        {
            CAPTURE(width, height, ms);
            draw.clear();
            wave.draw(draw, gui::tokens::classic, ms, false, {0, 0, float(width), float(height)});
            REQUIRE(draw.commands().size() == 1);
            const auto* image = draw.commands().front().image;
            REQUIRE(image);
            REQUIRE(image->width == width);
            REQUIRE(image->height == height);
            if (width == 280)
            {
                // The scale stays fixed behind the project search trace.
                const auto tick = [&](int x) { return image->pixels[18 * image->stride + x] >> 24; };
                CHECK(tick(20) > tick(30));
                CHECK(tick(30) > 0);
                CHECK(tick(25) == 0);
            }
            const int margin = height / 6;
            unsigned outerPeak = 0;
            for (int x = 0; x < width; ++x)
            {
                unsigned peak = 0;
                for (int y = 0; y < height; ++y)
                {
                    const auto alpha = image->pixels[y * image->stride + x] >> 24;
                    peak = std::max(peak, alpha);
                    if (y < margin || y >= height - margin)
                        outerPeak = std::max(outerPeak, alpha);
                }
                if (x == 0 || x == width - 1)
                    CHECK(peak == 0);
                if (x >= width / 4 && x < 3 * width / 4)
                    CHECK(peak >= 128);
            }
            CHECK(outerPeak < 128);
        }
    };
    check(52, 24);
    check(108, 52);
    check(280, 96);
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

TEST_CASE("DELETE PROJECT shows the loading wave and ignores a second press until Trash finishes",
          "[file-workflows][loading-wave]")
{
    FakeSource source;
    source.entries.push_back({"Long Set", {}, 5, 1, false, {}, "/Long Set"});
    scr::ProjectView view {&source};
    snapshot::ShellFixture fx;
    fx.views["project"] = &view;
    REQUIRE(fx.shell->open("project.delete"));
    fx.settle();
    push(fx);
    fx.settle();
    REQUIRE(shows(fx, "Move Long Set to the Trash?"));
    SECTION("cancel leaves the list alone")
    {
        push(fx);
        fx.settle();
        CHECK(source.removals == 0);
        CHECK_FALSE(fx.shell->topPopup());
        return;
    }
    SECTION("wait for completion")
    {
        const bool ok = GENERATE(false, true);
        turn(fx, 1);
        push(fx);
        fx.settle();
        REQUIRE(source.removed);
        REQUIRE(fx.shell->topPopup());
        CHECK(fx.shell->topPopup()->visibleAt(fx.now));
        CHECK(shows(fx, "MOVING TO TRASH"));
        CHECK(shows(fx, "Long Set"));
        CHECK(fx.shell->topPopup()->dirty(fx.now + 50));
        push(fx);
        fx.settle();
        CHECK(source.removals == 1);
        CHECK(shows(fx, "MOVING TO TRASH"));
        if (ok)
            source.entries.clear();
        source.removed(ok, ok ? "" : "The project changed");
        fx.settle();
        CHECK_FALSE(shows(fx, "MOVING TO TRASH"));
        CHECK(source.scans == 2);
        if (ok)
            CHECK_FALSE(fx.shell->topPopup());
        else
            CHECK(shows(fx, "The project changed"));
    }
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
