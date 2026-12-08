// MIDI FX through app::UiRouter (app/views/track/MidiFx.cpp): the view "midiFx.slots" follows the model of the
// selected track; the commands edit it through the CommandBus (one undo step each, a slot's knob turns coalesced),
// refuse what does not apply, and run FREEZE TO PATTERN (refusals, the report, the next empty pattern or the shown
// one). No shell: the selection is the project's current scene / pattern and track 1.
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "edit/CommandBus.h"
#include "gui/screens/midifx/MidiFxView.h"
#include "model/Project.h"
#include "params/MidiFx.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

#include <string_view>

namespace fxp = params::midifx;
using gui::screens::MidiFxSlotsView;

namespace
{
struct Area
{
    edit::CommandBus bus;
    app::AppContext ctx;
    app::UiRouter router;
    Area() : bus(model::newProject())
    {
        ctx.bus = &bus;
        app::registerTrackArea(router, ctx);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    const MidiFxSlotsView& view() const
    {
        const auto* v = static_cast<const MidiFxSlotsView*>(router.view(gui::screens::kMidiFxView));
        REQUIRE(v != nullptr);
        return *v;
    }
    model::Project& edit() { return const_cast<model::Project&>(bus.project()); } // test set-up only
};

constexpr int kEcho = static_cast<int>(fxp::Type::Echo), kPitch = static_cast<int>(fxp::Type::Pitch);
} // namespace

TEST_CASE("midi fx area: the view follows the track; the commands edit it, one undo step each", "[app][midi-fx]")
{
    Area a;
    CHECK_FALSE(a.view().takes); // a SAMPLE track
    CHECK_FALSE(a.cmd("midiFx.setType", 0, kEcho));
    a.edit().scenes[0].tracks[0].type = model::TrackType::Midi;
    const auto before = a.bus.project();
    CHECK(a.view().takes);
    CHECK(a.view().freezable);
    const auto c0 = a.view().changes;

    REQUIRE(a.cmd("midiFx.setType", 1, kEcho));
    CHECK(a.view().slots[1].type == kEcho);
    CHECK(a.view().slots[1].values == fxp::defaults(fxp::Type::Echo));
    CHECK(a.view().changes != c0);
    REQUIRE(a.cmd("midiFx.setValue", 1, fxp::echo::Repeats, 5));
    REQUIRE(a.cmd("midiFx.setValue", 1, fxp::echo::Repeats, 7));
    CHECK(a.view().slots[1].values[fxp::echo::Repeats] == 7);
    CHECK_FALSE(a.cmd("midiFx.setValue", 0, 0, 1)); // an empty slot
    REQUIRE(a.cmd("midiFx.toggleBypass", 1));
    CHECK(a.view().slots[1].bypass);
    CHECK_FALSE(a.cmd("midiFx.toggleBypass", 2)); // empty
    REQUIRE(a.cmd("midiFx.togglePatternOff"));
    CHECK(a.view().patternOff);
    CHECK(a.bus.project().scenes[0].patterns[0].midiFxOff[0]);

    REQUIRE(a.cmd("midiFx.select", 2));
    CHECK(a.view().selected == 2);
    CHECK_FALSE(a.cmd("midiFx.select", 3));
    CHECK(a.view().selected == 2);

    for (int i = 0; i < 4; ++i) // OFF, BYPASS, both REPEATS turns, NOTE ECHO
        REQUIRE(a.bus.undo());
    CHECK(a.bus.project() == before);

    // A PLUGIN track takes MIDI FX but does not freeze them.
    a.edit().scenes[0].tracks[0].type = model::TrackType::Plugin;
    CHECK(a.view().takes);
    CHECK_FALSE(a.view().freezable);
    REQUIRE(a.cmd("midiFx.setType", 0, kPitch));
    CHECK_FALSE(a.cmd("midiFx.freeze"));
    CHECK(a.view().freeze.why == "MIDI / EXTERNAL SYNTH TRACKS ONLY");
}

TEST_CASE("midi fx area: FREEZE TO PATTERN reports, refuses, and replaces the shown pattern on request",
          "[app][midi-fx][freeze]")
{
    Area a;
    auto& p = a.edit();
    p.settings.tempo = 120.0;
    auto& t = p.scenes[0].tracks[0];
    t.type = model::TrackType::Midi;
    t.midi.velocity = 0;
    for (int s = 0; s < 16; s += 4)
        p.scenes[0].patterns[0].cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    CHECK_FALSE(a.cmd("midiFx.freeze"));
    CHECK(a.view().freeze.why == "NO MIDI FX ON THIS TRACK");

    REQUIRE(a.cmd("midiFx.setType", 0, kPitch));
    REQUIRE(a.cmd("midiFx.setValue", 0, fxp::pitch::Transpose, 5));
    const auto before = a.bus.project();
    REQUIRE(a.cmd("midiFx.freeze"));
    const auto& f = a.view().freeze;
    CHECK(f.source == 0);
    CHECK(f.target == 1);
    REQUIRE(f.lines.size() >= 4);
    CHECK(f.lines.front() == "TRACK 1 TO PATTERN 2");
    CHECK(f.lines[2] == "4 NOTES ON 4 STEPS");
    CHECK(f.lines.back() == "MIDI FX OFF IN PATTERN 2");
    CHECK(a.bus.project().scenes[0].patterns[1].midiFxOff[0]);
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project() == before);

    // No empty pattern: refused with the offer; a = 1 writes the shown pattern itself.
    for (int q = 1; q < base::kPatterns; ++q)
        a.edit().scenes[0].patterns[static_cast<std::size_t>(q)].cells[9][0].trig = model::Trig::Full;
    CHECK_FALSE(a.cmd("midiFx.freeze"));
    CHECK(a.view().freeze.noEmptyPattern);
    REQUIRE(a.cmd("midiFx.freeze", 1));
    CHECK(a.view().freeze.target == 0);
    CHECK(a.view().freeze.lines.front() == "TRACK 1 TO PATTERN 1 (REPLACED)");
    CHECK(a.view().patternOff);
}

TEST_CASE("midi fx area: FREEZE TO PATTERN over several passes says a chain it starts follows sooner",
          "[app][midi-fx][freeze][follow]")
{
    Area a;
    auto& p = a.edit();
    p.settings.tempo = 120.0;
    auto& t = p.scenes[0].tracks[0];
    t.type = model::TrackType::Midi;
    for (int s = 0; s < 16; s += 4)
        p.scenes[0].patterns[0].cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    p.scenes[0].patterns[0].follow = {model::FollowAction::Next, 8}; // 8 plays: 2 of the frozen pattern's
    REQUIRE(a.cmd("midiFx.setType", 0, static_cast<int>(fxp::Type::Velocity)));
    REQUIRE(a.cmd("midiFx.setValue", 0, fxp::velocity::Random, 40)); // a new velocity every pass
    REQUIRE(a.cmd("midiFx.freeze"));
    const auto& lines = a.view().freeze.lines;
    REQUIRE(lines.size() >= 2);
    REQUIRE(lines[1] == "64 STEPS (4 PASSES)");
    CHECK(std::find(lines.begin(), lines.end(), "FOLLOW COUNT DIVIDED BY 4 (CHAIN: 4X SOONER)") != lines.end());
}
