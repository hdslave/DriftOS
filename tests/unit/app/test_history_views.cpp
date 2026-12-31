// UNDO / REDO's list (app/views/frame/HistoryViews.cpp) over real edits: what each step is called, where it says it was
// made, and the values before and after it, while it can be undone, once it is undone and where they are not known; and
// the page's own command, which goes several steps at once.
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"
#include "domain/FrameOps.h"
#include "domain/FxEdits.h"
#include "domain/SceneOps.h"
#include "domain/ModelSlots.h"
#include "domain/PluginState.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "gui/screens/history/HistoryView.h"
#include "model/Project.h"
#include "params/Display.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using params::ParamId;

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    double ms = 0;
    Rig()
    {
        context.bus = &bus;
        bus.setClock([this] { return ms += 5000; }); // edits apart: none joins the one before
        app::frame::registerHistoryViews(router, context);
    }
    const gui::screens::HistoryView& view()
    {
        return *static_cast<const gui::screens::HistoryView*>(router.view(gui::screens::kHistoryView));
    }
    std::string row(std::size_t i)
    {
        const auto& s = view().steps.at(i);
        return s.name + " | " + s.place + " | " + s.change;
    }
    // The rows as a page reads them that has not been open so far.
    std::string fresh(std::size_t i)
    {
        app::UiRouter other;
        app::frame::registerHistoryViews(other, context);
        const auto& s = static_cast<const gui::screens::HistoryView*>(other.view(gui::screens::kHistoryView))->steps.at(i);
        return s.name + " | " + s.place + " | " + s.change;
    }
    bool go(int steps) { return router.command({gui::screens::kHistoryGo, steps}); }
    static base::Scope track(int scene, int t) { return base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {t}); }
    void set(ParamId id, base::Scope at, double v) { REQUIRE(bus.execute(std::make_unique<edit::SetParam>(id, at, v))); }
    const model::Project& p() const { return bus.project(); }
};
edit::StepAt stepAt(int scene, int pattern, int track, int step)
{
    return {base::SceneIndex {scene}, base::PatternIndex {pattern}, base::TrackIndex {track}, static_cast<std::uint8_t>(step)};
}
} // namespace

TEST_CASE("history view: a value's steps say what stood before and after each of them", "[undo][history]")
{
    Rig r;
    CHECK(r.view().steps.empty());
    r.set(ParamId::TrackVolume, Rig::track(0, 2), 90);
    r.set(ParamId::TrackVolume, Rig::track(0, 2), 64);
    r.set(ParamId::TrackVolume, Rig::track(0, 3), 10); // another track's
    r.set(ParamId::TrackVolume, Rig::track(0, 2), 70);
    const auto rows = [&] {
        CHECK(r.row(0) == "VOLUME | SCENE 01 \xC2\xB7 TRACK 3 | 64 \xE2\x86\x92 70");
        CHECK(r.row(1) == "VOLUME | SCENE 01 \xC2\xB7 TRACK 4 | 100 \xE2\x86\x92 10");
        CHECK(r.row(2) == "VOLUME | SCENE 01 \xC2\xB7 TRACK 3 | 90 \xE2\x86\x92 64");
        CHECK(r.row(3) == "VOLUME | SCENE 01 \xC2\xB7 TRACK 3 | 100 \xE2\x86\x92 90");
    };
    CHECK(r.view().undone == 0);
    rows();

    // Undone steps keep their place and their text, wherever NOW stands.
    for (int undone = 1; undone <= 4; ++undone)
    {
        REQUIRE(r.bus.undo());
        CHECK(r.view().undone == undone);
        rows();
    }
    REQUIRE(r.go(3));
    CHECK(r.view().undone == 1);
    CHECK(r.p().scenes[0].tracks[2].volume == 64);
    rows();
    REQUIRE(r.go(-2));
    CHECK(r.p().scenes[0].tracks[2].volume == 90);
    CHECK(r.p().scenes[0].tracks[3].volume == 100);

    // A new edit drops the undone ones.
    r.set(ParamId::TrackVolume, Rig::track(0, 2), 11);
    CHECK(r.view().undone == 0);
    REQUIRE(r.view().steps.size() == 2);
    CHECK(r.row(0) == "VOLUME | SCENE 01 \xC2\xB7 TRACK 3 | 90 \xE2\x86\x92 11");
}

