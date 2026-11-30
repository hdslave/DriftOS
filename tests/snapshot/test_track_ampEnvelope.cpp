// AMP ENVELOPE against v1's frame (tests/snapshot/v1/track_ampEnvelope.dl): track 1, the default envelope (ATTACK 0,
// HOLD INF, RELEASE 0, VELOCITY 127), the hole + SETTING + SYNC rail and the AMP ENVELOPE strip.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_ampEnvelope: AMP ENVELOPE is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.ampEnvelope", "track_ampEnvelope");
}

TEST_CASE("AMP ENVELOPE SHIFT turns decay and sustain on the selected track", "[snapshot][ampenv]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    fx.settle();
    using Kind = hal::ControlEvent::Kind;
    fx.shell->dispatch({.kind = Kind::Press, .control = hal::Control::Shift}, fx.now);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = 5}, fx.now);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob4, .value = 40}, fx.now);
    const auto scope = fx.shell->state().trackScope();
    CHECK(fx.values.get("env.decay", scope) == 5.0f);
    CHECK(fx.values.get("env.sustain", scope) == 40.0f);
}
