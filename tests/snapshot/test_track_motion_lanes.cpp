// The same automation grid shows recorded takes and focuses one take across all four rows.
#include "snapshot/Snapshot.h"
#include "gui/screens/motion/ClipEditor.h"
#include "gui/core/Touch.h"
#include "gui/theme/Theme.h"
#include "snapshot/Screens.h"

#include "gui/screens/motion/MotionLanesView.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace
{
constexpr int kSamples = 16 * 8 + 1;
} // namespace

TEST_CASE("snapshot.track_motionLanes: recorded clips focus and return to their grid", "[snapshot][clip-focus]")
{
    static std::array<float, kSamples> sweep {}, plateaus {}, triangle {};
    for (int i = 0; i < kSamples; ++i)
    {
        const float step = static_cast<float>(i) / 8.0f;
        sweep[static_cast<std::size_t>(i)] = std::min(1.0f, step / 4.0f);
        plateaus[static_cast<std::size_t>(i)] = step < 8.0f ? 0.25f : 0.75f;
        triangle[static_cast<std::size_t>(i)] = 1.0f - std::fabs(std::fmod(step, 8.0f) - 4.0f) / 4.0f;
    }
    static const gui::screens::MotionLaneRow rows[] = {
        {0, "VOLUME", true, false, 2, sweep},
        {2, "FX1 KNOB 2", false, false, 2, plateaus},
        {3, "CC2 P1", true, true, 9, triangle},
    };
    struct Takes final : gui::screens::ClipSource
    {
        int count() const override { return 3; }
        gui::screens::ClipRow row(int i) const override
        {
            const auto& lane = rows[static_cast<unsigned>(i)];
            gui::screens::ClipRow out;
            out.curve = lane.curve;
            out.name = lane.name;
            out.device = "MOTION";
            out.available = true;
            out.recording = lane.recording;
            out.enabled = lane.on;
            for (int j = 0; j < 16; j += 2)
            {
                out.points[static_cast<unsigned>(j)].value = lane.curve[static_cast<unsigned>(j * 8)];
                ++out.count;
            }
            return out;
        }
        void edit(int, int, Action, int, unsigned) const override {}
    } takes;
    gui::screens::MotionLanesView view;
    view.clips = &takes;
    view.track = 0;
    view.length = 16;
    view.rows = rows;
    snapshot::ShellFixture fx;
    fx.views["motion.lanes"] = &view;
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->open("track.motion"));
    const auto has = [&](std::string_view name) {
        const auto& dl = fx.settle();
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == name;
        });
    };
    CHECK(has("FOCUS"));
    CHECK(has("VOLUME"));
    CHECK(has("FX1 KNOB 2"));
    CHECK(has("CC2 P1"));
    CHECK(has("OFF"));
    const auto picture = [&](std::string name) {
        snapshot::writePpm(snapshot::render(fx.settle(), 800, 480),
                           std::string(APP_ARTIFACT_DIR) + "/automation-" + name + ".ppm");
    };
    picture("grid");
    const auto push = [&] {
        fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, fx.now += 10);
    };
    push();
    CHECK(has("GRID"));
    CHECK(has("STEP 01"));
    CHECK(has("100%"));
    CHECK_FALSE(has("FX1 KNOB 2"));
    picture("focus");
    fx.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, fx.now += 10);
    CHECK(has("2 / 3"));
    CHECK(has("OFF"));
    fx.shell->back();
    CHECK(fx.shell->current().id == "track.motion");
    CHECK(has("FOCUS"));
    CHECK(has("CC2 P1"));
}