TEST_CASE("history view: a value between a knob's steps reads as its page shows it", "[undo][history]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].ampEnv.attack = 0.123456789; // as an imported file may have it (knob 15.68)
    r.bus.replaceProject(std::move(p));
    r.set(ParamId::EnvAttack, Rig::track(0, 0), 100);
    CHECK(r.row(0) == "ATTACK | SCENE 01 \xC2\xB7 TRACK 1 | 2.0 ms \xE2\x86\x92 3.04 s");
    REQUIRE(r.go(-1));
    CHECK(r.row(0) == "ATTACK | SCENE 01 \xC2\xB7 TRACK 1 | 2.0 ms \xE2\x86\x92 3.04 s");
}

TEST_CASE("history view: a value that a paste replaced is not made up", "[undo][history]")
{
    Rig r;
    r.set(ParamId::TrackVolume, Rig::track(0, 2), 90);
    r.set(ParamId::TrackVolume, Rig::track(0, 4), 33);
    auto track = r.p().scenes[0].tracks[4];
    REQUIRE(r.bus.execute(edit::makeSetValue("PASTE TRACK", domain::trackValue(0, 2), track)));
    r.set(ParamId::TrackVolume, Rig::track(0, 2), 50);
    REQUIRE(r.p().scenes[0].tracks[2].volume == 50);
    const std::string place = "SCENE 01 \xC2\xB7 TRACK 3 | ";
    CHECK(r.row(0) == "VOLUME | " + place + "33 \xE2\x86\x92 50");
    CHECK(r.row(1) == "PASTE TRACK | " + place);
    CHECK(r.row(2) == "VOLUME | SCENE 01 \xC2\xB7 TRACK 5 | 100 \xE2\x86\x92 33");
    CHECK(r.row(3) == "VOLUME | " + place + "FROM 100");
    REQUIRE(r.go(-1));
    CHECK(r.row(0) == "VOLUME | " + place + "33 \xE2\x86\x92 50");
    CHECK(r.row(3) == "VOLUME | " + place + "FROM 100");
    REQUIRE(r.go(-1)); // the paste is undone: what the first edit left is the project's again
    CHECK(r.row(3) == "VOLUME | " + place + "100 \xE2\x86\x92 90");
    CHECK(r.row(0) == "VOLUME | " + place + "33 \xE2\x86\x92 50"); // known since it was read beside the paste
    CHECK(r.fresh(0) == "VOLUME | " + place + "TO 50");
    REQUIRE(r.go(-2));
    CHECK(r.row(0) == "VOLUME | " + place + "33 \xE2\x86\x92 50");
    CHECK(r.row(3) == "VOLUME | " + place + "100 \xE2\x86\x92 90");

    // A page that is open while the edits are made knows them all, also right before the paste.
    r.bus.replaceProject(model::newProject());
    r.set(ParamId::TrackVolume, Rig::track(0, 2), 90);
    CHECK(r.row(0) == "VOLUME | " + place + "100 \xE2\x86\x92 90");
    REQUIRE(r.bus.execute(edit::makeSetValue("PASTE TRACK", domain::trackValue(0, 2), track)));
    CHECK(r.row(1) == "VOLUME | " + place + "100 \xE2\x86\x92 90");
    CHECK(r.fresh(1) == "VOLUME | " + place + "FROM 100");
}

TEST_CASE("history view: nor is one that a scene replaced", "[undo][history]")
{
    Rig r;
    r.set(ParamId::TrackVolume, Rig::track(1, 2), 90);
    REQUIRE(domain::toggleStep(r.bus, {1, 0, 2}, 3, model::Trig::Full));
    REQUIRE(domain::selectFxType(r.bus, 0, 1, 2, model::EffectType::Chorus));
    r.set(ParamId::TrackVolume, Rig::track(4, 2), 80);
    REQUIRE(r.bus.execute(domain::scenes::copySceneTo(r.p(), 0, 1)));
    CHECK(r.view().steps[0].place == "SCENE 02");
    CHECK(r.view().steps[1].change == "100 \xE2\x86\x92 80"); // another scene's
    CHECK(r.view().steps[2].change.empty());
    CHECK(r.view().steps[3].change.empty());
    CHECK(r.view().steps[4].change == "FROM 100");
    REQUIRE(r.go(-1));
    CHECK(r.view().steps[2].change == "NONE \xE2\x86\x92 CHORUS");
    CHECK(r.view().steps[3].change == "OFF \xE2\x86\x92 ON");
    CHECK(r.view().steps[4].change == "100 \xE2\x86\x92 90");
}

