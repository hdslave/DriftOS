// AUTOMATION against v1's frame (tests/snapshot/v1/track_motion.dl): track 1, no recorded motion (no "motion" view: NO
// AUTOMATION ON THIS TRACK), MOTION RECORD off, ADD PARAMETER focused, the STEP column at 1 / 16.
#include "snapshot/Screens.h"
#include "snapshot/Snapshot.h"

#include "gui/screens/motion/MotionLanesView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/theme/Theme.h"

#include <array>
#include <string>

namespace
{
bool fillOf(const gui::DrawList& dl, float x, float y, float w, float h)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.x == x && c.rect.y == y && c.rect.w == w && c.rect.h == h)
            return true;
    return false;
}

bool textFits(const gui::DrawList& dl, std::string_view needle, float left, float right)
{
    for (const auto& c : dl.commands())
    {
        if (c.op != gui::DrawCmd::Op::Text || dl.textOf(c) != needle)
            continue;
        const float width = snapshot::measure(c.style, needle);
        const float x0 = c.align == gui::Align::Centre ? c.rect.x - width / 2
                         : c.align == gui::Align::Right ? c.rect.x - width
                                                        : c.rect.x;
        return x0 >= left && x0 + width <= right;
    }
    return false;
}
} // namespace

TEST_CASE("snapshot.track_motion: AUTOMATION is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.motion", "track_motion");
}

// The MOTION RECORD control and the TRACK MENU AUTOMATION bar use one geometry in every skin.
TEST_CASE("snapshot.track_motion: four lanes and the wide MOTION RECORD control fit in every theme", "[snapshot][motion-themes]")
{
    const std::pair<gui::theme::Skin, const char*> skins[] = {
        {gui::theme::Skin::Dark, "dark"},
        {gui::theme::Skin::Light, "light"},
        {gui::theme::Skin::DriftOS, "driftos"},
        {gui::theme::Skin::Classic, "classic"},
    };
    for (const auto& [skin, name] : skins)
    {
        INFO(name);
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;

        std::array<float, 16 * 8 + 1> sweep {};
        for (std::size_t i = 0; i < sweep.size(); ++i)
            sweep[i] = static_cast<float>(i) / static_cast<float>(sweep.size() - 1);
        const gui::screens::MotionLaneRow rows[] = {
            {0, "VOLUME", true, false, 2, sweep, 0}, {1, "PAN", false, false, 2, sweep, 5},
            {2, "SEND AMOUNT", true, true, 2, sweep, 6}, {3, "ATTACK", true, false, 2, sweep, 12},
            {4, "CC3 P1", true, false, 2, sweep},
        };
        const gui::screens::MotionSlot slots[] = {
            {0, "track.volume"}, {5, "track.pan"}, {6, "send.amount"}, {12, "env.attack"},
        };
        gui::screens::MotionView automation;
        automation.slots = slots;
        automation.recordedLanes = 5;
        automation.recordedSteps.set(0);
        automation.recordedSteps.set(15);
        gui::screens::MotionLanesView recorded;
        recorded.rows = rows;
        fx.views["motion"] = &automation;
        fx.views["motion.lanes"] = &recorded;

        REQUIRE(fx.shell->open("track.motion"));
        auto& motion = fx.settle();
        for (int i = 0; i < 4; ++i)
            CHECK(fillOf(motion, 16, 216 + 80.0f * i, 1248, 76)); // 4 lpx between touch rows
        CHECK(textFits(motion, "1–4 / 5", 760, 968));
        CHECK(textFits(motion, "ATTACK", 32, 264));
        CHECK_FALSE(textFits(motion, "CC3 P1", 32, 264));
        CHECK(textFits(motion, "CLEAR PARAMETER", 520, 760));
        CHECK(fillOf(motion, 968, 152, 296, 56));
        CHECK(fillOf(motion, 984, 160, 264, 4)); // the lamp spans the key in every skin, DriftOS included
        CHECK(textFits(motion, "MOTION RECORD: OFF", 968, 968 + 296));
        snapshot::writePpm(snapshot::render(motion),
                           std::string(APP_ARTIFACT_DIR) + "/motion-theme-" + name + "-motion.ppm");

        REQUIRE(fx.shell->open("track.motionLanes"));
        auto& lanes = fx.settle();
        CHECK(textFits(lanes, "1–4 / 5", 760, 968));
        CHECK(fillOf(lanes, 968, 152, 296, 56));
        CHECK(fillOf(lanes, 984, 160, 264, 4));
        CHECK(textFits(lanes, "MOTION RECORD: OFF", 968, 968 + 296));
        snapshot::writePpm(snapshot::render(lanes),
                           std::string(APP_ARTIFACT_DIR) + "/motion-theme-" + name + "-lanes.ppm");

        REQUIRE(fx.shell->open("track.menu"));
        auto& menu = fx.settle();
        CHECK(textFits(menu, "5 PARAMS · 2 STEPS", 164, 392));
        CHECK(fillOf(menu, 32, 544, 1216, 64));
        CHECK(fillOf(menu, 584, 168, 160, 72)); // the header MOTION RECORD key, same slot in every skin
        snapshot::writePpm(snapshot::render(menu),
                           std::string(APP_ARTIFACT_DIR) + "/motion-theme-" + name + "-menu.ppm");
    }
}

TEST_CASE("2000 AUTOMATION shows the same DECAY, DECAY MODE and TUNE as the strip", "[snapshot][mode2000]")
{
    snapshot::ShellFixture fx;
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("project.mode2000", scope, 1);
    fx.values.set("env.release", scope, 57);
    fx.values.set("env.hold", scope, 127);
    fx.values.set("playback.pitch", scope, 7.14f);
    const gui::screens::MotionSlot slots[] = {{1, "env.release"}, {2, "env.hold"}, {3, "playback.pitch"},
                                             {4, "env.decay"}};
    gui::screens::MotionView automation;
    automation.slots = slots;
    automation.lanes = 0b11110;
    fx.views["motion"] = &automation;
    REQUIRE(fx.shell->open("track.motion"));
    const auto& dl = fx.settle();
    for (const auto* text : {"DECAY", "1: 45", "DECAY MODE", "1: START", "TUNE", "1: +71", "DRIFT DECAY", "OFF IN 2000"})
    {
        INFO(text);
        CHECK(textFits(dl, text, 32, 264));
    }
}
