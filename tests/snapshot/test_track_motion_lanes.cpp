// RECORDED MOTION (TRACK MENU › MOTION › RECORDED LANES; ported from tristantinus's SP-16 APP, its own design) against
// its own frame (tests/snapshot/v1/track_motionLanes.dl): track 1, 16 steps, stopped; three lanes — VOLUME swept up
// over the first bar and held, FX1 KNOB 2 OFF in two plateaus, CC2 P1 being recorded in a triangle — the first row
// focused.
#include "snapshot/Screens.h"

#include "gui/screens/motion/MotionLanesView.h"

#include <array>
#include <cmath>

namespace
{
constexpr int kSamples = 16 * 8 + 1;
} // namespace

TEST_CASE("snapshot.track_motionLanes: RECORDED MOTION draws each lane's line, ON / OFF and CLEAR", "[snapshot]")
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
    static gui::screens::MotionLanesView view;
    view.track = 0;
    view.length = 16;
    view.rows = rows;
    snapshot::ShellFixture fx;
    fx.views["motion.lanes"] = &view;
    snapshot::checkScreen(fx, "track.motionLanes", "track_motionLanes");
}