TEST_CASE("history view: steps, locks and groups of them", "[undo][history]")
{
    Rig r;
    const domain::TrackPattern at {0, 1, 2};
    REQUIRE(domain::toggleStep(r.bus, at, 12, model::Trig::Full));
    CHECK(r.row(0) == "STEP | SCENE 01 \xC2\xB7 PATTERN 02 \xC2\xB7 TRACK 3 \xC2\xB7 STEP 13 | OFF \xE2\x86\x92 ON");
    auto cell = r.p().scenes[0].patterns[1].cells[2][12];
    cell.trig = model::Trig::Half;
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(stepAt(0, 1, 2, 12), cell)));
    CHECK(r.row(0) == "STEP | SCENE 01 \xC2\xB7 PATTERN 02 \xC2\xB7 TRACK 3 \xC2\xB7 STEP 13 | FULL \xE2\x86\x92 HALF");
    const int velocity = cell.velocity;
    cell.velocity = 40;
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(stepAt(0, 1, 2, 12), cell)));
    CHECK(r.view().steps[0].change == "VEL " + std::to_string(velocity) + " \xE2\x86\x92 40");

    const auto pan = params::spec(ParamId::TrackPan).lockSlot.value();
    const auto lock = [&](std::optional<double> v) {
        REQUIRE(r.bus.execute(std::make_unique<edit::SetStepLock>(
            stepAt(0, 1, 2, 12), pan, v ? std::optional(edit::SetStepLock::Lock {.value = *v}) : std::nullopt)));
    };
    lock(20);
    lock(-7);
    CHECK(r.view().steps[1].name == "PAN LOCK");
    CHECK(r.view().steps[1].place == "SCENE 01 \xC2\xB7 PATTERN 02 \xC2\xB7 TRACK 3 \xC2\xB7 STEP 13");
    const auto first = r.view().steps[1].change, second = r.view().steps[0].change;
    CHECK(first.starts_with("NO LOCK \xE2\x86\x92 "));
    CHECK(second.starts_with(first.substr(std::string_view("NO LOCK \xE2\x86\x92 ").size()) + " \xE2\x86\x92 "));
    lock(std::nullopt);
    CHECK(r.view().steps[0].change.ends_with(" \xE2\x86\x92 NO LOCK"));

    // A step cleared with its locks is one step's edit.
    lock(20);
    REQUIRE_FALSE(domain::toggleStep(r.bus, at, 12, model::Trig::Full)); // it is off
    CHECK(r.row(0) == "STEP | SCENE 01 \xC2\xB7 PATTERN 02 \xC2\xB7 TRACK 3 \xC2\xB7 STEP 13 | HALF \xE2\x86\x92 OFF");
    CHECK(r.view().steps[1].change == first); // … and the lock before it still says what it did
    REQUIRE(r.bus.undo());
    CHECK(r.row(0) == "STEP | SCENE 01 \xC2\xB7 PATTERN 02 \xC2\xB7 TRACK 3 \xC2\xB7 STEP 13 | HALF \xE2\x86\x92 OFF");

    // A pass: the steps it wrote, on how many tracks.
    r.bus.beginGroup("RECORD");
    REQUIRE(r.view().recording);
    REQUIRE(r.view().undone == 1);
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(stepAt(0, 0, 0, 0), cell)));
    CHECK(r.view().undone == 0); // its first edit drops the undone step
    const auto changes = r.view().changes;
    for (int t = 0; t < 3; ++t)
        for (int s = 0; s < 4; ++s)
        {
            REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(stepAt(0, 0, t, s), cell)));
            REQUIRE(r.bus.execute(std::make_unique<edit::SetStepLock>(stepAt(0, 0, t, s), pan, edit::SetStepLock::Lock {})));
        }
    CHECK(r.view().recording);
    CHECK(r.view().changes == changes); // the pass is not a step yet: the page rests
    CHECK_FALSE(r.go(-1)); // no step runs into an open pass, and the pass stays open
    CHECK(r.bus.inGroup());
    r.bus.endGroup();
    CHECK_FALSE(r.view().recording);
    CHECK(r.row(0) == "RECORD | SCENE 01 \xC2\xB7 PATTERN 01 \xC2\xB7 3 TRACKS | 12 STEPS");
}

TEST_CASE("history view: a value changed twice in one step reads from the first to the last", "[undo][history]")
{
    Rig r;
    r.set(ParamId::TrackPan, Rig::track(0, 5), 1);
    r.set(ParamId::TrackVolume, Rig::track(0, 0), 10);
    r.bus.beginGroup("RECORD");
    r.set(ParamId::TrackVolume, Rig::track(0, 0), 20);
    r.set(ParamId::TrackPan, Rig::track(0, 0), 5);
    r.set(ParamId::TrackVolume, Rig::track(0, 0), 30);
    r.bus.endGroup();
    r.set(ParamId::TrackVolume, Rig::track(0, 0), 40);
    const auto rows = [&] {
        CHECK(r.view().steps.at(0).change == "30 \xE2\x86\x92 40");
        CHECK(r.row(1) == "RECORD | SCENE 01 \xC2\xB7 TRACK 1 | 3 CHANGES");
        CHECK(r.view().steps.at(2).change == "100 \xE2\x86\x92 10");
        CHECK(r.fresh(0).ends_with("| 30 \xE2\x86\x92 40"));
        CHECK(r.fresh(2).ends_with("| 100 \xE2\x86\x92 10"));
    };
    rows();
    for (int i = 0; i < 4; ++i)
    {
        REQUIRE(r.bus.undo());
        rows();
    }
}

TEST_CASE("history view: effects say the device, its knob and its setting", "[undo][history]")
{
    Rig r;
    constexpr int kFx1 = static_cast<int>(base::insertFxSlot(0));
    REQUIRE(domain::selectFxType(r.bus, kFx1, 0, 2, model::EffectType::Chorus));
    const auto place = "SCENE 01 \xC2\xB7 TRACK 3 \xC2\xB7 FX1 ";
    INFO(r.row(0));
    CHECK(r.view().steps[0].change == "NONE \xE2\x86\x92 CHORUS");
    REQUIRE(domain::setFxKnob(r.bus, kFx1, 0, 2, 0, 0.25));
    CHECK(r.view().steps[0].place == std::string(place) + "CHORUS");
    const auto turned = r.view().steps[0].change;
    CAPTURE(turned, r.view().steps[0].name);
    CHECK(turned.find(" \xE2\x86\x92 ") != std::string::npos);
    REQUIRE(domain::setFxBypass(r.bus, kFx1, 0, 2, true));
    CHECK(r.view().steps[0].change == "BYPASS ON");
    REQUIRE(domain::setFxKnobs(r.bus, kFx1, 0, 2, std::vector<domain::FxKnobEdit> {{0, 0.5}, {1, 0.75}}));
    CHECK(r.view().steps[0].change == "2 KNOBS");
    CHECK(r.view().steps[2].change == turned);
    REQUIRE(domain::selectFxType(r.bus, kFx1, 0, 2, model::EffectType::InsertDelay));
    CHECK(r.view().steps[0].change == "CHORUS \xE2\x86\x92 DELAY");
    CHECK(r.view().steps[3].change == turned); // still that device's knob
    CHECK(r.view().steps[3].place == std::string(place) + "CHORUS");
    REQUIRE(r.go(-5));
    CHECK(r.view().steps[0].change == "CHORUS \xE2\x86\x92 DELAY");
    CHECK(r.view().steps[3].change == turned);
    CHECK(r.view().steps[4].change == "NONE \xE2\x86\x92 CHORUS");
}

TEST_CASE("history view: an insert's knob as a parameter of its track, and its lock", "[undo][history]")
{
    Rig r;
    constexpr int kFx2 = static_cast<int>(base::insertFxSlot(1));
    REQUIRE(domain::selectFxType(r.bus, kFx2, 0, 2, model::EffectType::Chorus));
    REQUIRE(domain::setFxKnob(r.bus, kFx2, 0, 2, 0, 0.25));
    const auto knob = r.view().steps[0];
    const auto id = params::fxParamId(1, 0);
    r.set(id, Rig::track(0, 2), 0.5);
    r.set(id, Rig::track(0, 2), 0.75);
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepLock>(stepAt(0, 0, 2, 0), params::spec(id).lockSlot.value(),
                                                             edit::SetStepLock::Lock {.value = 0.5})));
    CHECK(r.row(0) == "RATE LOCK | SCENE 01 \xC2\xB7 PATTERN 01 \xC2\xB7 TRACK 3 \xC2\xB7 STEP 1 \xC2\xB7 FX2 CHORUS | NO LOCK \xE2\x86\x92 5.0 Hz");
    CHECK(r.row(1) == "RATE | SCENE 01 \xC2\xB7 TRACK 3 \xC2\xB7 FX2 CHORUS | 5.0 Hz \xE2\x86\x92 7.5 Hz");
    CHECK(r.row(2) == "RATE | SCENE 01 \xC2\xB7 TRACK 3 \xC2\xB7 FX2 CHORUS | 2.6 Hz \xE2\x86\x92 5.0 Hz");
    CHECK(knob.name == "RATE");
    CHECK(knob.place == r.view().steps[1].place);
    CHECK(knob.change.ends_with(" \xE2\x86\x92 2.6 Hz"));
    CHECK(r.view().steps[3].change == knob.change);
    CHECK(r.fresh(3) == "RATE | " + knob.place + " | "); // the whole effect's step cannot be read against one knob's
    REQUIRE(r.go(-3));
    CHECK(r.fresh(3) == "RATE | " + knob.place + " | " + knob.change);
    r.bus.beginGroup("RECORD");
    r.set(id, Rig::track(0, 2), 0.5);
    r.bus.endGroup();
    CHECK(r.fresh(1) == "RATE | " + knob.place + " | "); // nor in a pass
}

TEST_CASE("history view: the page's command stops where a step may not run", "[undo][history]")
{
    Rig r;
    CHECK_FALSE(r.go(-1));
    CHECK_FALSE(r.go(1));
    for (int i = 1; i <= 5; ++i)
        r.set(ParamId::TrackVolume, Rig::track(0, 0), i);
    CHECK_FALSE(r.go(0));
    const auto changes = r.view().changes;
    CHECK(r.view().changes == changes); // nothing new: the page rests
    r.bus.setGuard([](const edit::Command& c) {
        return c.kind() == edit::CommandKind::SetParam && static_cast<const edit::SetParam&>(c).value() == 2;
    });
    CHECK_FALSE(r.go(-5)); // the step back to 2 is refused
    CHECK(r.p().scenes[0].tracks[0].volume == 3);
    CHECK(r.view().undone == 2);
    CHECK(r.view().changes > changes);
    r.bus.setGuard(nullptr);
    CHECK_FALSE(r.go(3)); // two are left
    CHECK(r.p().scenes[0].tracks[0].volume == 5);
}

TEST_CASE("history view: whole scenes, patterns and the project's own settings", "[undo][history]")
{
    Rig r;
    r.set(ParamId::TrackVolume, Rig::track(3, 0), 1);
    REQUIRE(domain::toggleStep(r.bus, {2, 0, 5}, 0, model::Trig::Full));
    REQUIRE(domain::shiftSteps(r.bus, {2, 0, 5}, -1, 1));
    CHECK(r.view().steps[0].place == "SCENE 03 \xC2\xB7 PATTERN 01");
    CHECK(r.view().steps[1].change.empty()); // the shift moved the step on: its other side is not known
    r.bus.replaceProject(model::newProject());
    CHECK(r.view().steps.empty());
}

TEST_CASE("history view: an insert's knob and lock belong to the device they were made with", "[undo][history]")
{
    Rig r;
    constexpr int kFx2 = static_cast<int>(base::insertFxSlot(1));
    const auto id = params::fxParamId(1, 0);
    const auto lock = [&](double v) {
        REQUIRE(r.bus.execute(std::make_unique<edit::SetStepLock>(stepAt(0, 0, 2, 0), params::spec(id).lockSlot.value(),
                                                                 edit::SetStepLock::Lock {.value = v})));
    };
    const std::string track = "SCENE 01 \xC2\xB7 TRACK 3 \xC2\xB7 FX2";
    const std::string step = "SCENE 01 \xC2\xB7 PATTERN 01 \xC2\xB7 TRACK 3 \xC2\xB7 STEP 1 \xC2\xB7 FX2";
    REQUIRE(domain::selectFxType(r.bus, kFx2, 0, 2, model::EffectType::Chorus));
    r.set(id, Rig::track(0, 2), 0.5);
    lock(0.75);
    REQUIRE(domain::selectFxType(r.bus, kFx2, 0, 2, model::EffectType::InsertDelay));
    const std::string locked = "RATE LOCK | " + step + " CHORUS | NO LOCK \xE2\x86\x92 7.5 Hz";
    CHECK(r.fresh(1) == locked);
    CHECK(r.fresh(2).starts_with("RATE | " + track + " CHORUS | ")); // its value before went with the device's own
    CHECK(r.row(1) == locked);
    REQUIRE(domain::selectFxType(r.bus, kFx2, 0, 2, model::EffectType::Off));
    CHECK(r.fresh(2) == locked);
    for (int i = 0; i < 5; ++i)
    {
        REQUIRE(r.go(-1));
        CAPTURE(i);
        CHECK(r.fresh(2) == locked);
    }
    CHECK(r.fresh(3) == "RATE | " + track + " CHORUS | TO 5.0 Hz");
    REQUIRE(r.go(3));

    // Another device of the same place since, or a whole other track: which one it was is not known.
    REQUIRE(r.bus.execute(edit::makeSetValue("PASTE TRACK", domain::trackValue(0, 2), r.p().scenes[0].tracks[5])));
    CHECK(r.view().steps.size() == 4);
    CHECK(r.fresh(1) == std::string(params::forLock(params::spec(id).lockSlot.value())->label) + " LOCK | " + step + " | ");
}

TEST_CASE("history view: times and speeds read as their pages show them, synced or not", "[undo][history]")
{
    Rig r;
    const auto at = Rig::track(0, 0);
    r.set(ParamId::EnvRelease, at, 100);
    const auto free = r.view().steps[0].change;
    CHECK(free.ends_with(" s"));
    r.set(ParamId::EnvSync, at, 1);
    r.set(ParamId::EnvRelease, at, 40);
    const auto synced = r.view().steps[0].change;
    char from[32] {}, to[32] {};
    namespace env = params::display::ampenv;
    const auto& p = r.p();
    const bool stock = (p.settings.stockPlayback && ! p.settings.mode2000) || p.stockEnvelopeTiming(0);
    env::formatEnvTime(env::EnvStage::Release, 100, true, from, sizeof from, stock, p.settings.tempo);
    env::formatEnvTime(env::EnvStage::Release, 40, true, to, sizeof to, stock, p.settings.tempo);
    CHECK(synced == std::string(from) + " \xE2\x86\x92 " + to);
    CHECK(r.view().steps[2].change == free); // made before SYNC was on
    CHECK(r.fresh(2).ends_with(free));
    r.set(ParamId::EnvSync, at, 0);
    CHECK(r.fresh(1).ends_with(synced));

    r.set(ParamId::LfoSpeed, at, 64);
    const auto speed = r.view().steps[0].change;
    r.set(ParamId::LfoSync, at, 1);
    r.set(ParamId::LfoSpeed, at, 0);
    namespace lfo = params::display::lfo;
    const auto division = [](float v) {
        return std::string(lfo::divisions(lfo::SyncTable::Steps)[static_cast<std::size_t>(lfo::syncDivisionIndex(v))].label);
    };
    CHECK(r.view().steps[0].change == division(64) + " \xE2\x86\x92 " + division(0));
    CHECK(r.view().steps[2].change == speed);
    CHECK(r.fresh(2).ends_with(speed));

    // The SOUND MODE of the moment counts too: 2000 MODE has times of its own for a SAMPLE track.
    const auto mode = [&](ParamId id, bool on) { r.set(id, base::Scope::project(), on ? 1 : 0); };
    r.bus.replaceProject(model::newProject());
    r.set(ParamId::EnvAttack, at, 60);
    const auto now = r.row(0);
    mode(ParamId::ProjectStockPlayback, true);
    r.set(ParamId::EnvAttack, at, 0);
    const auto asStock = r.row(0);
    CHECK(asStock.ends_with("1.00 s \xE2\x86\x92 0 ms"));
    CHECK_FALSE(now.ends_with("1.00 s"));
    mode(ParamId::ProjectMode2000, true);
    r.set(ParamId::EnvAttack, at, 10);
    CHECK(r.view().steps[0].change.empty());
    CHECK(r.fresh(4) == now);
    CHECK(r.fresh(2) == asStock);
    r.set(ParamId::TrackType, at, static_cast<double>(model::TrackType::Plugin));
    CHECK(r.fresh(1).ends_with(" | ")); // it was a SAMPLE track then
    r.set(ParamId::ProjectMode2000, base::Scope::project(), 0);
    r.set(ParamId::ProjectStockPlayback, base::Scope::project(), 0);
    CHECK(r.fresh(7) == now);
    CHECK(r.fresh(5) == asStock);
    CHECK(r.fresh(3).ends_with(" | "));
    CHECK(r.row(7) == now);
    CHECK(r.row(5) == asStock);
}

TEST_CASE("history view: the tempo and MASTER with scenes of their own", "[undo][history]")
{
    Rig r;
    const auto scene = base::Scope::ofScene(base::SceneIndex {1});
    r.set(ParamId::ProjectTempo, base::Scope::project(), 90);
    const auto known = r.fresh(0);
    CHECK(known.starts_with("BPM | PROJECT | 1"));
    CHECK(known.find(" \xE2\x86\x92 90") != std::string::npos);
    REQUIRE(r.bus.execute(domain::scenes::setCurrent(r.p(), 3, 0))); // a scene without one changes no tempo
    CHECK(r.fresh(0) == known);
    r.set(ParamId::SceneBpm, scene, 140);
    CHECK(r.fresh(1) == known);
    CHECK(r.row(1) == known);
    const auto changes = r.view().changes;
    REQUIRE(r.bus.execute(domain::scenes::setCurrent(r.p(), 1, 0))); // sets the tempo, and that is no step
    REQUIRE(r.p().settings.tempo == 140);
    CHECK(r.view().changes == changes); // the page keeps the step that is picked
    CHECK(r.row(1) == known);
    CHECK(r.fresh(1).starts_with("BPM | PROJECT | FROM 1"));
    r.set(ParamId::ProjectTempo, base::Scope::project(), 100);
    CHECK(r.fresh(0).starts_with("BPM | PROJECT | 140"));
    CHECK(r.fresh(2).starts_with("BPM | PROJECT | FROM 1"));
    REQUIRE(r.go(-2)); // the scene's BPM is gone, the tempo it set is not
    REQUIRE(r.p().settings.tempo == 140);
    CHECK(r.fresh(2).starts_with("BPM | PROJECT | FROM 1"));
    REQUIRE(r.go(2));
    REQUIRE(r.go(-3));
    CHECK(r.fresh(2).starts_with("BPM | PROJECT | 1")); // as it is undone and redone now
    REQUIRE(r.go(1));

    // In a pass too.
    r.bus.replaceProject(model::newProject());
    r.set(ParamId::SceneBpm, scene, 140);
    r.bus.beginGroup("RECORD");
    r.set(ParamId::ProjectTempo, base::Scope::project(), 130);
    REQUIRE(r.bus.execute(domain::scenes::setCurrent(r.p(), 1, 0)));
    r.bus.endGroup();
    CHECK(r.view().steps[0].change.starts_with("FROM "));
    r.set(ParamId::ProjectTempo, base::Scope::project(), 100);
    CHECK(r.view().steps[0].change.starts_with("140"));
    r.bus.beginGroup("RECORD"); // one that writes nothing
    REQUIRE(r.bus.execute(domain::scenes::setCurrent(r.p(), 0, 0)));
    REQUIRE(r.bus.execute(domain::scenes::setCurrent(r.p(), 1, 0)));
    r.bus.endGroup();
    r.set(ParamId::ProjectTempo, base::Scope::project(), 110);
    CHECK(r.view().steps[0].change.starts_with("140"));

    r.set(ParamId::SceneMasterVolume, scene, 80);
    CHECK(r.view().steps[0].change == "PROJECT \xE2\x86\x92 80");
}

TEST_CASE("history view: a row follows a step that still grows", "[undo][history]")
{
    Rig r;
    r.bus.setClock([&r] { return r.ms += 10; }); // a knob being turned: its edits join
    const auto at = Rig::track(0, 0);
    r.set(ParamId::TrackVolume, at, 95);
    CHECK(r.view().steps[0].change == "100 \xE2\x86\x92 95");
    r.set(ParamId::TrackVolume, at, 90);
    REQUIRE(r.view().steps.size() == 1);
    CHECK(r.view().steps[0].change == "100 \xE2\x86\x92 90");
    // Another knob there and back leaves no step, and the first one goes on in its own.
    r.set(ParamId::TrackPan, at, 1);
    CHECK(r.view().steps.at(1).change == "100 \xE2\x86\x92 90");
    r.set(ParamId::TrackPan, at, 0);
    r.set(ParamId::TrackVolume, at, 80);
    REQUIRE(r.view().steps.size() == 1);
    CHECK(r.view().steps[0].change == "100 \xE2\x86\x92 80");
    // What it left is known although the next edit replaces all of the track.
    auto track = r.p().scenes[0].tracks[4];
    REQUIRE(r.bus.execute(edit::makeSetValue("PASTE TRACK", domain::trackValue(0, 0), track)));
    CHECK(r.view().steps.at(1).change == "100 \xE2\x86\x92 80");
}

TEST_CASE("history view: recorded samples and names hide no value", "[undo][history]")
{
    Rig r;
    const auto at = Rig::track(0, 0);
    r.set(ParamId::ProjectTempo, base::Scope::project(), 90);
    r.set(ParamId::EnvAttack, at, 60);
    r.set(ParamId::TrackVolume, at, 60);
    r.set(ParamId::SceneMasterVolume, base::Scope::ofScene(base::SceneIndex {0}), 60);
    const auto tempo = r.fresh(3), attack = r.fresh(2), volume = r.fresh(1), master = r.fresh(0);
    REQUIRE(r.bus.execute(domain::scenes::renameScene(r.p(), 0, "INTRO")));
    model::SampleRef sample;
    sample.id = "s1";
    REQUIRE(r.bus.execute(edit::makeSetValue("SAMPLE", domain::samplePoolValue(), std::vector {sample})));
    CHECK(r.fresh(5) == tempo);
    CHECK(r.fresh(4) == attack);
    CHECK(r.fresh(3) == volume);
    CHECK(r.fresh(2) == master);
    CHECK(tempo.find("\xE2\x86\x92") != std::string::npos);
}

TEST_CASE("history view: a pass being recorded changes no row", "[undo][history]")
{
    Rig r;
    const auto pan = params::spec(ParamId::TrackPan).lockSlot.value();
    const auto write = [&](double v) {
        REQUIRE(r.bus.execute(std::make_unique<edit::SetStepLock>(stepAt(0, 0, 0, 0), pan, edit::SetStepLock::Lock {.value = v})));
    };
    r.set(ParamId::TrackVolume, Rig::track(0, 0), 90);
    write(20);
    const auto volume = r.row(1), lock = r.row(0);
    REQUIRE(volume.ends_with("100 \xE2\x86\x92 90"));
    r.bus.beginGroup("RECORD");
    for (int v = 0; v < 3; ++v)
    {
        r.set(ParamId::TrackVolume, Rig::track(0, 0), 10 + v);
        write(-20 - v);
    }
    CHECK(r.row(1) == volume);
    CHECK(r.row(0) == lock);
    CHECK(r.fresh(1) == volume);
    CHECK(r.fresh(0) == lock);
    r.bus.endGroup();
    CHECK(r.row(2) == volume);
    CHECK(r.row(1) == lock);
}

TEST_CASE("history view: a step is called what the player did, undone or not", "[undo][history]")
{
    Rig r;
    r.bus.setInstrumentCheck([](const edit::InstrumentTracks&) { return true; }); // the host may wake it
    REQUIRE(r.bus.execute(domain::plugins::setFrozenLoop(0, 3, model::FrozenLoop {})));
    REQUIRE(r.bus.execute(domain::plugins::setFrozenLoop(0, 3, std::nullopt)));
    const auto rows = [&] {
        CHECK(r.row(0) == "UNFREEZE PLUGIN | SCENE 01 \xC2\xB7 TRACK 4 | ");
        CHECK(r.row(1) == "FREEZE PLUGIN | SCENE 01 \xC2\xB7 TRACK 4 | ");
    };
    rows();
    for (const int steps : {-1, -1, 2, -2})
    {
        REQUIRE(r.go(steps));
        rows();
    }
}
